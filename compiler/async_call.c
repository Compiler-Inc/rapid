#include "async_call.h"

/* Scratch registers here: x9 holds a value's address, x10 and x11 a part of a value,
 * x16 belongs to the moves of async_frame.c, x17 is a callee. None is an argument. */

static void ac_word(MeBuilder *m, int t, uint32_t word) { me_emit_u32(m, t, word); }

static void ac_mov(MeBuilder *m, int t, int to, int from) {
    if (to != from) ac_word(m, t, me_mov_x(to, from));
}

static char *ac_join(MeBuilder *m, const char *a, const char *b) {
    size_t n = strlen(a), k = strlen(b);
    char *out = malloc(n + k + 1);
    if (!out) { me_fail(m, "async call: out of memory"); return NULL; }
    memcpy(out, a, n);
    memcpy(out + n, b, k + 1);
    return out;
}

/* calloc for count elements, never NULL for zero. */
static void *ac_array(MeBuilder *m, int count, size_t size) {
    void *out = calloc((size_t)(count > 0 ? count : 1), size);
    if (!out) me_fail(m, "async call: out of memory");
    return out;
}

static bool ac_address_only(const CgAbiType *abi) {
    if (!abi) return true;
    if (abi->kind == CG_ABI_ANY || abi->kind == CG_ABI_PROTO_EXIST) return true;
    CgAbiLayout l = cg_abi_layout_of(abi);
    return l.is_resilient || l.is_non_bitwise_takable;
}

/* Known size, or refuse. */
static uint32_t ac_size(MeBuilder *m, AfType type) {
    if (!type.abi || type.abi->layout.is_resilient) {
        me_fail(m, "async call: the layout of a value is not known");
        return 0;
    }
    return cg_abi_layout_of(type.abi).size;
}

static bool ac_dynamic(AfType type) { return !type.abi || type.abi->layout.is_resilient; }

/* ---- Lanes ---- */

static AfLane *ac_lane(AfLanes *l) {
    AfLane *grown = l->failed ? NULL :
        me_grow(l->at, &l->cap, (size_t)l->count + 1, sizeof(*grown), 8);
    if (!grown) { l->failed = true; return NULL; }
    l->at = grown;
    return &l->at[l->count++];
}

void af_lanes_add(AfLanes *l, uint32_t offset, uint32_t size, bool fp) {
    bool valid = size == 1 || size == 2 || size == 4 || size == 8 || size == 16;
    if (fp && size == 1) valid = false;
    if (l->count) {
        const AfLane *last = &l->at[l->count - 1];
        if (offset < last->offset + last->bytes) valid = false;
    }
    if (offset % (size ? size : 1)) valid = false;
    if (!valid) { l->failed = true; return; }
    l->finished = false;
    AfLane *lane = ac_lane(l);
    if (lane) *lane = (AfLane){ offset, (uint8_t)size, (uint8_t)size, fp };
}

void af_lanes_add_bytes(AfLanes *l, uint32_t offset, uint32_t size) {
    /* Integers on whole words, then the rest byte by byte. finish joins them. */
    while (size) {
        uint32_t part = offset % 8 == 0 && size >= 8 ? 8 : 1;
        af_lanes_add(l, offset, part, false);
        if (l->failed) return;
        offset += part;
        size -= part;
    }
}

bool af_lanes_finish(AfLanes *l) {
    if (l->failed) return false;
    int kept = 0;
    for (int i = 0; i < l->count;) {
        AfLane first = l->at[i++];
        if (!first.fp && first.size < 8) {
            /* Integers that share an aligned word travel together, unless a floating
             * point part lies between them. */
            uint32_t word = first.offset / 8, end = first.offset + first.bytes;
            bool merged = false;
            while (i < l->count && !l->at[i].fp && l->at[i].offset / 8 == word) {
                end = l->at[i].offset + l->at[i].bytes;
                merged = true;
                ++i;
            }
            if (merged) {
                uint32_t unit = 1, begin = first.offset;
                while (begin / unit != (end - 1) / unit) unit *= 2;
                begin -= begin % unit;
                /* The wider piece must not reach into a floating point part before it. */
                if (kept && begin < l->at[kept - 1].offset + l->at[kept - 1].bytes) {
                    l->failed = true;
                    return false;
                }
                first = (AfLane){ begin, (uint8_t)unit, (uint8_t)(end - begin), false };
            }
        }
        l->at[kept++] = first;
    }
    l->count = kept;
    l->finished = true;
    return true;
}

void af_lanes_free(AfLanes *l) {
    free(l->at);
    memset(l, 0, sizeof(*l));
}

/* The registers that decide between direct and by address. */
static uint32_t ac_registers(const AfLanes *l) {
    uint32_t n = 0;
    for (int i = 0; i < l->count; ++i) n += !l->at[i].fp && l->at[i].size == 16 ? 2 : 1;
    return n;
}

/* Pieces of a type described only by its layout. The layout counts leaves but does not
 * place them. loose is set when an inner piece may be smaller than assumed, which is
 * harmless in registers and wrong on the stack. alone: a value that needs more than four
 * registers goes by address whether or not its type always does. */
static bool ac_derive(MeBuilder *m, const CgAbiType *abi, bool alone, AfLanes *out, bool *loose) {
    CgAbiLayout l = cg_abi_layout_of(abi);
    bool aggregate = abi->kind == CG_ABI_STRUCT || abi->kind == CG_ABI_ENUM;
    *loose = false;
    if (l.is_hfa) {
        /* A homogeneous struct, or an enum that is nothing but its payload. */
        uint32_t size = l.hfa_elem_kind == 1 ? 4 : 8;
        if (l.size != size * l.hfa_count)
            return me_fail(m, "async call: give the exact pieces of a mixed type");
        for (uint32_t i = 0; i < l.hfa_count; ++i) af_lanes_add(out, i * size, size, true);
    } else {
        if (aggregate) {
            /* The payload of an enum with an extra tag, or of one with several
             * payloads, is integers whatever it holds. */
            bool integers = l.fp_regs == 0 ||
                            (abi->kind == CG_ABI_ENUM && l.is_enum && l.tag_bytes &&
                             (l.is_multi_payload_enum || l.is_single_payload_enum));
            if (!integers || l.align > 8)
                return me_fail(m, "async call: give the exact pieces of a mixed type");
            /* A stored opaque existential makes a type address-only, and the layout
             * does not tell. */
            if (l.is_nontrivial && ((l.size == 32 && l.xi_offset >= 24) || (l.size > 32 && !alone)))
                return me_fail(m, "async call: give the exact pieces, or say indirect");
            *loose = l.size > 8;
        }
        if (l.size > 64) {      /* certainly by address */
            for (uint32_t i = 0; i < 8; ++i) af_lanes_add(out, 8 * i, 8, false);
        } else {
            af_lanes_add_bytes(out, 0, l.size);
        }
    }
    return af_lanes_finish(out) || me_fail(m, "async call: out of memory");
}

/* ---- Plans ---- */

typedef struct {
    MeBuilder *m;
    AfPlan *plan;
    unsigned gp, fp;
    uint32_t stack;
} AcAssign;

static AfPlace *ac_place(AcAssign *a) {
    AfPlan *p = a->plan;
    AfPlace *grown = me_grow(p->places, &p->cap_places, (size_t)p->nplaces + 1, sizeof(*grown), 16);
    if (!grown) { me_fail(a->m, "async call: cannot grow argument table"); return NULL; }
    p->places = grown;
    return &p->places[p->nplaces++];
}

/* Every scalar is assigned by itself, so a value can be split between registers and
 * stack. Stack slots have the natural size and alignment of the scalar. */
static void ac_assign(AcAssign *a, AfLane lane, bool loose) {
    AfPlace *p = ac_place(a);
    if (!p) return;
    *p = (AfPlace){ .kind = AF_AT_STACK, .lane = lane };
    if (lane.fp) {
        if (a->fp < 8) { p->kind = AF_AT_FP; p->reg = (uint8_t)a->fp++; return; }
    } else if (lane.size == 16) {
        /* The next two registers, odd or even. A single last one stays unused. */
        unsigned first = a->gp;
        a->gp = first < 7 ? first + 2 : 8;
        if (first < 7) { p->kind = AF_AT_GP; p->reg = (uint8_t)first; return; }
    } else if (a->gp < 8) {
        p->kind = AF_AT_GP;
        p->reg = (uint8_t)a->gp++;
        return;
    }
    if (loose) me_fail(a->m, "async call: give the exact pieces of a struct on the stack");
    /* Unoptimized stock callers put the halves 16 bytes apart, callees read them 8
     * bytes apart. There is no convention to follow. */
    if (lane.size == 16 && !lane.fp && !a->plan->synchronous)
        me_fail(a->m, "async call: a 16-byte integer on the stack has no stable convention");
    a->stack = (a->stack + lane.size - 1) & ~(uint32_t)(lane.size - 1);
    p->stack = a->stack;
    a->stack += lane.size;
}

static AfRoute ac_pointer(AcAssign *a) {
    AfRoute r = { a->plan->nplaces, 1, true };
    ac_assign(a, (AfLane){ 0, 8, 8, false }, false);
    return r;
}

/* The pieces of a value into lanes, or false when it travels by address. */
static bool ac_direct(MeBuilder *m, const AfSlotType *s, bool alone, AfLanes *own,
                      const AfLanes **lanes, bool *loose) {
    *loose = false;
    if (s->indirect || ac_address_only(s->type.abi)) return false;
    *lanes = s->lanes;
    if (!s->lanes) {
        if (!ac_derive(m, s->type.abi, alone, own, loose)) return false;
        *lanes = own;
    } else {
        /* They are in order, so the last one reaches farthest. */
        const AfLanes *l = s->lanes;
        const AfLane *last = l->count ? &l->at[l->count - 1] : NULL;
        if (l->failed || (last && (!l->finished ||
                                   last->offset + last->bytes > cg_abi_layout_of(s->type.abi).size)))
            return me_fail(m, "async call: invalid pieces");
    }
    return true;
}

/* A receiver of one pointer that the stock compiler keeps in the context register. */
static bool ac_receiver(const AfSlotType *s) {
    return s->metatype || s->type.abi->kind == CG_ABI_CLASS || s->type.abi->kind == CG_ABI_ANYOBJECT;
}

static void ac_params(AcAssign *a, const AfSlotType *s, AfRoute *route, int index) {
    AfPlan *p = a->plan;
    AfLanes own = {0};
    const AfLanes *lanes = NULL;
    bool loose, direct = ac_direct(a->m, s, true, &own, &lanes, &loose);
    if (direct && ac_registers(lanes) > 4) direct = false;
    if (s->self && (!direct || ac_receiver(s))) {
        *route = (AfRoute){ p->nplaces, 1, !direct };
        AfPlace *place = ac_place(a);
        if (place) *place = (AfPlace){ AF_AT_GP, 20, 0, { 0, 8, 8, false } };
        p->self = index;
    } else if (!direct) {
        *route = ac_pointer(a);
    } else {
        *route = (AfRoute){ p->nplaces, lanes->count, false };
        for (int i = 0; i < lanes->count; ++i) ac_assign(a, lanes->at[i], loose);
    }
    af_lanes_free(&own);
}

/* Direct results are the pieces of one tuple: small integers that share a word of it
 * share a register, also when they belong to different elements. More than four
 * registers, and the caller supplies a buffer with the layout of the tuple. */
static void ac_results(AcAssign *a) {
    AfPlan *p = a->plan;
    AfLanes all = {0};
    uint32_t end = 0, align = 1;
    for (int i = 0; i < p->nresults; ++i) {
        AfLanes own = {0};
        const AfLanes *lanes = NULL;
        bool loose;
        if (ac_direct(a->m, &p->results[i], p->nresults == 1, &own, &lanes, &loose)) {
            p->result_routes[i] = (AfRoute){ 0, 0, false };
            CgAbiLayout l = cg_abi_layout_of(p->results[i].type.abi);
            uint32_t by = l.align ? l.align : 1;
            if (by > align) align = by;
            if (end > INT32_MAX - by || l.size > INT32_MAX - by - end) {
                me_fail(a->m, "async call: result too large");
            } else {
                end = (end + by - 1) & ~(by - 1);
                p->buffer_offsets[i] = end;
                for (int k = 0; k < lanes->count; ++k) {
                    AfLane lane = lanes->at[k];
                    if (lane.fp || lane.size == 16) af_lanes_add(&all, end + lane.offset, lane.size, lane.fp);
                    else af_lanes_add_bytes(&all, end + lane.offset, lane.bytes);
                }
                end += l.size;
            }
        } else {
            p->result_routes[i] = (AfRoute){ 0, 0, true };
        }
        af_lanes_free(&own);
    }
    if (!af_lanes_finish(&all)) me_fail(a->m, "async call: cannot place the parts of a result");
    p->buffer_size = end;
    p->buffer_align = align;
    if (me_ok(a->m) && ac_registers(&all) > 4) {
        p->buffered = true;
    } else if (me_ok(a->m)) {
        AcAssign regs = { .m = a->m, .plan = p };
        /* Give each element its own pieces, or all of them to the tuple. */
        int k = 0;
        for (int i = 0; i < p->nresults; ++i) {
            if (p->result_routes[i].address) continue;
            uint32_t begin = p->buffer_offsets[i];
            uint32_t stop = begin + cg_abi_layout_of(p->results[i].type.abi).size;
            p->result_routes[i].first = k;
            for (; k < all.count && all.at[k].offset >= begin &&
                   all.at[k].offset + all.at[k].bytes <= stop; ++k) p->result_routes[i].count++;
        }
        p->packed = k < all.count;
        p->pack_route = (AfRoute){ p->nplaces, all.count, false };
        for (int i = 0; i < p->nresults; ++i) {
            AfRoute *route = &p->result_routes[i];
            if (route->address) continue;
            if (p->packed) route->count = 0;
            for (int j = 0; j < route->count; ++j) all.at[route->first + j].offset -= p->buffer_offsets[i];
            route->first += p->nplaces;
        }
        for (int i = 0; i < all.count; ++i) ac_assign(&regs, all.at[i], false);
        p->result_gp = (uint8_t)regs.gp;
        p->result_fp = (uint8_t)regs.fp;
    }
    af_lanes_free(&all);
}

/* Results (the first places) and a direct error use the same registers, piece by piece:
 * the n-th integer of either starts where the wider ones before it end. */
static void ac_share(AfPlan *p, int results) {
    int i = 0, j = p->error_route.first, end = j + p->error_route.count;
    unsigned reg = 0;
    for (;;) {
        while (i < results && p->places[i].kind != AF_AT_GP) ++i;
        if (i >= results && j >= end) break;
        unsigned wide = 1;
        if (i < results) {
            if (p->places[i].lane.size == 16) wide = 2;
            p->places[i++].reg = (uint8_t)reg;
        }
        if (j < end) {
            if (p->places[j].lane.size == 16) wide = 2;
            p->places[j++].reg = (uint8_t)reg;
        }
        reg += wide;
    }
    p->result_gp = (uint8_t)reg;
}

bool af_plan(MeBuilder *m, const AfSignature *s, AfPlan *p) {
    memset(p, 0, sizeof(*p));
    p->self = -1;
    if (!me_ok(m)) return false;
    if (s->nresults < 0 || s->nparams < 0 || s->ngenerics < 0 || s->nwitness < 0 ||
        s->ngenerics > INT32_MAX / 2 - s->nwitness)
        return me_fail(m, "async call: invalid signature");
    p->nresults = s->nresults;
    p->nparams = s->nparams;
    p->ngenerics = s->ngenerics + s->nwitness;
    p->nwitness = s->nwitness;
    p->error = s->error;
    p->error_type = s->error_type;
    p->synchronous = s->synchronous;
    p->context = s->context;
    p->results = ac_array(m, s->nresults, sizeof(*p->results));
    p->params = ac_array(m, s->nparams, sizeof(*p->params));
    p->result_routes = ac_array(m, s->nresults, sizeof(*p->result_routes));
    p->param_routes = ac_array(m, s->nparams, sizeof(*p->param_routes));
    p->generic_routes = ac_array(m, p->ngenerics, sizeof(*p->generic_routes));
    p->buffer_offsets = ac_array(m, s->nresults, sizeof(*p->buffer_offsets));
    if (!me_ok(m)) return false;
    if (s->nresults) memcpy(p->results, s->results, (size_t)s->nresults * sizeof(*p->results));
    if (s->nparams) memcpy(p->params, s->params, (size_t)s->nparams * sizeof(*p->params));

    AcAssign a = { .m = m, .plan = p };
    ac_results(&a);
    int addresses = 0, direct = p->nplaces;
    for (int i = 0; i < p->nresults; ++i) addresses += p->result_routes[i].address;

    /* An async function takes result addresses as its first arguments, the buffer
     * before the others. A synchronous one uses x8 for the first of them, unless
     * several elements go by address or something is returned in registers. */
    AfRoute x8 = { 0, 1, true };
    bool structured = p->synchronous && addresses <= 1 && !p->result_gp && !p->result_fp;
    bool only = structured && !p->buffered && addresses == 1;
    structured &= p->buffered;
    if (structured || only) {
        x8.first = p->nplaces;
        AfPlace *place = ac_place(&a);
        if (place) *place = (AfPlace){ AF_AT_GP, 8, 0, { 0, 8, 8, false } };
    }
    if (p->buffered) p->buffer_route = structured ? x8 : ac_pointer(&a);
    for (int i = 0; i < p->nresults; ++i)
        if (p->result_routes[i].address)
            p->result_routes[i] = only ? x8 : ac_pointer(&a);

    /* A typed error is direct when it is made of integers and no result has an
     * address. It uses x0... like a result would. */
    AfLanes own = {0};
    const AfLanes *lanes = NULL;
    bool loose, by_address = false;
    if (p->error == AF_TYPED_ERROR) {
        by_address = addresses || p->buffered || !ac_direct(m, &p->error_type, true, &own, &lanes, &loose) ||
                     ac_registers(lanes) > 4;
        for (int i = 0; !by_address && i < lanes->count; ++i) by_address = lanes->at[i].fp;
    }
    for (int i = 0; i < p->nparams; ++i) {
        if (p->params[i].self && i != p->nparams - 1)
            me_fail(m, "async call: self must be the last parameter");
        ac_params(&a, &p->params[i], &p->param_routes[i], i);
    }
    for (int i = 0; i < s->ngenerics; ++i) p->generic_routes[i] = ac_pointer(&a);
    if (by_address) p->error_route = ac_pointer(&a);
    for (int i = 0; i < s->nwitness; ++i) p->generic_routes[s->ngenerics + i] = ac_pointer(&a);
    if (p->error == AF_TYPED_ERROR && !by_address) {
        AcAssign regs = { .m = m, .plan = p };
        p->error_route = (AfRoute){ p->nplaces, lanes->count, false };
        for (int i = 0; i < lanes->count; ++i) ac_assign(&regs, lanes->at[i], false);
        ac_share(p, direct);
    }
    af_lanes_free(&own);
    if (p->context && p->self >= 0) me_fail(m, "async call: a closure has no self in x20");
    p->stack_bytes = (a.stack + 15) & ~15u;
    /* The borrowed pieces are not needed any more. */
    for (int i = 0; i < p->nresults; ++i) p->results[i].lanes = NULL;
    for (int i = 0; i < p->nparams; ++i) p->params[i].lanes = NULL;
    p->error_type.lanes = NULL;
    return me_ok(m);
}

void af_plan_free(AfPlan *p) {
    free(p->results);
    free(p->params);
    free(p->result_routes);
    free(p->param_routes);
    free(p->generic_routes);
    free(p->buffer_offsets);
    free(p->places);
    memset(p, 0, sizeof(*p));
    p->self = -1;
}

/* ---- Moving pieces ---- */

static uint32_t ac_part(uint32_t left) { return left >= 8 ? 8 : left >= 4 ? 4 : left >= 2 ? 2 : 1; }

/* Load a piece without touching bytes that are not part of the value. */
static void ac_load(MeBuilder *m, int t, int reg, AfMem from, AfLane lane) {
    from = af_at(from, lane.offset);
    if (lane.fp) { af_load_fp(m, t, reg, from, lane.size); return; }
    if (lane.size == 16) {
        af_load(m, t, reg, from, 8);
        af_load(m, t, reg + 1, af_at(from, 8), 8);
        return;
    }
    for (uint32_t done = 0; done < lane.bytes;) {
        uint32_t part = ac_part(lane.bytes - done);
        af_load(m, t, done ? 10 : reg, af_at(from, done), part);
        if (done)                       /* orr reg, reg, x10, lsl #(8 * done) */
            ac_word(m, t, 0xAA000000u | 10u << 16 | (8 * done) << 10 |
                          (uint32_t)reg << 5 | (uint32_t)reg);
        done += part;
    }
}

static void ac_store(MeBuilder *m, int t, int reg, AfMem to, AfLane lane) {
    to = af_at(to, lane.offset);
    if (lane.fp) { af_store_fp(m, t, reg, to, lane.size); return; }
    if (lane.size == 16) {
        af_store(m, t, reg, to, 8);
        af_store(m, t, reg + 1, af_at(to, 8), 8);
        return;
    }
    for (uint32_t done = 0; done < lane.bytes;) {
        uint32_t part = ac_part(lane.bytes - done);
        if (done)                       /* lsr x10, reg, #(8 * done) */
            ac_word(m, t, 0xD340FC00u | (8 * done) << 16 | (uint32_t)reg << 5 | 10u);
        af_store(m, t, done ? 10 : reg, af_at(to, done), part);
        done += part;
    }
}

/* The memory of a value itself. An address goes into reg. */
static AfMem ac_mem(MeBuilder *m, int t, AfValue v, int reg) {
    if (!v.by_address) return v.mem;
    af_load(m, t, reg, v.mem, 8);
    return (AfMem){ (uint8_t)reg, 0 };
}

static void ac_address(MeBuilder *m, int t, int reg, AfValue v) {
    if (v.by_address) af_load(m, t, reg, v.mem, 8);
    else af_address(m, t, reg, v.mem);
}

/* Registers and values between memory operands. */
static void ac_from_registers(MeBuilder *m, int t, const AfPlan *p, AfRoute r, AfValue to) {
    if (!r.count) return;
    AfMem mem = ac_mem(m, t, to, 9);
    for (int i = 0; i < r.count; ++i) {
        const AfPlace *place = &p->places[r.first + i];
        ac_store(m, t, place->reg, mem, place->lane);
    }
}

static void ac_to_registers(MeBuilder *m, int t, const AfPlan *p, AfRoute r, AfValue from) {
    if (!r.count) return;
    AfMem mem = ac_mem(m, t, from, 9);
    for (int i = 0; i < r.count; ++i) {
        const AfPlace *place = &p->places[r.first + i];
        ac_load(m, t, place->reg, mem, place->lane);
    }
}

/* Copy bytes. No register is live. */
static void ac_bytes(MeBuilder *m, int t, AfValue to, AfValue from, uint32_t size) {
    if (!size) return;
    if (size > 128) {
        ac_address(m, t, 1, from);
        ac_address(m, t, 0, to);
        me_emit_mov_imm64(m, t, 2, size);
        me_emit_bl(m, t, "_memcpy");
        return;
    }
    AfMem a = ac_mem(m, t, from, 9), b = ac_mem(m, t, to, 11);
    for (uint32_t done = 0; done < size;) {
        uint32_t part = ac_part(size - done);
        af_load(m, t, 10, af_at(a, done), part);
        af_store(m, t, 10, af_at(b, done), part);
        done += part;
    }
}

/* ---- Values ---- */

enum { AC_DESTROY = 8, AC_COPY = 16, AC_TAKE = 32, AC_SIZE = 64, AC_FLAGS = 80 };

static bool ac_has_meta(AfMeta meta) { return meta.kind == AF_META_MEM || meta.symbol; }

/* Call the value witness at offset. The metadata is in reg. */
static void ac_witness(MeBuilder *m, int t, int reg, uint32_t offset) {
    ac_word(m, t, 0xF85F8009u | (uint32_t)reg << 5);    /* ldur x9, [reg, #-8] */
    ac_word(m, t, me_ldr_x_imm(9, 9, offset));
    ac_word(m, t, 0xD63F0120u);                         /* blr x9 */
}

/* Runtime entry that retains or releases a type without its metadata, and where the
 * counted word is. */
static const char *ac_counted(const CgAbiType *abi, bool retain, uint32_t *offset) {
    *offset = 0;
    if (!abi) return NULL;
    switch (abi->kind) {
    case CG_ABI_STRING:
        *offset = 8;
        return retain ? "_swift_bridgeObjectRetain" : "_swift_bridgeObjectRelease";
    case CG_ABI_ARRAY: case CG_ABI_DICT: case CG_ABI_SET:
        return retain ? "_swift_bridgeObjectRetain" : "_swift_bridgeObjectRelease";
    case CG_ABI_CLOSURE:
        *offset = 8;
        return retain ? "_swift_retain" : "_swift_release";
    case CG_ABI_CLASS: case CG_ABI_ANYOBJECT: case CG_ABI_CLASS_EXIST:
        return retain ? "_swift_unknownObjectRetain" : "_swift_unknownObjectRelease";
    default: return NULL;
    }
}

static bool ac_trivial(AfType type) {
    if (ac_dynamic(type)) return false;
    CgAbiLayout l = cg_abi_layout_of(type.abi);
    return !l.is_nontrivial && !l.is_non_bitwise_takable;
}

void af_copy_value(MeBuilder *m, int text, AfType type, AfValue to, AfValue from) {
    uint32_t offset;
    const char *retain = ac_counted(type.abi, true, &offset);
    if (ac_trivial(type) || retain) {
        ac_bytes(m, text, to, from, ac_size(m, type));
        if (!retain) return;
        AfMem mem = ac_mem(m, text, from, 9);
        af_load(m, text, 0, af_at(mem, offset), 8);
        me_emit_bl(m, text, retain);
    } else if (ac_has_meta(type.meta)) {
        af_meta(m, text, 2, type.meta);
        ac_address(m, text, 1, from);
        ac_address(m, text, 0, to);
        ac_witness(m, text, 2, AC_COPY);
    } else {
        me_fail(m, "async call: copying this type needs its metadata");
    }
}

void af_move_value(MeBuilder *m, int text, AfType type, AfValue to, AfValue from) {
    if (!ac_dynamic(type) && !cg_abi_layout_of(type.abi).is_non_bitwise_takable) {
        ac_bytes(m, text, to, from, ac_size(m, type));
    } else if (ac_has_meta(type.meta)) {
        af_meta(m, text, 2, type.meta);
        ac_address(m, text, 1, from);
        ac_address(m, text, 0, to);
        ac_witness(m, text, 2, AC_TAKE);
    } else {
        me_fail(m, "async call: moving this type needs its metadata");
    }
}

void af_destroy_value(MeBuilder *m, int text, AfType type, AfValue value) {
    uint32_t offset;
    const char *release = ac_counted(type.abi, false, &offset);
    if (ac_trivial(type)) return;
    if (release) {
        AfMem mem = ac_mem(m, text, value, 9);
        af_load(m, text, 0, af_at(mem, offset), 8);
        me_emit_bl(m, text, release);
    } else if (ac_has_meta(type.meta)) {
        af_meta(m, text, 1, type.meta);
        ac_address(m, text, 0, value);
        ac_witness(m, text, 1, AC_DESTROY);
    } else {
        me_fail(m, "async call: destroying this type needs its metadata");
    }
}

/* ---- The callee's side ---- */

static uint32_t ac_align(AfType type) {
    uint32_t align = type.abi ? cg_abi_layout_of(type.abi).align : 1;
    return align ? align : 1;
}

/* Keep one pointer argument in the context. */
static AfMem ac_keep(AfFunc *f, const AfPlan *p, AfRoute r) {
    if (r.count != 1) return (AfMem){ 22, 0 };
    const AfPlace *place = &p->places[r.first];
    if (place->kind == AF_AT_STACK) return af_incoming_slot(f, place->stack, 8);
    AfMem slot = af_slot(f, 8, 8);
    af_store(af_builder(f), af_text(f), place->reg, slot, 8);
    return slot;
}

AfFunc *af_enter_plan(AfModule *mod, const AfPlan *p, const char *symbol,
                      AfLinkage linkage, AfArgs *in) {
    MeBuilder *m = &mod->mod->me;
    memset(in, 0, sizeof(*in));
    if (!me_ok(m)) return NULL;
    if (p->synchronous) { me_fail(m, "async call: not an async signature"); return NULL; }
    in->params = ac_array(m, p->nparams, sizeof(*in->params));
    in->results = ac_array(m, p->nresults, sizeof(*in->results));
    in->generics = ac_array(m, p->ngenerics, sizeof(*in->generics));
    if (!me_ok(m)) return NULL;
    AfOptions options = { .symbol = symbol, .linkage = linkage, .throws = p->error != AF_NO_ERROR,
                          .incoming_bytes = p->stack_bytes };
    AfFunc *f = af_begin(mod, &options);
    if (!f || !me_ok(m)) { af_args_free(in); return NULL; }
    int t = af_text(f);

    if (p->context) {
        in->context = af_slot(f, 8, 8);
        af_store(m, t, 20, in->context, 8);
    }
    if (p->buffered) in->buffer = ac_keep(f, p, p->buffer_route);
    for (int i = 0; i < p->nresults; ++i)
        if (p->result_routes[i].address) in->results[i] = ac_keep(f, p, p->result_routes[i]);
    for (int i = 0; i < p->ngenerics; ++i)
        in->generics[i] = (AfMeta){ .kind = AF_META_MEM, .mem = ac_keep(f, p, p->generic_routes[i]) };
    if (p->error_route.address) in->error = ac_keep(f, p, p->error_route);
    for (int i = 0; i < p->nparams; ++i) {
        AfRoute r = p->param_routes[i];
        if (r.address) {
            in->params[i] = af_value_at(ac_keep(f, p, r));
            continue;
        }
        AfType type = p->params[i].type;
        AfMem slot = af_slot(f, ac_size(m, type), ac_align(type));
        in->params[i] = af_value(slot);
        for (int k = 0; k < r.count; ++k) {
            AfPlace place = p->places[r.first + k];
            if (place.kind != AF_AT_STACK) {
                ac_store(m, t, place.reg, slot, place.lane);
                continue;
            }
            AfMem from = af_incoming_slot(f, place.stack, place.lane.size);
            for (uint32_t done = 0; done < place.lane.bytes;) {
                uint32_t part = ac_part(place.lane.bytes - done);
                af_load(m, t, 9, af_at(from, done), part);
                af_store(m, t, 9, af_at(slot, place.lane.offset + done), part);
                done += part;
            }
        }
    }
    return f;
}

void af_args_free(AfArgs *in) {
    free(in->params);
    free(in->results);
    free(in->generics);
    memset(in, 0, sizeof(*in));
}

void af_give(AfFunc *f, const AfPlan *p, const AfArgs *in, const AfValue *results) {
    MeBuilder *m = af_builder(f);
    if (!m || !me_ok(m)) return;
    int t = af_text(f);
    for (int i = 0; p->buffered && i < p->nresults; ++i) {
        if (p->result_routes[i].address) continue;
        uint32_t size = ac_size(m, p->results[i].type);
        if (!size) continue;
        /* The buffer's address plus the element's offset. */
        AfMem part = af_slot(f, 8, 8);
        af_load(m, t, 9, in->buffer, 8);
        af_address(m, t, 9, (AfMem){ 9, p->buffer_offsets[i] });
        af_store(m, t, 9, part, 8);
        ac_bytes(m, t, af_value_at(part), results[i], size);
    }
    if (p->packed) {
        AfMem tuple = af_slot(f, p->buffer_size, p->buffer_align);
        for (int i = 0; i < p->nresults; ++i)
            if (!p->result_routes[i].address)
                ac_bytes(m, t, af_value(af_at(tuple, p->buffer_offsets[i])), results[i],
                         ac_size(m, p->results[i].type));
        ac_to_registers(m, t, p, p->pack_route, af_value(tuple));
    } else if (!p->buffered) {
        for (int i = 0; i < p->nresults; ++i)
            if (!p->result_routes[i].address)
                ac_to_registers(m, t, p, p->result_routes[i], results[i]);
    }
    af_return(f);
}

void af_raise(AfFunc *f, const AfPlan *p, const AfArgs *in, const AfValue *error) {
    MeBuilder *m = af_builder(f);
    if (!m || !me_ok(m)) return;
    int t = af_text(f);
    if (p->error == AF_NO_ERROR) {
        me_fail(m, "async call: throw in a nonthrowing function");
        return;
    }
    if (p->error == AF_ANY_ERROR) {
        if (!error) { me_fail(m, "async call: throw without an error"); return; }
        AfMem mem = ac_mem(m, t, *error, 9);
        af_load(m, t, 20, mem, 8);
    } else {
        if (p->error_route.address) {
            if (error) af_move_value(m, t, p->error_type.type, af_value_at(in->error), *error);
        } else if (p->error_route.count) {
            if (!error) { me_fail(m, "async call: throw without an error"); return; }
            ac_to_registers(m, t, p, p->error_route, *error);
        }
        ac_word(m, t, me_movz_x(20, 1));
    }
    af_throw(f);
}

/* ---- The caller's side ---- */

static AfValue ac_lowered(AfValue v, uint32_t by) {
    if (by && v.mem.base == 31) v.mem.off += by;
    return v;
}

typedef struct {
    AfFunc *f;
    MeBuilder *m;
    int t;
    const AfPlan *p;
    AfCall call;        /* async */
    uint32_t lowered;   /* sync: bytes that sp went down for stack arguments */
    AfMem *staged;      /* async: where each stack argument waits, by place */
} AcCall;

/* An async callee runs after our native stack has been popped. */
static void ac_check_address(AcCall *c, AfRoute r, AfValue v) {
    if (r.address && !c->p->synchronous && !v.by_address && v.mem.base == 31)
        me_fail(c->m, "async call: an async callee cannot use memory on the native stack");
}

/* Stack arguments are copied to the context first, while registers are free. */
static void ac_stage(AcCall *c, AfRoute r, AfValue v) {
    ac_check_address(c, r, v);
    for (int i = 0; i < r.count; ++i) {
        int index = r.first + i;
        const AfPlace *place = &c->p->places[index];
        if (place->kind != AF_AT_STACK) continue;
        AfMem out;
        if (c->p->synchronous) {
            out = (AfMem){ 31, place->stack };
        } else {
            uint32_t size = place->lane.size;
            out = c->staged[index] = af_slot(c->f, size, size);
        }
        v = ac_lowered(v, c->lowered);
        if (r.address) {
            ac_address(c->m, c->t, 9, v);
            af_store(c->m, c->t, 9, out, 8);
            continue;
        }
        AfMem from = af_at(ac_mem(c->m, c->t, v, 9), place->lane.offset);
        for (uint32_t done = 0; done < place->lane.bytes;) {
            uint32_t part = ac_part(place->lane.bytes - done);
            af_load(c->m, c->t, 11, af_at(from, done), part);
            af_store(c->m, c->t, 11, af_at(out, done), part);
            done += part;
        }
        if (c->lowered && v.mem.base == 31) v.mem.off -= c->lowered;
    }
}

static void ac_argument(AcCall *c, AfRoute r, AfValue v) {
    v = ac_lowered(v, c->lowered);
    if (r.address) {
        const AfPlace *place = &c->p->places[r.first];
        if (place->kind == AF_AT_STACK) {
            if (!c->p->synchronous)
                af_call_stack(c->f, &c->call, place->stack, c->staged[r.first], 8);
        } else {
            ac_address(c->m, c->t, place->reg, v);
        }
        return;
    }
    bool loaded = false;
    AfMem mem = {0};
    for (int i = 0; i < r.count; ++i) {
        const AfPlace *place = &c->p->places[r.first + i];
        if (place->kind == AF_AT_STACK) {
            if (!c->p->synchronous)
                af_call_stack(c->f, &c->call, place->stack, c->staged[r.first + i], place->lane.size);
            continue;
        }
        if (!loaded) mem = ac_mem(c->m, c->t, v, 9);
        loaded = true;
        ac_load(c->m, c->t, place->reg, mem, place->lane);
    }
}

static void ac_generic(AcCall *c, AfRoute r, AfMeta meta) {
    const AfPlace *place = &c->p->places[r.first];
    if (meta.kind == AF_META_MEM) {
        ac_argument(c, r, af_value_at(meta.mem));
    } else {
        /* Only constants are left here, and a stack one has been staged. */
        if (place->kind == AF_AT_STACK) me_fail(c->m, "async call: metadata was not staged");
        else af_meta(c->m, c->t, place->reg, meta);
    }
}

void af_invoke(AfFunc *f, const AfPlan *p, AfCallee callee, const AfCallArgs *args) {
    MeBuilder *m = af_builder(f);
    if (!m || !me_ok(m)) return;
    int t = af_text(f);
    if (callee.kind == AF_CALLEE_CLOSURE && p->self >= 0) {
        me_fail(m, "async call: a closure takes no self");
        return;
    }
    AcCall c = { .f = f, .m = m, .t = t, .p = p };
    AfMeta *generics = ac_array(m, p->ngenerics, sizeof(*generics));
    c.staged = ac_array(m, p->nplaces, sizeof(*c.staged));
    if (!me_ok(m)) { free(generics); free(c.staged); return; }

    /* Metadata that takes a call to get, or that goes on the stack, waits in a slot. */
    for (int i = 0; i < p->ngenerics; ++i) {
        generics[i] = args->generics[i];
        const AfPlace *place = &p->places[p->generic_routes[i].first];
        if (generics[i].kind == AF_META_ACCESSOR ||
            (generics[i].kind == AF_META_SYMBOL && place->kind == AF_AT_STACK)) {
            AfMem slot = af_slot(f, 8, 8);
            af_meta(m, t, 9, generics[i]);
            af_store(m, t, 9, slot, 8);
            generics[i] = (AfMeta){ .kind = AF_META_MEM, .mem = slot };
        }
    }
    AfValue buffer = {0};
    bool in_place = false;
    if (p->buffered) {
        /* A single result is built in place, a tuple is taken apart afterwards. */
        int direct = 0, only = 0;
        for (int i = 0; i < p->nresults; ++i)
            if (!p->result_routes[i].address) { ++direct; only = i; }
        in_place = direct == 1;
        buffer = in_place ? args->results[only] :
            af_value(af_slot(f, p->buffer_size, p->buffer_align));
    }

    if (p->synchronous && p->stack_bytes) {
        c.lowered = p->stack_bytes;
        if (c.lowered >= 4096) { me_fail(m, "async call: too many stack arguments"); goto done; }
        ac_word(m, t, me_sub_imm(31, 31, c.lowered));
    }
    if (p->buffered) ac_stage(&c, p->buffer_route, buffer);
    for (int i = 0; i < p->nresults; ++i)
        if (p->result_routes[i].address) ac_stage(&c, p->result_routes[i], args->results[i]);
    for (int i = 0; i < p->nparams; ++i) ac_stage(&c, p->param_routes[i], args->params[i]);
    for (int i = 0; i < p->ngenerics; ++i)
        if (generics[i].kind == AF_META_MEM)
            ac_stage(&c, p->generic_routes[i], af_value_at(generics[i].mem));
    if (p->error_route.address) ac_stage(&c, p->error_route, args->error);

    callee.throws = p->error != AF_NO_ERROR;
    callee.results = AF_RESULTS(p->result_gp, p->result_fp);
    if (!p->synchronous) af_call_begin(f, &c.call, callee);
    if (p->buffered) ac_argument(&c, p->buffer_route, buffer);
    for (int i = 0; i < p->nresults; ++i)
        if (p->result_routes[i].address) ac_argument(&c, p->result_routes[i], args->results[i]);
    for (int i = 0; i < p->nparams; ++i) ac_argument(&c, p->param_routes[i], args->params[i]);
    for (int i = 0; i < p->ngenerics; ++i) ac_generic(&c, p->generic_routes[i], generics[i]);
    if (p->error_route.address) ac_argument(&c, p->error_route, args->error);

    int error = 20;
    if (!p->synchronous) {
        af_call_end(f, &c.call);
    } else {
        AfMem at = callee.mem;
        if (at.base == 31) at.off += c.lowered;
        if (callee.kind == AF_CALLEE_CLOSURE) af_load(m, t, 20, af_at(at, 8), 8);
        if (callee.throws) ac_word(m, t, me_movz_x(21, 0));
        if (callee.kind == AF_CALLEE_SYMBOL) {
            me_emit_bl(m, t, callee.symbol);
        } else {
            af_load(m, t, 17, at, 8);
            ac_word(m, t, 0xD63F0220u);                 /* blr x17 */
        }
        if (c.lowered) ac_word(m, t, me_add_imm(31, 31, c.lowered));
        error = 21;
    }

    /* A branch that is not taken keeps the results in their registers. */
    if (callee.throws) {
        if (p->error == AF_ANY_ERROR) {
            AfMem mem = ac_mem(m, t, args->error, 9);
            af_store(m, t, error, mem, 8);
        } else if (!p->error_route.address) {
            ac_from_registers(m, t, p, p->error_route, args->error);
        }
        af_branch_zero(f, error, true, false, args->on_error);
    }
    if (p->packed) {
        buffer = af_value(af_slot(f, p->buffer_size, p->buffer_align));
        ac_from_registers(m, t, p, p->pack_route, buffer);
    }
    for (int i = 0; i < p->nresults; ++i) {
        if (p->result_routes[i].address || (p->buffered && in_place)) continue;
        if (p->buffered || p->packed)
            ac_bytes(m, t, args->results[i], af_value(af_at(buffer.mem, p->buffer_offsets[i])),
                     ac_size(m, p->results[i].type));
        else
            ac_from_registers(m, t, p, p->result_routes[i], args->results[i]);
    }
done:
    free(generics);
    free(c.staged);
}

void af_witness_entry(MeBuilder *m, int text, AfMem table, uint32_t offset, AfMem out) {
    af_load(m, text, 9, table, 8);
    af_load(m, text, 9, (AfMem){ 9, offset }, 8);
    af_store(m, text, 9, out, 8);
}

void af_vtable_entry(MeBuilder *m, int text, AfMem object, uint32_t offset, AfMem out) {
    af_load(m, text, 0, object, 8);
    me_emit_bl(m, text, "_swift_getObjectType");
    af_load(m, text, 9, (AfMem){ 0, offset }, 8);
    af_store(m, text, 9, out, 8);
}

/* ---- Closures ---- */

static bool ac_box_dynamic(const AfBox *b, int i) { return ac_dynamic(b->fields[i].type); }

/* Metadata of a field: from an earlier field of the object in reg, or from the
 * captures before the object exists. */
static void ac_box_meta(MeBuilder *m, int t, const AfBox *b, int i, int to, int object,
                        const AfValue *captures) {
    int from = b->fields[i].metadata_from - 1;
    if (from < 0) {
        af_meta(m, t, to, b->fields[i].type.meta);
    } else if (captures) {
        AfMem mem = ac_mem(m, t, captures[from], to);
        af_load(m, t, to, mem, 8);
    } else {
        af_load(m, t, to, (AfMem){ (uint8_t)object, b->offsets[from] }, 8);
    }
}

/* Fields of unknown layout follow the others, each at its own alignment. Leaves the
 * offset of field stop in x9, or with stop = count the total size in x9 and the
 * alignment mask in x14. Uses x9-x15 and makes no call. */
static void ac_box_walk(MeBuilder *m, int t, const AfBox *b, int stop, int object,
                        const AfValue *captures) {
    me_emit_mov_imm64(m, t, 9, b->size);
    me_emit_mov_imm64(m, t, 14, b->align - 1);
    for (int i = 0; i < b->count; ++i) {
        if (!ac_box_dynamic(b, i)) continue;
        ac_box_meta(m, t, b, i, 10, object, captures);
        ac_word(m, t, 0xF85F814Bu);                 /* ldur x11, [x10, #-8] */
        ac_word(m, t, me_ldrb_imm(12, 11, AC_FLAGS));   /* alignment mask */
        ac_word(m, t, 0x8B0C0129u);                 /* add x9, x9, x12 */
        ac_word(m, t, 0x8A2C0129u);                 /* bic x9, x9, x12 */
        if (i == stop) return;
        ac_word(m, t, 0xAA0C01CEu);                 /* orr x14, x14, x12 */
        ac_word(m, t, me_ldr_x_imm(13, 11, AC_SIZE));
        ac_word(m, t, 0x8B0D0129u);                 /* add x9, x9, x13 */
    }
}

/* reg = address of field i of the object in object. */
static void ac_box_at(MeBuilder *m, int t, const AfBox *b, int i, int object, int reg) {
    if (!ac_box_dynamic(b, i)) {
        af_address(m, t, reg, (AfMem){ (uint8_t)object, b->offsets[i] });
        return;
    }
    ac_box_walk(m, t, b, i, object, NULL);
    ac_word(m, t, 0x8B000000u | 9u << 16 | (uint32_t)object << 5 | (uint32_t)reg);
}

/* The destructor is a Swift function with the object in x20. It frees the object. */
static void ac_box_destroy(MeBuilder *m, int t, const AfBox *b) {
    ac_word(m, t, 0xA9BE4FF4u);         /* stp x20, x19, [sp, #-32]! */
    ac_word(m, t, 0xA9017BFDu);         /* stp x29, x30, [sp, #16] */
    ac_word(m, t, me_add_imm(29, 31, 16));
    ac_mov(m, t, 19, 20);
    bool dynamic = false;
    for (int i = 0; i < b->count; ++i) {
        AfCapture field = b->fields[i];
        bool unknown = ac_box_dynamic(b, i);
        dynamic |= unknown;
        if (ac_trivial(field.type)) continue;
        uint32_t offset;
        if (field.metadata_from && !ac_counted(field.type.abi, false, &offset)) {
            ac_box_at(m, t, b, i, 19, 0);
            ac_box_meta(m, t, b, i, 1, 19, NULL);
            ac_witness(m, t, 1, AC_DESTROY);
        } else {
            af_destroy_value(m, t, field.type, af_value((AfMem){ 19, b->offsets[i] }));
        }
    }
    if (dynamic) {
        ac_box_walk(m, t, b, b->count, 19, NULL);
        ac_mov(m, t, 1, 9);
        ac_mov(m, t, 2, 14);
    } else {
        me_emit_mov_imm64(m, t, 1, b->size);
        me_emit_mov_imm64(m, t, 2, b->align - 1);
    }
    ac_mov(m, t, 0, 19);
    me_emit_bl(m, t, "_swift_deallocObject");
    ac_word(m, t, 0xA9417BFDu);         /* ldp x29, x30, [sp, #16] */
    ac_word(m, t, 0xA8C24FF4u);         /* ldp x20, x19, [sp], #32 */
    ac_word(m, t, 0xD65F03C0u);
}

bool af_box_define(AfModule *mod, AfBox *b, const char *symbol,
                   const AfCapture *captures, int count) {
    MeBuilder *m = &mod->mod->me;
    memset(b, 0, sizeof(*b));
    if (!me_ok(m)) return false;
    if (mod->open) return me_fail(m, "async call: define a box outside of functions");
    if (count < 0) return me_fail(m, "async call: invalid captures");
    b->count = count;
    b->size = 16;                       /* the object header */
    b->align = 8;
    b->fields = ac_array(m, count, sizeof(*b->fields));
    b->offsets = ac_array(m, count, sizeof(*b->offsets));
    b->metadata = ac_join(m, symbol, "Mm");
    char *destroy = ac_join(m, symbol, "MmD");
    if (!me_ok(m)) { free(destroy); return false; }
    if (count) memcpy(b->fields, captures, (size_t)count * sizeof(*captures));
    for (int i = 0; i < count; ++i) {
        int from = captures[i].metadata_from;
        if (from < 0 || from > i || (from && ac_box_dynamic(b, from - 1)))
            me_fail(m, "async call: metadata must be an earlier capture");
        if (captures[i].type.meta.kind == AF_META_MEM && !from)
            me_fail(m, "async call: a box needs constant or captured metadata");
        if (ac_box_dynamic(b, i)) {
            if (!from) me_fail(m, "async call: a capture of unknown layout needs captured metadata");
            continue;
        }
        uint32_t size = ac_size(m, captures[i].type), align = ac_align(captures[i].type);
        if (size > INT32_MAX / 2 || b->size > INT32_MAX / 2 - align) {
            me_fail(m, "async call: captures too large");
            break;
        }
        if (align > b->align) b->align = align;
        b->offsets[i] = (b->size + align - 1) & ~(align - 1);
        b->size = b->offsets[i] + size;
    }
    if (me_ok(m) && af_free_symbol(m, destroy) && af_free_symbol(m, b->metadata)) {
        int t = mod->text, data = mod->mod->secs.data_const;
        cg_emit_align_text(mod->mod);
        me_def_here(m, destroy, t, false, false, false);
        ac_box_destroy(m, t, b);
        /* The runtime's metadata pointer is 16 bytes in. */
        me_align(m, data, 3);
        me_def_here(m, b->metadata, data, false, false, false);
        me_emit_ptr(m, data, destroy);
        me_emit_u64(m, data, 0);            /* no value witnesses */
        me_emit_u64(m, data, 0x400);        /* a local variable box */
        me_emit_u64(m, data, 16);           /* offset of the first field */
        me_emit_u64(m, data, 0);            /* no reflection */
    }
    free(destroy);
    return me_ok(m);
}

void af_box_free(AfBox *b) {
    free(b->fields);
    free(b->offsets);
    free(b->metadata);
    memset(b, 0, sizeof(*b));
}

void af_box_make(MeBuilder *m, int t, const AfBox *b, const AfValue *captures, AfMem object) {
    if (!me_ok(m)) return;
    bool dynamic = false;
    for (int i = 0; i < b->count; ++i) dynamic |= ac_box_dynamic(b, i);
    if (dynamic) {
        ac_box_walk(m, t, b, b->count, 0, captures);
        ac_mov(m, t, 1, 9);
        ac_mov(m, t, 2, 14);
    } else {
        me_emit_mov_imm64(m, t, 1, b->size);
        me_emit_mov_imm64(m, t, 2, b->align - 1);
    }
    me_emit_adr_sym(m, t, 0, b->metadata);
    ac_word(m, t, me_add_imm(0, 0, 16));
    me_emit_bl(m, t, "_swift_allocObject");
    af_store(m, t, 0, object, 8);
    /* Constant layouts first, because the walk reads metadata from the object. */
    for (int i = 0; i < b->count; ++i) {
        if (ac_box_dynamic(b, i)) continue;
        AfType type = b->fields[i].type;
        if (cg_abi_layout_of(type.abi).is_non_bitwise_takable) continue;
        uint32_t size = ac_size(m, type);
        if (size > 128) {
            ac_address(m, t, 1, captures[i]);
            af_load(m, t, 0, object, 8);
            af_address(m, t, 0, (AfMem){ 0, b->offsets[i] });
            me_emit_mov_imm64(m, t, 2, size);
            me_emit_bl(m, t, "_memcpy");
            continue;
        }
        af_load(m, t, 12, object, 8);
        ac_bytes(m, t, af_value((AfMem){ 12, b->offsets[i] }), captures[i], size);
    }
    for (int i = 0; i < b->count; ++i) {
        AfType type = b->fields[i].type;
        if (!ac_box_dynamic(b, i) && !cg_abi_layout_of(type.abi).is_non_bitwise_takable) continue;
        /* Metadata first: getting it may take a call. */
        if (b->fields[i].metadata_from) {
            af_load(m, t, 8, object, 8);
            ac_box_meta(m, t, b, i, 2, 8, NULL);
        } else if (ac_has_meta(type.meta)) {
            af_meta(m, t, 2, type.meta);
        } else {
            me_fail(m, "async call: moving this type needs its metadata");
        }
        af_load(m, t, 8, object, 8);
        ac_box_at(m, t, b, i, 8, 0);
        ac_address(m, t, 1, captures[i]);
        ac_witness(m, t, 2, AC_TAKE);
    }
}

AfValue af_box_field(MeBuilder *m, int t, const AfBox *b, AfMem object, int i, AfMem address) {
    if (i < 0 || i >= b->count) {
        me_fail(m, "async call: no such capture");
    } else if (me_ok(m)) {
        af_load(m, t, 8, object, 8);
        ac_box_at(m, t, b, i, 8, 8);
        af_store(m, t, 8, address, 8);
    }
    return af_value_at(address);
}

void af_closure(MeBuilder *m, int t, const char *descriptor, const AfMem *object, AfMem out) {
    if (object) af_load(m, t, 10, *object, 8);
    af_store(m, t, object ? 10 : 31, af_at(out, 8), 8);
    af_meta(m, t, 9, (AfMeta){ .kind = AF_META_SYMBOL, .symbol = descriptor });
    af_store(m, t, 9, out, 8);
}

/* ---- Thunks ---- */

static AfValue ac_source(AfFunc *f, const AfThunk *k, const AfArgs *in, AfSource s) {
    MeBuilder *m = af_builder(f);
    AfValue none = { { 22, 0 }, false };
    if (s.kind == AF_SOURCE_PARAM && s.index >= 0 && s.index < k->outer->nparams)
        return in->params[s.index];
    if (s.kind == AF_SOURCE_CAPTURE && k->box && k->outer->context)
        return af_box_field(m, af_text(f), k->box, in->context, s.index, af_slot(f, 8, 8));
    me_fail(m, "async call: invalid source of a thunk argument");
    return none;
}

static size_t ac_here(MeBuilder *m, int t) {
    MeSec *s = me_section(m, t);
    return s ? s->len : 0;
}

void af_box_error(MeBuilder *m, int t, AfType type, AfMeta witness, AfValue error, AfMem out,
                  AfMem address) {
    if (!ac_has_meta(type.meta) || !ac_has_meta(witness)) {
        me_fail(m, "async call: boxing an error needs its metadata and conformance");
        return;
    }
    af_meta(m, t, 9, witness);
    af_store(m, t, 9, address, 8);
    size_t wrap = 0, done = 0;
    bool foreign = !ac_trivial(type);   /* it can be or hold an NSError, which is used itself */
    if (foreign) {
        af_meta(m, t, 1, type.meta);
        af_load(m, t, 2, address, 8);
        ac_address(m, t, 0, error);
        me_emit_bl(m, t, AF_EMBEDDED_ERROR);
        af_store(m, t, 0, out, 8);
        wrap = me_emit_cbz_x_ph(m, t, 0);
        af_destroy_value(m, t, type, error);
        done = me_emit_b_ph(m, t);
        me_patch_cb(m, t, wrap, ac_here(m, t));
    }
    af_meta(m, t, 0, type.meta);
    af_load(m, t, 1, address, 8);
    ac_word(m, t, me_movz_x(2, 0));     /* no initial value */
    ac_word(m, t, me_movz_x(3, 0));
    me_emit_bl(m, t, "_swift_allocError");
    af_store(m, t, 0, out, 8);
    af_store(m, t, 1, address, 8);
    af_move_value(m, t, type, af_value_at(address), error);
    if (foreign) me_patch_b(m, t, done, ac_here(m, t));
}

/* Destroy what the thunk was given and the callee only borrowed. */
static void ac_thunk_cleanup(AfFunc *f, const AfThunk *k, const AfValue *params, const bool *drop) {
    for (int i = 0; i < k->inner->nparams; ++i)
        if (drop[i])
            af_destroy_value(af_builder(f), af_text(f), k->inner->params[i].type, params[i]);
}

bool af_thunk(AfModule *mod, const AfThunk *k) {
    MeBuilder *m = &mod->mod->me;
    const AfPlan *outer = k->outer, *inner = k->inner;
    if (!me_ok(m)) return false;
    if (outer->nresults != inner->nresults)
        return me_fail(m, "async call: a thunk cannot change the number of results");
    if (inner->error != AF_NO_ERROR &&
        (outer->error == AF_NO_ERROR ||
         (inner->error == AF_ANY_ERROR && outer->error == AF_TYPED_ERROR)))
        return me_fail(m, "async call: a thunk cannot drop or narrow an error");
    AfArgs in;
    AfFunc *f = af_enter_plan(mod, outer, k->symbol, k->linkage, &in);
    int t = mod->text;
    AfValue *params = ac_array(m, inner->nparams, sizeof(*params));
    AfValue *results = ac_array(m, inner->nresults, sizeof(*results));
    AfMeta *generics = ac_array(m, inner->ngenerics, sizeof(*generics));
    bool *drop = ac_array(m, inner->nparams, sizeof(*drop));
    if (!f || !me_ok(m)) goto done;

    for (int i = 0; i < inner->nparams; ++i) {
        AfSource s = k->params[i];
        params[i] = ac_source(f, k, &in, s);
        if (!me_ok(m)) goto done;
        AfType type = inner->params[i].type;
        bool given = s.kind == AF_SOURCE_PARAM && outer->params[s.index].owned;
        if (given && !inner->params[i].owned) {
            drop[i] = true;
        } else if (!given && inner->params[i].owned) {
            AfMem copy = af_slot(f, ac_size(m, type), ac_align(type));
            af_copy_value(m, t, type, af_value(copy), params[i]);
            params[i] = af_value(copy);
        }
    }
    for (int i = 0; i < outer->nparams; ++i) {
        /* An owned argument that goes nowhere would leak, one used twice would be
         * destroyed twice. */
        int uses = 0;
        for (int j = 0; j < inner->nparams; ++j)
            uses += k->params[j].kind == AF_SOURCE_PARAM && k->params[j].index == i;
        if (outer->params[i].owned && uses != 1)
            me_fail(m, "async call: a thunk must use an owned argument once");
    }
    for (int i = 0; i < inner->ngenerics; ++i) {
        AfSource s = k->generics[i];
        if (s.kind == AF_SOURCE_META) {
            generics[i] = s.meta;
        } else if (s.kind == AF_SOURCE_GENERIC && s.index >= 0 && s.index < outer->ngenerics) {
            generics[i] = in.generics[s.index];
        } else if (s.kind == AF_SOURCE_CAPTURE) {
            AfMem slot = af_slot(f, 8, 8);
            AfMem mem = ac_mem(m, t, ac_source(f, k, &in, s), 9);
            af_load(m, t, 9, mem, 8);
            af_store(m, t, 9, slot, 8);
            generics[i] = (AfMeta){ .kind = AF_META_MEM, .mem = slot };
        } else {
            me_fail(m, "async call: invalid source of thunk metadata");
        }
    }
    AfCallee callee = k->callee;
    if (k->callee_capture) {
        AfMem thick = af_slot(f, 16, 8);
        AfValue v = ac_source(f, k, &in, (AfSource){ .kind = AF_SOURCE_CAPTURE,
                                                     .index = k->callee_capture - 1 });
        ac_bytes(m, t, af_value(thick), v, 16);
        callee = (AfCallee){ .kind = AF_CALLEE_CLOSURE, .mem = thick };
    } else if (callee.kind == AF_CALLEE_DESCRIPTOR) {
        int self = inner->self;
        if (self < 0 || inner->param_routes[self].address) {
            me_fail(m, "async call: a class method thunk needs an object");
            goto done;
        }
        AfMem object = af_slot(f, 8, 8), entry = af_slot(f, 8, 8);
        ac_bytes(m, t, af_value(object), params[self], 8);
        af_vtable_entry(m, t, object, k->vtable_offset, entry);
        callee.mem = entry;
    } else if (callee.kind != AF_CALLEE_SYMBOL) {
        me_fail(m, "async call: invalid callee of a thunk");
        goto done;
    }
    for (int i = 0; i < inner->nresults; ++i) {
        AfType type = inner->results[i].type;
        results[i] = outer->result_routes[i].address ? af_value_at(in.results[i]) :
            af_value(af_slot(f, ac_size(m, type), ac_align(type)));
    }
    AfCallArgs args = { .params = params, .generics = generics, .results = results };
    bool in_place = false;
    AfType error_type = inner->error_type.type;
    if (inner->error != AF_NO_ERROR) {
        args.on_error = af_block(f);
        if (inner->error == AF_ANY_ERROR) {
            args.error = af_value(af_slot(f, 8, 8));
        } else if (outer->error == AF_TYPED_ERROR && outer->error_route.address) {
            args.error = af_value_at(in.error);
            in_place = true;
        } else {
            args.error = af_value(af_slot(f, ac_size(m, error_type), ac_align(error_type)));
        }
    }
    af_invoke(f, inner, callee, &args);
    ac_thunk_cleanup(f, k, params, drop);
    af_give(f, outer, &in, results);
    if (inner->error != AF_NO_ERROR) {
        af_place(f, args.on_error);
        ac_thunk_cleanup(f, k, params, drop);
        if (inner->error == AF_TYPED_ERROR && outer->error == AF_ANY_ERROR) {
            AfMem box = af_slot(f, 8, 8), address = af_slot(f, 8, 8);
            af_box_error(m, t, error_type, k->error_witness, args.error, box, address);
            args.error = af_value(box);
        }
        af_raise(f, outer, &in, in_place ? NULL : &args.error);
    }
done:
    if (f) af_end(f);
    af_args_free(&in);
    free(params);
    free(results);
    free(generics);
    free(drop);
    return me_ok(m);
}
