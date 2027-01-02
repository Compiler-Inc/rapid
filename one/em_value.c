/*
 * em_value.c: copying and destroying a value of any type.
 */
#include "em_regalloc.h"
#include "em_value.h"
#include "ir_pass.h"

#include <stdio.h>
#include <string.h>

/* ---- Instructions ---- */

void ev_move(EmFn *e, int to, int from) {
    if (to != from) em_word(e, me_mov_x(to, from));
}

void ev_call(EmFn *e, int reg) { em_word(e, 0xD63F0000u | (uint32_t)reg << 5); }

void ev_call_witness(EmFn *e, int meta, int witness) {
    em_load(e, 8, (EmMem){(uint8_t)meta, EV_VWT}, 8);
    em_load(e, 8, (EmMem){8, witness}, 8);
    ev_call(e, 8);
}

bool ev_refuse(EmFn *e, OneWhy why, OneCap cap, const char *text) {
    return one_refuse(e->cx, ONE_EMIT, why, cap, one_no_loc(), "%s", text);
}

static uint32_t next_chunk(uint32_t left) { return left >= 8 ? 8 : left >= 4 ? 4 : left >= 2 ? 2 : 1; }

void ev_zero(EmFn *e, EmMem to, uint32_t size) {
    for (uint32_t done = 0, n; done < size; done += n) {
        if (size - done >= 16 && em_pair_ok(em_at(to, done))) {
            em_word(e, em_pair_word(0xa9000000u, EV_ZERO, EV_ZERO, em_at(to, done)));
            n = 16;
            continue;
        }
        n = next_chunk(size - done);
        em_store(e, EV_ZERO, em_at(to, done), n);
    }
}

bool ev_pin(EmFn *e, EmMem *m) {
    if (m->base >= 19) return true;
    int held = em_hold(e);
    if (held < 0) return false;
    em_lea(e, held, *m);
    *m = (EmMem){(uint8_t)held, 0};
    return true;
}

/* ---- IR values ---- */

void ev_value_to(EmFn *e, EmMem to, const IrValue *v) {
    uint32_t size = ev_size(e, v);
    if (!size) return;
    int rh = em_reg_of(e, v);
    if (rh) em_store(e, rh, to, size);
    else if ((rh = em_fp_reg_of(e, v))) em_store_fp(e, rh, to, size);
    else em_copy_bytes(e, to, em_home(e, v), size);
}

void ev_value_from(EmFn *e, const IrValue *v, EmMem from) {
    uint32_t size = ev_size(e, v);
    if (!size) return;
    int rh = em_reg_of(e, v);
    if (rh) em_load(e, rh, from, size);
    else if ((rh = em_fp_reg_of(e, v))) em_load_fp(e, rh, from, size);
    else em_copy_bytes(e, em_home(e, v), from, size);
}

/* A dead trivial constructor may have been assembled field by field.
 * Keep any other uses of the reads and the checks guarding them. */
static void drop_payload(EmFn *e, IrValue *v) {
    IrInst *d = v->def;
    if (v->uses || v == e->f->self_from || v->own != IR_NONE || !d ||
        (d->op != IR_STRUCT_OP && d->op != IR_TUPLE_OP)) return;
    const TlInfo *t = tl_info(e->cx, v->ty, e->f->generics);
    if (!t || !t->fixed || !t->is.known || !t->is.trivial) return;
    for (uint32_t k = 0; k < d->operand_count; ++k)
        if (d->operands[k]->own != IR_NONE) return;
    ir_remove(d);
    for (uint32_t k = 0; k < d->operand_count; ++k) {
        IrValue *field = d->operands[k];
        if (field->uses || field == e->f->self_from || !field->def || !field->def->block ||
            field->def->op != IR_LOAD_OP || (field->def->at.flags & ~IR_F_IMPLICIT) != IR_F_TRIVIAL) continue;
        IrValue *addr = field->def->operands[0];
        ir_remove(field->def);
        if (!addr->uses && addr != e->f->self_from && addr->def &&
            (addr->def->op == IR_STRUCT_ELEMENT_ADDR_OP || addr->def->op == IR_TUPLE_ELEMENT_ADDR_OP))
            ir_remove(addr->def);
    }
}

/* An empty comparison operand can leave a closed zero-byte lifetime
 * between a case load and its switch. Nothing escapes this sequence. */
static IrInst *enum_cleanup_end(EmFn *e, IrInst *sw) {
    IrInst *pop = sw->prev, *load = pop ? pop->prev : NULL;
    if (!load || pop->op != IR_DEALLOC_STACK_OP || pop->operand_count != 1 ||
        load->op != IR_LOAD_OP || load->operand_count != 1 || load->result_count != 1 ||
        !(load->at.flags & IR_F_TRIVIAL) || load->results[0]->uses || load->results[0] == e->f->self_from)
        return sw;
    IrValue *v = pop->operands[0];
    if (load->operands[0] != v || v->uses != 2 || v == e->f->self_from || !v->def ||
        v->def != load->prev || v->def->op != IR_ALLOC_STACK_OP) return sw;
    const TlInfo *t = tl_info(e->cx, v->ty, e->f->generics);
    return t && t->fixed && t->is.known && t->is.trivial && !t->size ? v->def : sw;
}

/* When every incoming edge constructs a known case only to switch
 * on it, lower the payload as an ordinary edge argument. This avoids
 * constructing, shuffling and reloading a tagged frame temporary. */
static bool enum_join(EmFn *e, IrBlock *bb) {
    IrInst *sw = bb->last;
    if (!sw || sw->op != IR_SWITCH_ENUM_OP || !sw->operand_count ||
        sw->operands[0]->uses != 1 ||
        sw->operands[0] == e->f->self_from || !sw->at.cases ||
        sw->at.case_count != sw->at.succ_count || sw->at.case_count > 8 ||
        !bb->preds.count || bb->preds.count > 32) return false;
    bool owned = sw->operands[0]->own == IR_OWNED;
    if (owned) {
        /* Preserve a complete ownership transfer. Every incoming store
         * initializes the same private local, which is taken exactly
         * once. The selected edge must consume the original payload. */
        if (sw->operand_count != 1 || bb->params.count) return false;
    } else if (sw->operands[0]->own != IR_NONE) return false;
    /* Accept either an edge argument or a private local with one
     * initialization per edge and a single load immediately before pop. */
    IrInst *read = NULL;
    IrValue *local = NULL;
    if (!bb->params.count) {
        read = sw->operands[0]->def;
        if (!read || read->block != bb || read->op != IR_LOAD_OP || read->operand_count != 1 ||
            (read->at.flags & ~IR_F_IMPLICIT) != (owned ? IR_F_TAKE : IR_F_TRIVIAL)) return false;
        local = read->operands[0];
        if (!local->def || local->def->op != IR_ALLOC_STACK_OP || local == e->f->self_from ||
            local->uses != bb->preds.count + 2 || !read->next || read->next->op != IR_DEALLOC_STACK_OP ||
            !read->next->operand_count || read->next->operands[0] != local) return false;
    } else if (bb->params.count != 1 || sw->operands[0] != bb->params.items[0]) return false;
    if (owned && (!read || bb->first != read || read->next->next != sw)) return false;
    IrInst *end = enum_cleanup_end(e, sw);
    unsigned cleanup = 0;
    for (const IrInst *it = bb->first; it != end; it = it->next) {
        if (it == read) continue;
        if (++cleanup > 4 || it->result_count || it->operand_count != 1 ||
            (it->op != IR_END_BORROW_OP && it->op != IR_DEALLOC_STACK_OP &&
             (it->op != IR_DESTROY_ADDR_OP || bb->preds.count > 2))) return false;
        if (it->op != IR_END_BORROW_OP) {
            const IrValue *slot = it->operands[0];
            if (!slot->def || slot->def->op != IR_ALLOC_STACK_OP) return false;
            const TlInfo *info = tl_info(e->cx, slot->ty, e->f->generics);
            if (!info || !info->fixed) return false;
        }
    }
    const TlInfo *t = tl_info(e->cx, sw->operands[0]->ty, e->f->generics);
    if (!t || !t->fixed || !t->is.known || t->is.address_only ||
        (owned ? !t->takable : !t->is.trivial)) return false;
    if (local && ((!owned && t->size <= 8) || t->addressable)) return false;
    IrBlock *dest[32];
    IrValue *arg[32];
    bool loaded = false;
    IrInst *uses[32];
    for (uint32_t j = 0; j < bb->preds.count; ++j) {
        IrInst *br = bb->preds.items[j]->last;
        if (!br || br->op != IR_BR_OP || br->operand_count != (local ? 0u : 1u) || br->at.succ_count != 1 ||
            br->at.succs[0].block != bb) return false;
        IrInst *use = br;
        if (local) {
            use = br->prev;
            while (!owned && use && use->op == IR_DEALLOC_STACK_OP) use = use->prev;
            if (!use || use->op != IR_STORE_OP || use->operand_count != 2 ||
                (use->at.flags & ~IR_F_IMPLICIT) != (owned ? IR_F_INIT : IR_F_TRIVIAL) ||
                use->operands[1] != local) return false;
        }
        if (use->operands[0]->uses != 1 || use->operands[0] == e->f->self_from) return false;
        const IrInst *make = use->operands[0]->def;
        /* One incoming value may still need a tag test. Sink the
         * switch onto that edge and bypass it on known cases. */
        if (!owned && local && !loaded && bb->preds.count > 1 && sw->operand_count == 1 &&
            bb->first == read && end == sw && use == br->prev && make && make == use->prev &&
            make->op == IR_LOAD_OP && (make->at.flags & ~IR_F_IMPLICIT) == IR_F_TRIVIAL &&
            make->result_count == 1 && make->results[0]->own == IR_NONE &&
            make->results[0]->ty == local->ty) {
            loaded = true;
            uses[j] = use;
            dest[j] = NULL;
            arg[j] = make->results[0];
            continue;
        }
        if (!make || make->op != IR_ENUM_OP || make != use->prev || !make->at.decl ||
            make->operand_count > 1 || make->result_count != 1) return false;
        if (owned && make->results[0]->own != IR_OWNED &&
            (make->operand_count || make->results[0]->own != IR_NONE)) return false;
        uses[j] = use;
        uint32_t k = 0;
        while (k < sw->at.case_count && sw->at.cases[k].decl != make->at.decl) ++k;
        if (k == sw->at.case_count) return false;
        const IrSucc *edge = sw->at.succs + k;
        IrBlock *to = edge->block;
        if (to == bb || to->params.count > 1 || edge->count > to->params.count) return false;
        if (owned && (edge->count || sw->at.cases[k].is_default ||
                      to->params.count != make->operand_count)) return false;
        IrValue *v = NULL;
        if (edge->count) {
            if (edge->first >= sw->operand_count) return false;
            v = sw->operands[edge->first];
        } else if (to->params.count) {
            if (!make->operand_count) return false;
            v = make->operands[0];
        }
        if (v && (v->ty != to->params.items[0]->ty || v->is_addr || v == e->f->self_from ||
                  (v->own != IR_NONE && !(owned && v->own == IR_OWNED)) ||
                  to->params.items[0]->is_addr || to->params.items[0]->own != v->own)) return false;
        dest[j] = to;
        arg[j] = v;
    }
    for (uint32_t j = 0; j < bb->preds.count; ++j) {
        IrBlock *pred = bb->preds.items[j];
        IrInst *br = pred->last, *make = uses[j]->prev;
        if (local) {
            ir_remove(uses[j]);
            br->operands = ONE_NEW(e->cx->scratch, IrValue *);
        } else --br->operands[0]->uses;
        if (dest[j]) {
            IrValue *payload = make->operand_count ? make->operands[0] : NULL;
            ir_remove(make);
            if (payload && payload != arg[j]) drop_payload(e, payload);
        }
        /* Keep cleanup in order, just before the selected edge. */
        IrInst *tail = br->prev;
        for (const IrInst *it = bb->first; it != end; it = it->next) {
            if (it == read || (local && it->op == IR_DEALLOC_STACK_OP && it->operands[0] == local)) continue;
            IrInst *copy = ONE_NEW(e->cx->scratch, IrInst);
            *copy = *it;
            copy->block = pred;
            copy->prev = tail;
            copy->operands = ONE_NEW(e->cx->scratch, IrValue *);
            copy->operands[0] = it->operands[0];
            copy->operands[0]->uses++;
            if (tail) tail->next = copy;
            else pred->first = copy;
            tail = copy;
        }
        br->prev = tail;
        if (tail) tail->next = br;
        else pred->first = br;
        br->operands[0] = arg[j];
        if (arg[j]) arg[j]->uses++;
        br->operand_count = arg[j] ? 1 : 0;
        if (!dest[j]) {
            br->op = sw->op;
            br->at = sw->at;
        } else br->at.succs[0] = (IrSucc){dest[j], 0, br->operand_count};
    }
    for (const IrInst *it = bb->first; it != end; it = it->next) it->operands[0]->uses--;
    for (uint32_t k = 0; k < sw->operand_count; ++k) sw->operands[k]->uses--;
    if (local) {
        local->uses = 0;
        ir_remove(local->def);
    }
    return true;
}

/* Read-only projections of a fixed local have no tag-clearing side
 * effects. Walk back from dead leaves before choosing payload homes. */
static bool enum_local_part(EmFn *e, const IrValue *v) {
    for (unsigned depth = 0; v && v->def && depth < 8; ++depth) {
        const IrInst *d = v->def;
        if (d->operand_count != 1) break;
        if (d->op == IR_ENUM_DATA_ADDR_OP) {
            const IrValue *slot = d->operands[0];
            return slot->def && slot->def->op == IR_ALLOC_STACK_OP &&
                   tl_enum(e->cx, slot->ty, e->f->generics);
        }
        if (d->op != IR_TUPLE_ELEMENT_ADDR_OP && d->op != IR_STRUCT_ELEMENT_ADDR_OP) break;
        v = d->operands[0];
    }
    return false;
}

/* A switch can supply the case payload before its explicit arguments.
 * Omit that copy only if every incoming edge supplies the same unused
 * implicit position. The remaining edge arguments stay in order. */
static void omit_dead_payload(EmFn *e, IrBlock *bb) {
    if (!bb->params.count || !bb->preds.count || bb->preds.count > 32) return;
    const IrValue *v = bb->params.items[0];
    if (v->uses || v->is_addr || v->own != IR_NONE || v == e->f->self_from) return;
    for (uint32_t j = 0; j < bb->preds.count; ++j) {
        const IrInst *t = bb->preds.items[j]->last;
        if (t->op != IR_SWITCH_ENUM_OP || t->at.succ_count > 32) return;
        for (uint32_t k = 0; k < t->at.succ_count; ++k)
            if (t->at.succs[k].block == bb && t->at.succs[k].count != bb->params.count - 1) return;
    }
    const TlInfo *t = tl_info(e->cx, v->ty, e->f->generics);
    if (!t || !t->is.known || !t->fixed || !t->is.trivial || t->is.address_only) return;
    --bb->params.count;
    for (uint32_t j = 0; j < bb->params.count; ++j) {
        bb->params.items[j] = bb->params.items[j + 1];
        bb->params.items[j]->index = j;
    }
}

static void enum_insert_before(IrInst *at, IrInst *i) {
    i->block = at->block;
    i->prev = at->prev;
    i->next = at;
    if (at->prev) at->prev->next = i;
    else at->block->first = i;
    at->prev = i;
}

static bool enum_plain_payload(EmFn *e, const TlEnum *en, const Dcl *decl) {
    for (uint32_t c = 0; c < en->case_count; ++c) {
        const TlCase *item = &en->cases[c];
        if (item->decl != decl || !item->payload) continue;
        const TlInfo *p = tl_info(e->cx, item->payload, e->f->generics);
        if (!p || !p->fixed || !p->is.known || !p->is.trivial) return false;
        for (uint32_t j = 0; j < item->bit_count; ++j)
            if (item->bits[j].offset < p->size) return false;
        return true;
    }
    return false;
}

/* Read a tag and its fields from the original address. The private
 * snapshot must have exactly one payload projection on a selected edge.
 * Its entire address tree has to end in trivial loads, before any
 * effects in that block. A delayed leaf can be read at the same point
 * since the snapshot already read the entire initialized value. */
static IrInst *enum_reads(EmFn *e, IrInst *root, IrInst **loads) {
    IrValue *parts[16] = {root->results[0]};
    uint32_t n = 1, pending = parts[0]->uses;
    IrInst *i = root->next;
    while (pending) {
        IrValue *last = parts[n - 1];
        if (pending == 1 && last->uses == 1 && last->def->next == i && loads[last->id]) {
            IrInst *read = loads[last->id];
            if (!read->block || read->operands[0] != last || read->results[0] == e->f->self_from)
                return NULL;
            if (read != i) {
                const TlInfo *t = tl_info(e->cx, last->ty, e->f->generics);
                if (!t || !t->fixed || !t->is.known || !t->is.trivial || t->size > 8) return NULL;
                if (read->prev) read->prev->next = read->next;
                else read->block->first = read->next;
                read->next->prev = read->prev;
                enum_insert_before(i, read);
                read->results[0]->block = root->block;
            }
            return read;
        }
        if (!i || i->operand_count != 1 || i->result_count != 1 || n == 16) return NULL;
        uint32_t j = 0;
        while (j < n && parts[j] != i->operands[0]) ++j;
        if (j == n) return NULL;
        --pending;
        if (i->op == IR_STRUCT_ELEMENT_ADDR_OP || i->op == IR_TUPLE_ELEMENT_ADDR_OP) {
            uint32_t offset;
            if (!tl_field_offset(e->cx, parts[j]->ty, i->at.decl, i->at.index, e->f->generics, &offset) ||
                i->results[0] == e->f->self_from) return NULL;
            parts[n++] = i->results[0];
            pending += i->results[0]->uses;
        } else if (i->op != IR_LOAD_OP || !(i->at.flags & IR_F_TRIVIAL)) return NULL;
        if (!pending) return i;
        i = i->next;
    }
    return NULL;
}

typedef struct ViewUse {
    const IrInst *inst;
    uint32_t operand;
    struct ViewUse *next;
} ViewUse;

typedef struct ViewIndex {
    ViewUse **users;
    ViewUse **preds;
} ViewIndex;

static ViewIndex view_index(EmFn *e);
static bool record_uses(EmFn *e, ViewUse **uses, const IrValue *addr, const IrInst *init, unsigned depth);
static bool record_window(const IrInst *start, const IrValue *src, const IrValue *dst);

static void enum_snapshot(EmFn *e, IrInst *sw, const uint32_t *ends,
                          IrInst **loads, ViewIndex *index) {
    bool by_addr = sw->op == IR_SWITCH_ENUM_ADDR_OP;
    if ((!by_addr && sw->op != IR_SWITCH_ENUM_OP) || sw->operand_count != 1 ||
        !sw->at.cases || sw->at.case_count != sw->at.succ_count || sw->at.succ_count > 8) return;
    IrInst *end = sw->prev && sw->prev->op == IR_END_BORROW_OP ? sw->prev : NULL;
    if (end && (end->operand_count != 1 || end->result_count)) return;
    IrInst *store = end ? end->prev : sw->prev;
    if (!store || store->op != IR_STORE_OP || store->operand_count != 2 ||
        !(store->at.flags & IR_F_TRIVIAL)) return;
    IrValue *v = store->operands[0], *slot = store->operands[1];
    IrInst *load = v->def;
    if (sw->operands[0] != (by_addr ? slot : v) || v->uses != (by_addr ? 1u : 2u) ||
        v->own != IR_NONE || v->is_addr || v == e->f->self_from || v->ty != slot->ty ||
        !slot->def || slot->def->op != IR_ALLOC_STACK_OP || slot == e->f->self_from ||
        slot->uses != ends[slot->id] + 2 + by_addr || !load || load != store->prev ||
        load->op != IR_LOAD_OP || !(load->at.flags & IR_F_TRIVIAL) || load->operand_count != 1 ||
        load->operands[0]->ty != slot->ty) return;
    const TlInfo *t = tl_info(e->cx, v->ty, e->f->generics);
    const TlEnum *en = tl_enum(e->cx, v->ty, e->f->generics);
    if (!t || !t->fixed || !t->is.known || !t->is.trivial || t->size <= 8 || !en) return;
    IrInst *root = NULL;
    for (uint32_t k = 0; k < sw->at.succ_count; ++k) {
        IrBlock *bb = sw->at.succs[k].block;
        if (bb->params.count || bb->preds.count != 1 || bb == sw->block ||
            bb == e->f->blocks.items[0]) return;
        IrInst *i = bb->first;
        if ((i->op != IR_ENUM_DATA_ADDR_OP && i->op != IR_TAKE_ENUM_DATA_ADDR_OP) ||
            i->operand_count != 1 || i->operands[0] != slot) continue;
        if (sw->at.cases[k].is_default || sw->at.cases[k].decl != i->at.decl ||
            i->result_count != 1 || i->results[0] == e->f->self_from) return;
        if (!enum_plain_payload(e, en, i->at.decl)) return;
        root = i;
    }
    if (!root) return;
    IrInst *last = enum_reads(e, root, loads);
    if (!last) {
        /* A delayed read through several projections can stay in a
         * local if none of its bytes can change during the snapshot.
         * The only new users introduced here are read-only. */
        const IrValue *src = load->operands[0];
        if (end || !src->def || src->def->op != IR_ALLOC_STACK_OP || src == slot ||
            src == e->f->self_from) return;
        if (!index->users) *index = view_index(e);
        if (!record_uses(e, index->users, src, NULL, 0) ||
            !record_uses(e, index->users, root->results[0], store, 1) ||
            !record_window(store, src, slot)) return;
    }
    if (end) {
        for (uint32_t k = 0; k < sw->at.succ_count; ++k) {
            IrBlock *bb = sw->at.succs[k].block;
            IrInst *before = bb == root->block ? last->next : bb->first;
            IrInst *copy = ONE_NEW(e->cx->scratch, IrInst);
            *copy = *end;
            copy->operands = ONE_NEW(e->cx->scratch, IrValue *);
            copy->operands[0] = end->operands[0];
            ++copy->operands[0]->uses;
            enum_insert_before(before, copy);
        }
        ir_remove(end);
    }
    root->op = IR_ENUM_DATA_ADDR_OP;
    sw->op = IR_SWITCH_ENUM_ADDR_OP;
    --sw->operands[0]->uses;
    --slot->uses;
    root->operands[0] = sw->operands[0] = load->operands[0];
    sw->operands[0]->uses += 2;
    ir_remove(store);
    ir_remove(load);
}

static bool enum_optional_single_ref(EmFn *e, const Ty *t, EmMem at, const EvClear *clear,
                                     const Ty **payload_out);

/* In the private emission body, make the successful edge's word move
 * explicit. A taken nullable reference already has its payload bits.
 * The empty edge transfers nothing. Leave tag removal, multiword cases
 * and edges with additional arguments to the general switch emitter. */
static void enum_reference_edge(EmFn *e, IrInst *sw) {
    if (sw->op != IR_SWITCH_ENUM_OP || sw->operand_count != 1 || sw->at.succ_count != 2 ||
        sw->at.case_count != 2 || !sw->at.cases) return;
    IrValue *v = sw->operands[0];
    const Ty *payload;
    if (v->own != IR_OWNED || v->uses != 1 || v == e->f->self_from || !v->def ||
        v->def->op != IR_LOAD_OP || v->def->block != sw->block ||
        !(v->def->at.flags & IR_F_TAKE) || (v->def->at.flags & IR_F_COPY) ||
        !enum_optional_single_ref(e, v->ty, (EmMem){0}, NULL, &payload)) return;
    const TlEnum *en = tl_enum(e->cx, v->ty, e->f->generics);
    const TlCase *some = en->cases[0].payload ? en->cases : en->cases + 1;
    unsigned k = sw->at.cases[0].decl == some->decl ? 0 : 1;
    IrSucc *s = &sw->at.succs[k], *other = &sw->at.succs[1 - k];
    if (sw->at.cases[k].decl != some->decl || sw->at.cases[k].is_default ||
        s->count || other->count || s->block->params.count != 1 || other->block->params.count) return;
    const IrValue *to = s->block->params.items[0];
    const TlInfo *t = tl_info(e->cx, payload, e->f->generics);
    if (to->ty != payload || to->is_addr || to->own != IR_OWNED || to == e->f->self_from ||
        !t || !t->fixed || !t->is.single_ref || t->size != 8 || !t->takable) return;
    sw->operands = ONE_NEW_N(e->cx->scratch, IrValue *, 2);
    sw->operands[0] = sw->operands[1] = v;
    sw->operand_count = 2;
    ++v->uses;
    s->first = s->count = 1;
    other->first = k ? 1 : 2;
}

/* Borrowing a value into a fresh local just to inspect its word does
 * not require an address. Keep the original borrow scope and any copy
 * on its own path. Require a closed chain on both the local and the
 * raw pointer so that no writes or other aliases can intervene. */
static void borrow_word(EmFn *e, IrInst *store, IrInst **ends, IrInst **copies) {
    if (store->operand_count != 2 || store->result_count != 1) return;
    IrValue *src = store->operands[0], *slot = store->operands[1], *v = store->results[0];
    IrInst *copy = copies[v->id], *end = ends[slot->id];
    if (!end || end->op != IR_DEALLOC_STACK_OP || !ends[v->id] || ends[v->id]->op != IR_END_BORROW_OP ||
        !slot->def || slot->def->op != IR_ALLOC_STACK_OP || slot->def->result_count != 1 ||
        slot->uses != 2 || v->uses != (copy ? 3u : 2u) || src->is_addr || src->own != IR_GUARANTEED ||
        slot->ty != src->ty || v->ty != src->ty || slot == e->f->self_from || v == e->f->self_from)
        return;
    IrInst *ptr = store->next;
    if (!ptr || ptr->op != IR_ADDRESS_TO_POINTER_OP || ptr->operand_count != 1 ||
        ptr->operands[0] != v || ptr->result_count != 1 || ptr->results[0]->uses != 1) return;
    IrInst *addr = ptr->next;
    if (!addr || addr->op != IR_POINTER_TO_ADDRESS_OP || addr->operand_count != 1 ||
        addr->operands[0] != ptr->results[0] || addr->result_count != 1 ||
        addr->results[0]->uses != 1) return;
    IrInst *read = addr->next;
    if (!read || read->op != IR_LOAD_OP || !(read->at.flags & IR_F_TRIVIAL) ||
        read->operand_count != 1 || read->operands[0] != addr->results[0] ||
        read->result_count != 1 || read->results[0]->own != IR_NONE ||
        ptr->results[0] == e->f->self_from || addr->results[0] == e->f->self_from) return;
    const TlInfo *t = tl_info(e->cx, src->ty, e->f->generics);
    const Ty *ty = read->results[0]->ty;
    if (!t || !t->is.known || !t->fixed || t->size != 8 || !t->takable ||
        t->is.address_only || t->addressable || !ty_is(ty, TY_BUILTIN) ||
        !(sv_eq_cstr(ty->as.builtin, "Word") || sv_eq_cstr(ty->as.builtin, "Int64"))) return;
    if (copy) {
        if (!(copy->at.flags & IR_F_COPY) || copy->result_count != 1 || copy->results[0]->ty != src->ty ||
            copy->results[0]->own != IR_OWNED) return;
        copy->op = IR_COPY_VALUE_OP;
        copy->at.flags &= IR_F_IMPLICIT;
    }
    store->op = IR_BEGIN_BORROW_OP;
    store->operand_count = 1;
    --slot->uses;
    v->is_addr = false;
    v->own = IR_GUARANTEED;
    read->op = IR_UNCHECKED_BITCAST_OP;
    read->at = (IrAttrs){.ty = ty};
    read->operands[0] = v;
    ++v->uses;
    --addr->results[0]->uses;
    ir_remove(addr);
    ir_remove(ptr);
    ir_remove(end);
    ir_remove(slot->def);
}

/* Both arms of a diamond initialize the same temporary and immediately
 * test its case at the join. Preserve unrelated edge arguments. The
 * original condition already selects the case, so only the payload
 * needs storage. No other operation may observe the tagged bytes. */
static void enum_diamond(EmFn *e, IrBlock *bb, const uint32_t *ends, ViewIndex *index) {
    IrInst *sw = bb->last, *read = sw->prev;
    if (sw->op != IR_SWITCH_ENUM_OP || sw->operand_count != 1 || sw->at.succ_count != 2 ||
        sw->at.case_count != 2 || !sw->at.cases || bb->preds.count != 2 ||
        !read || read->op != IR_LOAD_OP || read->operand_count != 1 ||
        read->result_count != 1 || !(read->at.flags & IR_F_TRIVIAL) ||
        read->results[0] != sw->operands[0] || read->results[0]->uses != 1) return;
    IrValue *slot = read->operands[0];
    if (!slot->def || slot->def->op != IR_ALLOC_STACK_OP || slot->uses != 4 + ends[slot->id] ||
        slot == e->f->self_from || read->results[0] == e->f->self_from) return;
    IrInst *branch = slot->def->block->last;
    if (branch->op != IR_COND_BR_OP || branch->at.succ_count != 2 || !branch->operand_count ||
        branch->at.succs[0].block == branch->at.succs[1].block) return;
    IrInst *make[2];
    for (unsigned k = 0; k < 2; ++k) {
        IrBlock *p = branch->at.succs[k].block;
        IrInst *br = p->last, *store = br->prev;
        if (p->preds.count != 1 || p == bb || p == e->f->blocks.items[0] ||
            br->op != IR_BR_OP || br->at.succ_count != 1 || br->at.succs[0].block != bb ||
            !store || store->op != IR_STORE_OP || store->operand_count != 2 ||
            !(store->at.flags & IR_F_TRIVIAL) || store->operands[0]->ty != slot->ty ||
            store->operands[1] != slot || store->operands[0]->uses != 1 ||
            store->operands[0] == e->f->self_from) return;
        make[k] = store->prev;
        if (!make[k] || make[k]->op != IR_ENUM_OP || make[k]->result_count != 1 ||
            make[k]->results[0] != store->operands[0] ||
            !make[k]->at.decl || make[k]->operand_count > 1 ||
            sw->at.succs[k].count || sw->at.succs[k].block->params.count) return;
    }
    if (make[0]->operand_count == make[1]->operand_count) return;
    unsigned some = make[1]->operand_count;
    unsigned edge = sw->at.cases[0].decl == make[some]->at.decl ? 0 : 1;
    IrBlock *to = sw->at.succs[edge].block;
    IrInst *root = to->first;
    IrValue *payload = make[some]->operands[0];
    if (sw->at.cases[edge].is_default || sw->at.cases[edge].decl != make[some]->at.decl ||
        (!sw->at.cases[!edge].is_default && sw->at.cases[!edge].decl != make[!some]->at.decl) ||
        to->preds.count != 1 || to == e->f->blocks.items[0] ||
        root->op != IR_TAKE_ENUM_DATA_ADDR_OP || root->at.decl != make[some]->at.decl ||
        root->operand_count != 1 || root->result_count != 1 ||
        root->operands[0] != slot || root->results[0]->ty != payload->ty ||
        root->results[0] == e->f->self_from || payload->is_addr || payload->own != IR_NONE) return;
    const TlInfo *t = tl_info(e->cx, payload->ty, e->f->generics);
    const TlInfo *outer = tl_info(e->cx, slot->ty, e->f->generics);
    if (!t || !t->fixed || !t->is.known || !t->is.trivial || t->size <= 8 || t->is.address_only ||
        t->addressable || !outer || !outer->fixed || !outer->is.known || !outer->is.trivial ||
        outer->addressable || outer->is.address_only) return;
    if (!index->users) *index = view_index(e);
    IrValue *addr = root->results[0];
    for (const ViewUse *u = index->users[addr->id]; u; u = u->next)
        if (u->inst->op != IR_LOAD_OP || !(u->inst->at.flags & IR_F_TRIVIAL)) return;
    for (const ViewUse *u = index->users[addr->id]; u; u = u->next) {
        u->inst->operands[0] = slot;
        ++slot->uses;
        --addr->uses;
    }
    ir_remove(root);
    slot->def->at.ty = slot->ty = payload->ty;
    make[some]->next->operands[0] = payload;
    ++payload->uses;
    --make[some]->results[0]->uses;
    ir_remove(make[some]);
    ir_remove(make[!some]->next);
    ir_remove(make[!some]);
    --read->results[0]->uses;
    ir_remove(read);
    sw->op = IR_COND_BR_OP;
    sw->operands[0] = branch->operands[0];
    ++sw->operands[0]->uses;
    sw->at = (IrAttrs){.succs = sw->at.succs, .succ_count = 2};
    if (some != edge) {
        IrSucc tmp = sw->at.succs[0];
        sw->at.succs[0] = sw->at.succs[1];
        sw->at.succs[1] = tmp;
    }
}

void em_fold_enum_joins(EmFn *e, uint32_t *weights);
void em_fold_enum_joins(EmFn *e, uint32_t *weights) {
    IrFunc *f = e->f;
    uint32_t *ends = ONE_NEW_N(e->cx->scratch, uint32_t, f->value_count);
    IrInst **loads = ONE_NEW_N(e->cx->scratch, IrInst *, f->value_count);
    IrInst **last = ONE_NEW_N(e->cx->scratch, IrInst *, f->value_count);
    for (uint32_t b = 0; b < f->blocks.count; ++b) {
        for (IrInst *i = f->blocks.items[b]->last, *prev; i; i = prev) {
            prev = i->prev;
            if (i->op == IR_DEALLOC_STACK_OP && i->operand_count == 1) ++ends[i->operands[0]->id];
            if (i->operand_count == 1 && (i->op == IR_DEALLOC_STACK_OP || i->op == IR_END_BORROW_OP))
                last[i->operands[0]->id] = i;
            if (i->op == IR_LOAD_OP && i->operand_count == 1 && i->result_count == 1 &&
                (((i->at.flags & IR_F_TRIVIAL) && i->operands[0]->uses == 1) ||
                 ((i->at.flags & IR_F_COPY) && i->operands[0]->def &&
                  i->operands[0]->def->op == IR_STORE_BORROW_OP))) loads[i->operands[0]->id] = i;
            if (i->result_count != 1 || i->results[0]->uses || i->results[0] == f->self_from) continue;
            if ((i->op == IR_LOAD_OP && (i->at.flags & IR_F_TRIVIAL) && i->operand_count == 1 &&
                 enum_local_part(e, i->operands[0])) || enum_local_part(e, i->results[0])) ir_remove(i);
        }
    }
    for (uint32_t b = 0; b < f->blocks.count; ++b) {
        for (IrInst *i = f->blocks.items[b]->first; i; i = i->next)
            if (i->op == IR_STORE_BORROW_OP) borrow_word(e, i, last, loads);
        IrInst *sw = f->blocks.items[b]->last;
        if (sw->op != IR_SWITCH_ENUM_ADDR_OP || !sw->operand_count || !sw->prev) continue;
        IrInst *store = sw->prev;
        IrValue *slot = sw->operands[0];
        if (store->op != IR_STORE_OP || store->operand_count != 2 || !(store->at.flags & IR_F_TRIVIAL) ||
            store->operands[1] != slot || !slot->def || slot->def->op != IR_ALLOC_STACK_OP ||
            slot->uses != 2 + ends[slot->id] || slot == f->self_from) continue;
        IrValue *source = store->operands[0];
        if (source->own != IR_NONE || source->is_addr || source->ty != slot->ty ||
            !tl_enum(e->cx, slot->ty, f->generics)) continue;
        bool explicit = true;
        for (uint32_t k = 0; k < sw->at.succ_count; ++k)
            if (sw->at.succs[k].count != sw->at.succs[k].block->params.count) explicit = false;
        if (!explicit) continue;
        sw->op = IR_SWITCH_ENUM_OP;
        sw->operands[0] = source;
        source->uses++;
        slot->uses--;
        ir_remove(store);
    }
    for (uint32_t b = 1; b < f->blocks.count; ++b)
        omit_dead_payload(e, f->blocks.items[b]);
    ViewIndex index = {0};
    for (uint32_t b = 1; b < f->blocks.count; ++b)
        enum_diamond(e, f->blocks.items[b], ends, &index);
    index = (ViewIndex){0};
    for (uint32_t b = 0; b < f->blocks.count; ++b)
        enum_snapshot(e, f->blocks.items[b]->last, ends, loads, &index);
    uint32_t n = 1;
    for (uint32_t b = 1; b < f->blocks.count; ++b) {
        IrBlock *bb = f->blocks.items[b];
        if (enum_join(e, bb)) continue;
        weights[n] = weights[b];
        f->blocks.items[n++] = bb;
    }
    /* Make implicit reference edges explicit only after eliminating
     * known cases. The extra argument would hide a single-use take. */
    for (uint32_t b = 0; b < n; ++b) enum_reference_edge(e, f->blocks.items[b]->last);
    if (n == f->blocks.count) return;
    f->blocks.count = n;
    for (uint32_t b = 0; b < n; ++b) f->blocks.items[b]->preds.count = 0;
    for (uint32_t b = 0; b < n; ++b) {
        IrBlock *bb = f->blocks.items[b];
        const IrInst *term = bb->last;
        for (uint32_t k = 0; k < term->at.succ_count; ++k)
            *ONE_PUSH(e->cx->scratch, &term->at.succs[k].block->preds) = bb;
    }
}

/* Trivial fixed-size constructors may write directly to the destination
 * of their only store. The destination is a pinned local, disjoint from
 * all value homes. Walk back only over adjacent builders, never over an
 * observer of the old bytes. Offsets are measured down from the frame. */
static bool aggregate_temp(EmFn *e, const IrValue *v, uint32_t uses) {
    if (v->is_addr || v->own != IR_NONE || v->uses != uses || em_reg_of(e, v) || em_fp_reg_of(e, v))
        return false;
    const EmHome *h = e->homes + v->id;
    if (h->kind != EM_HOME_SLOT || !h->offset || (h->offset & EM_BUFFER) || !h->size || h->size > 64)
        return false;
    const TlInfo *t = tl_info(e->cx, v->ty, e->f->generics);
    return t && t->is.known && t->is.trivial && t->fixed && t->size == h->size;
}

static const EmHome *aggregate_local(EmFn *e, const IrValue *addr) {
    if (!addr->def || addr->def->op != IR_ALLOC_STACK_OP ||
        em_slot_reg_of(e, addr) || em_fp_slot_reg_of(e, addr)) return NULL;
    const EmHome *h = e->homes + addr->id;
    return h->kind == EM_HOME_FRAME_ADDR && h->offset && !(h->offset & EM_BUFFER) ? h : NULL;
}

static bool external_address(EmFn *e, const IrValue *addr);

static const IrInst *place_constructor(EmFn *e, const IrInst *at, const IrValue *v,
                                       uint32_t offset, uint32_t size, unsigned depth, bool scoped) {
    if (!at || v->def != at || depth > 8 || !aggregate_temp(e, v, 1)) return at;
    EmHome *h = e->homes + v->id;
    if (h->size > size || !h->align || offset % h->align) return at;
    /* Load directly into a payload or field before writing its tag or
     * siblings. No intermediate copy or overlapping source is allowed. */
    if (at->op == IR_LOAD_OP && depth && scoped && (at->at.flags & IR_F_TRIVIAL) &&
        at->operand_count == 1 && external_address(e, at->operands[0])) {
        h->offset = offset;
        return at->prev;
    }
    if (at->op != IR_ENUM_OP && at->op != IR_STRUCT_OP && at->op != IR_TUPLE_OP) return at;
    h->offset = offset;
    const IrInst *prev = at->prev;
    for (uint32_t j = at->operand_count; j && prev; --j) {
        const IrValue *field = at->operands[j - 1];
        if (field->def != prev) continue;
        uint32_t off = 0;
        if (at->op != IR_ENUM_OP &&
            !tl_field_offset(e->cx, v->ty, NULL, j - 1, e->f->generics, &off)) continue;
        if (off >= h->size || off >= offset) continue;
        prev = place_constructor(e, prev, field, offset - off, h->size - off, depth + 1, scoped);
    }
    return prev;
}

/* A scoped local cannot escape as a raw pointer. A store through one
 * of these roots is therefore disjoint even when the copy is wide. */
static bool external_address(EmFn *e, const IrValue *addr) {
    for (unsigned n = 0; n < 8; ++n) {
        const IrInst *d = addr->def;
        if (!d) return addr->block == e->f->blocks.items[0];
        if (d->op == IR_POINTER_TO_ADDRESS_OP) return true;
        if (!d->operand_count || (d->op != IR_INDEX_ADDR_OP &&
            d->op != IR_STRUCT_ELEMENT_ADDR_OP && d->op != IR_TUPLE_ELEMENT_ADDR_OP)) break;
        addr = d->operands[0];
    }
    return false;
}

/* A tag test, projection or store can read a local in place. A fixed
 * deallocation emits nothing. Cross only address arithmetic that can
 * neither change the source nor reuse its slot. */
static bool local_read(EmFn *e, const IrInst *i, const IrValue *v, bool scoped) {
    for (; i; i = i->next) {
        switch (i->op) {
        case IR_BUILTIN_OP: {
            IrBuiltin op = ir_find_builtin(i->at.text);
            if (op != IR_BI_ADD && op != IR_BI_SUB && op != IR_BI_MUL) return false;
            continue;
        }
        case IR_INTEGER_LITERAL_OP: case IR_INDEX_RAW_POINTER_OP:
        case IR_POINTER_TO_ADDRESS_OP: case IR_INDEX_ADDR_OP:
            continue;
        case IR_DEBUG_VALUE_OP: case IR_FIX_LIFETIME_OP:
        case IR_END_BORROW_OP: case IR_END_LIFETIME_OP:
            continue;
        case IR_DEALLOC_STACK_OP:
            if (i->operand_count && aggregate_local(e, i->operands[0])) continue;
            return false;
        case IR_STORE_OP:
            if (i->operand_count != 2 || !(i->at.flags & IR_F_TRIVIAL) ||
                i->operands[0] != v) return false;
            return aggregate_local(e, i->operands[1]) ||
                   (scoped && (external_address(e, i->operands[1]) || i->operands[1]->ty == v->ty));
        case IR_SWITCH_ENUM_OP: case IR_SELECT_ENUM_OP: case IR_UNCHECKED_ENUM_DATA_OP:
        case IR_STRUCT_EXTRACT_OP: case IR_TUPLE_EXTRACT_OP:
        case IR_DESTRUCTURE_STRUCT_OP: case IR_DESTRUCTURE_TUPLE_OP:
            return i->operand_count && i->operands[0] == v;
        default:
            return false;
        }
    }
    return false;
}

static bool scalar_read(EmFn *e, const IrInst *p, const IrValue *v) {
    return p && (p->op == IR_STRUCT_EXTRACT_OP || p->op == IR_TUPLE_EXTRACT_OP) &&
           p->operand_count == 1 && p->operands[0] == v && p->result_count == 1 &&
           p->results[0]->own == IR_NONE && em_reg_of(e, p->results[0]);
}

/* A straight-line edge with no arguments does not touch the frame.
 * Read a wide local in place when all its consumers come before the
 * next slot reuse. A fresh full-width store can reuse the same bytes. */
static bool edge_read(EmFn *e, const IrInst *i, const IrValue *v) {
    if (!v->uses || v->uses > 16) return false;
    while (i && i->op == IR_DEALLOC_STACK_OP && i->operand_count == 1 &&
           aggregate_local(e, i->operands[0])) i = i->next;
    if (!i || i->op != IR_BR_OP || i->operand_count || i->at.succ_count != 1) return false;
    const IrBlock *bb = i->at.succs[0].block;
    if (!bb || !bb->first || bb == i->block || bb == e->f->blocks.items[0] || bb->params.count ||
        bb->preds.count != 1 || bb->preds.items[0] != i->block) return false;
    i = bb->first;
    if (i->op == IR_ALLOC_STACK_OP && i->result_count == 1 && v->uses == 1 &&
        i->next && i->next->op == IR_STORE_OP && i->next->operand_count == 2 &&
        (i->next->at.flags & IR_F_TRIVIAL) && i->next->operands[0] == v &&
        i->next->operands[1] == i->results[0] && i->results[0]->ty == v->ty)
        return aggregate_local(e, i->results[0]) != NULL;
    for (uint32_t k = 0; k < v->uses; ++k) {
        uint32_t off;
        if (!scalar_read(e, i, v) ||
            !tl_field_offset(e->cx, v->ty, i->at.decl, i->at.index, e->f->generics, &off)) return false;
        i = i->next;
    }
    return true;
}

/* A direct callee has no materialized pointer or stack effect. */
static bool unplaced_function(EmFn *e, const IrInst *i) {
    return i && i->op == IR_FUNCTION_REF_OP && i->result_count == 1 &&
           e->homes[i->results[0]->id].kind == EM_HOME_NONE;
}

/* A take leaves the source uninitialized. The next store can read its
 * bytes directly, even across fixed deallocations, provided that there
 * is no intervening allocation or access which could reuse those bytes. */
bool em_readonly_copy(EmFn *e, const Ty *t);
static void place_local_take(EmFn *e, const IrInst *load, const uint32_t *groups) {
    const IrValue *addr = load->operands[0], *v = load->results[0];
    if (!groups || !groups[addr->id] || v->own != IR_OWNED ||
        v->is_addr || addr->ty != v->ty || em_reg_of(e, v) || em_fp_reg_of(e, v)) return;
    const EmHome *h = aggregate_local(e, addr);
    EmHome *d = e->homes + v->id;
    if (!h || !h->size || h->size > 64 || h->size != d->size || h->align < d->align ||
        d->kind != EM_HOME_SLOT || !d->offset || (d->offset & EM_BUFFER)) return;
    const IrInst *p = load->next;
    while (p && (p->op == IR_END_BORROW_OP || p->op == IR_DEBUG_VALUE_OP || unplaced_function(e, p) ||
                 (p->op == IR_DEALLOC_STACK_OP && p->operand_count && aggregate_local(e, p->operands[0]))))
        p = p->next;
    /* An independent release can separate the pop from allocation of a
     * new wrapper. Reuse the bytes only for an exact full-width field. */
    if (p && p->prev && p->prev->op == IR_DEALLOC_STACK_OP && p->prev->operands[0] == addr && v->uses == 1) {
        const IrInst *alloc = p;
        while (alloc && alloc->op == IR_DESTROY_VALUE_OP && alloc->operand_count == 1 &&
               alloc->operands[0]->own == IR_OWNED && e->homes[alloc->operands[0]->id].size == 8 &&
               em_readonly_copy(e, alloc->operands[0]->ty)) alloc = alloc->next;
        if (alloc && alloc->op == IR_ALLOC_STACK_OP && alloc->result_count == 1) {
            const IrValue *dst = alloc->results[0];
            const EmHome *base = aggregate_local(e, dst);
            const IrInst *field = alloc->next;
            if (!base || !groups[dst->id] || base->size != h->size || base->offset != h->offset ||
                !field || field->op != IR_STRUCT_ELEMENT_ADDR_OP || field->operand_count != 1 ||
                field->operands[0] != dst || field->result_count != 1 || field->results[0]->ty != v->ty) return;
            const EmHome *to = e->homes + field->results[0]->id;
            const IrInst *store = field->next;
            if (to->kind == EM_HOME_FRAME_ADDR && to->offset == h->offset && to->size == d->size &&
                store && store->op == IR_STORE_OP && store->operand_count == 2 &&
                (store->at.flags & IR_F_INIT) && !(store->at.flags & IR_F_ASSIGN) &&
                store->operands[0] == v && store->operands[1] == field->results[0] &&
                em_readonly_copy(e, v->ty)) d->offset = h->offset;
            return;
        }
    }
    /* A fresh fixed destination cannot clobber the retired source. */
    if (p && p->op == IR_ALLOC_STACK_OP && p->result_count == 1 && p->next &&
        p->next->op == IR_STORE_OP && p->next->operand_count == 2 && (p->next->at.flags & IR_F_INIT) &&
        p->next->operands[1] == p->results[0] && aggregate_local(e, p->results[0])) p = p->next;
    /* A scalar field read does not mutate or expose the bytes. */
    uint32_t uses = 1;
    while (scalar_read(e, p, v)) {
        ++uses;
        p = p->next;
    }
    if (!p || v->uses != uses || p->op != IR_STORE_OP || p->operand_count != 2 || p->operands[0] != v ||
        !(p->at.flags & (IR_F_INIT | IR_F_ASSIGN))) return;
    const EmHome *dst = aggregate_local(e, p->operands[1]);
    if (!dst) return;
    if (dst->offset == h->offset) {
        if (!(p->at.flags & IR_F_INIT) || (p->at.flags & IR_F_ASSIGN)) return;
    } else if (!groups[p->operands[1]->id]) return;
    const TlInfo *t = tl_info(e->cx, v->ty, e->f->generics);
    if (t && t->is.known && t->fixed && t->takable && !t->is.address_only &&
        !t->addressable && t->size == d->size) d->offset = h->offset;
}

/* A fresh fixed allocation emits no code. A copy immediately initializing
 * it can produce its owned bytes there. Keep the actual copy (including
 * retains) in place and only elide the following bitwise take. */
bool em_readonly_copy(EmFn *e, const Ty *t);
static void place_initial_copy(EmFn *e, const IrInst *store, const uint32_t *groups) {
    const IrValue *v = store->operands[0], *addr = store->operands[1];
    const IrInst *d = v->def;
    if (!d || !groups || v->own != IR_OWNED ||
        v->is_addr || (d->op != IR_LOAD_OP && d->op != IR_COPY_VALUE_OP && d->op != IR_ENUM_OP) ||
        em_reg_of(e, v) || em_fp_reg_of(e, v)) return;
    const EmHome *h = aggregate_local(e, addr);
    EmHome *value = e->homes + v->id;
    if (!h || addr->ty != v->ty || h->size != value->size || !h->size || h->size > 64 ||
        h->align < value->align ||
        value->kind != EM_HOME_SLOT || !value->offset || (value->offset & EM_BUFFER)) return;
    const IrInst *p = store->prev;
    /* Reading trivial fields into registers leaves the copy intact.
     * A dedicated home is available as soon as it is allocated. */
    if (h->size <= 8 && (!groups[addr->id] || v->uses != 1)) return;
    uint32_t uses = 1;
    while (scalar_read(e, p, v)) {
        ++uses;
        p = p->prev;
    }
    if (v->uses != uses || (!groups[addr->id] &&
        (d->op != IR_COPY_VALUE_OP || d->prev != addr->def))) return;
    bool fresh = false;
    while (p && p->op == IR_ALLOC_STACK_OP && p->result_count == 1 && aggregate_local(e, p->results[0])) {
        if (p == addr->def) fresh = true;
        p = p->prev;
    }
    while (unplaced_function(e, p)) p = p->prev;
    if (p != d || (!fresh && d->prev != addr->def)) return;
    const TlInfo *t = tl_info(e->cx, v->ty, e->f->generics);
    if (!t || !t->is.known || !t->fixed || !t->takable || t->is.address_only ||
        t->addressable || t->size != value->size) return;
    value->offset = h->offset;
    /* A single-use parameter can arrive directly in the first local to
     * occupy these bytes. The owning copy still performs its retain. */
    if (d->op != IR_COPY_VALUE_OP || d->operand_count != 1 || d->block != e->f->blocks.items[0] ||
        groups[addr->id] != addr->id + 1 || h->size <= 8 || v->uses != 1) return;
    const IrValue *src = d->operands[0];
    EmHome *arg = e->homes + src->id;
    if (!src->def && src->block == d->block && src->own == IR_GUARANTEED && src->uses == 1 &&
        !src->is_addr && src->ty == v->ty && !em_reg_of(e, src) && !em_fp_reg_of(e, src) &&
        arg->kind == EM_HOME_SLOT && arg->offset && !(arg->offset & EM_BUFFER) &&
        arg->size == h->size && arg->align <= h->align && em_readonly_copy(e, v->ty))
        arg->offset = h->offset;
}

/* The emitter also accepts functions without cached predecessor lists. */
static ViewIndex view_index(EmFn *e) {
    Arena *a = e->cx->scratch;
    ViewUse **all = ONE_NEW_N(a, ViewUse *, e->f->value_count);
    ViewUse **preds = ONE_NEW_N(a, ViewUse *, e->f->block_count);
    for (uint32_t b = 0; b < e->f->blocks.count; ++b) {
        for (const IrInst *i = e->f->blocks.items[b]->first; i; i = i->next) {
            for (uint32_t k = 0; k < i->at.succ_count; ++k) {
                uint32_t dest = i->at.succs[k].block->id;
                ViewUse *u = ONE_NEW(a, ViewUse);
                *u = (ViewUse){i, k, preds[dest]};
                preds[dest] = u;
            }
            for (uint32_t k = 0; k < i->operand_count; ++k) {
                const IrValue *v = i->operands[k];
                if (!v->is_addr && v->def && v->own != IR_OWNED &&
                    !(i->op == IR_STORE_OP && v->def->op == IR_LOAD_OP)) continue;
                ViewUse *u = ONE_NEW(a, ViewUse);
                *u = (ViewUse){i, k, all[v->id]};
                all[v->id] = u;
            }
        }
    }
    return (ViewIndex){all, preds};
}

/* These records copy by retaining their strong fields. Exclude storage
 * requiring a copy witness or a change to the bits of the source. */
static bool plain_record(EmFn *e, const Ty *ty, unsigned depth) {
    const TlInfo *t = tl_info(e->cx, ty, e->f->generics);
    if (!t || !t->is.known || !t->fixed || !t->is.copyable || t->is.address_only ||
        t->raw_layout || t->addressable || !t->takable) return false;
    if (t->is.trivial) return true;
    if (ty_is(ty, TY_REF)) return false;
    if (ty_is(ty, TY_LFUNC))
        return ty->as.lfunc->rep == IR_REP_THICK && t->size == 16;
    if (t->size == 8 && (t->is.single_ref ||
        (ty_is(ty, TY_BUILTIN) && sv_eq_cstr(ty->as.builtin, "BridgeObject")))) return true;
    if (depth == 6 || !(ty_is(ty, TY_TUPLE) ||
                         (ty_is(ty, TY_NOMINAL) && ty_decl(ty)->kind == DCL_STRUCT))) return false;
    const Ty *const *parts;
    uint32_t count;
    if (!tl_parts(e->cx, ty, e->f->generics, &parts, &count) || !count || count > 16) return false;
    for (uint32_t k = 0; k < count; ++k)
        if (!plain_record(e, parts[k], depth + 1)) return false;
    return true;
}

/* A word read through a raw pointer cannot make the address escape if
 * both casts feed just that read and the read stays inside the field. */
static bool record_bits(EmFn *e, ViewUse **uses, const IrInst *i) {
    const IrInst *cast = i->next;
    if (i->result_count != 1 || i->results[0]->uses != 1 ||
        !cast || cast->op != IR_POINTER_TO_ADDRESS_OP || cast->operands[0] != i->results[0] ||
        cast->result_count != 1) return false;
    const ViewUse *u = uses[cast->results[0]->id];
    if (!u || u->next || u->inst->op != IR_LOAD_OP || !(u->inst->at.flags & IR_F_TRIVIAL)) return false;
    const TlInfo *field = tl_info(e->cx, i->operands[0]->ty, e->f->generics);
    const TlInfo *bits = tl_info(e->cx, cast->results[0]->ty, e->f->generics);
    return field && field->is.known && field->fixed && bits && bits->is.known &&
           bits->fixed && bits->size <= field->size;
}

/* Account for the entire modifying access at its start. Nothing can
 * read the source between the yield, the store and the end of access. */
static bool record_modify(EmFn *e, const ViewUse *u) {
    const IrInst *i = u->inst, *store = i->next, *end = store ? store->next : NULL;
    if (!u->operand || u->operand >= ir_own_operands(i) || i->result_count != 2 ||
        i->results[0]->uses != 1 || i->results[1]->uses != 1 ||
        !store || store->op != IR_STORE_OP || store->operands[1] != i->results[0] ||
        !end || end->op != IR_END_APPLY_OP || end->operands[0] != i->results[1]) return false;
    const AbiCall *c = em_call_plan(e, i);
    if (!c || !c->applied || !c->resume || c->is_c || c->is_async || c->may_throw) return false;
    const IrSlotTy *arg = ir_arg_slot(c->applied, u->operand - 1);
    return arg && arg->conv == IR_INDIRECT_INOUT;
}

/* Only the root of a copy may be initialized or destroyed. Its fields
 * are read-only. For the source, writes are checked within the window.
 * Neither address may escape through a projection. */
static bool record_uses(EmFn *e, ViewUse **uses, const IrValue *addr, const IrInst *init, unsigned depth) {
    if (depth == 8 || addr->uses > 64) return false;
    for (const ViewUse *u = uses[addr->id]; u; u = u->next) {
        const IrInst *i = u->inst;
        if (!depth && (i == init || i->op == IR_DEALLOC_STACK_OP || i->op == IR_DESTROY_ADDR_OP)) continue;
        if (!init && ((i->op == IR_STORE_OP && u->operand == 1) || i->op == IR_LOAD_OP)) continue;
        if (!init && i->op == IR_IS_UNIQUE_OP) continue;
        if (!init && i->op == IR_ADDRESS_TO_POINTER_OP && record_bits(e, uses, i)) continue;
        if (!init && i->op == IR_BEGIN_APPLY_OP && record_modify(e, u)) continue;
        if (i->op == IR_LOAD_BORROW_OP ||
            ((i->op == IR_LOAD_OP || i->op == IR_COPY_ADDR_OP) && !u->operand &&
             !(i->at.flags & IR_F_TAKE))) continue;
        if ((i->op != IR_STRUCT_ELEMENT_ADDR_OP && i->op != IR_TUPLE_ELEMENT_ADDR_OP) ||
            i->result_count != 1 || !record_uses(e, uses, i->results[0], init, depth + 1)) return false;
    }
    return true;
}

static const IrValue *record_base(const IrValue *v) {
    while (v->def && (v->def->op == IR_STRUCT_ELEMENT_ADDR_OP || v->def->op == IR_TUPLE_ELEMENT_ADDR_OP))
        v = v->def->operands[0];
    return v;
}

/* The original and the copy retain independent ownership. Share their
 * bytes only while the original local is unchanged on every path. */
static bool record_window(const IrInst *start, const IrValue *src, const IrValue *dst) {
    const IrBlock *work[32] = {start->block};
    uint32_t n = 1, budget = 384;
    bool ended = false;
    for (uint32_t b = 0; b < n; ++b) {
        const IrBlock *bb = work[b];
        const IrInst *i = b ? bb->first : start->next;
        for (; i; i = i->next) {
            if (!budget--) return false;
            if (i->op == (dst->is_addr ? IR_DEALLOC_STACK_OP : IR_DESTROY_VALUE_OP) && i->operands[0] == dst) {
                ended = true;
                break;
            }
            if (i->op == IR_BEGIN_APPLY_OP) {
                for (uint32_t k = 1; k < i->operand_count; ++k)
                    if (i->operands[k]->is_addr && record_base(i->operands[k]) == src) return false;
            }
            if ((i->op == IR_STORE_OP && record_base(i->operands[1]) == src) ||
                (i->op == IR_LOAD_OP && (i->at.flags & IR_F_TAKE) && record_base(i->operands[0]) == src) ||
                ((i->op == IR_DEALLOC_STACK_OP || i->op == IR_DESTROY_ADDR_OP) && i->operands[0] == src))
                return false;
        }
        if (i) continue;
        if (bb->last->op == IR_UNREACHABLE_OP) continue;
        if (!bb->last->at.succ_count) return false;
        for (uint32_t k = 0; k < bb->last->at.succ_count; ++k) {
            const IrBlock *to = bb->last->at.succs[k].block;
            if (to == start->block) return false;
            uint32_t j = 0;
            while (j < n && work[j] != to) ++j;
            if (j < n) continue;
            if (n == 32) return false;
            work[n++] = to;
        }
    }
    return ended;
}

static bool view_arg(EmFn *e, const ViewUse *u, bool address) {
    const IrInst *i = u->inst;
    if (i->op != IR_APPLY_OP || !u->operand || u->operand >= ir_own_operands(i) ||
        em_can_fold_literal_apply(e, i)) return false;
    const AbiCall *c = em_call_plan(e, i);
    if (!c || !c->applied || c->is_c || c->is_async || c->may_throw) return false;
    const IrSlotTy *param = ir_arg_slot(c->applied, u->operand - 1);
    return param && param->conv == (address ? IR_INDIRECT_IN_GUARANTEED : IR_IN_GUARANTEED);
}

static bool record_value(EmFn *e, const ViewUse *u) {
    for (; u; u = u->next) {
        if (u->inst->op != IR_BEGIN_BORROW_OP && u->inst->op != IR_DESTROY_VALUE_OP &&
            !view_arg(e, u, false)) return false;
    }
    return true;
}

/* A result slot first initialized by a take can hold the temporary
 * itself. Follow full-width field initializers backwards through fresh
 * wrappers. The frame walk also checks that the outer slot was already
 * live when each temporary was allocated. */
static uint32_t *record_moves(EmFn *e, const IrInst *store, const uint32_t *groups,
                              const bool *passed, uint32_t *sources) {
    const IrValue *dst = store->operands[1];
    const EmHome *h = aggregate_local(e, dst);
    if (!h || h->size <= 8 || h->size > 64 || !groups[dst->id] || passed[dst->id] ||
        dst->uses != 3 || dst == e->f->self_from) return sources;
    /* All three uses must occur here, in order, with no earlier access
     * or outstanding projection of the uninitialized outer slot. */
    bool taken = false;
    const IrInst *p = store->next;
    unsigned limit = 32;
    for (; p && limit; p = p->next, --limit) {
        if (p->operand_count != 1 || p->operands[0] != dst) continue;
        if (taken && p->op == IR_DEALLOC_STACK_OP) break;
        if (taken || p->op != IR_LOAD_OP || !(p->at.flags & IR_F_TAKE)) return sources;
        taken = true;
    }
    if (!p || !limit) return sources;
    const IrInst *at = store;
    for (unsigned depth = 0; depth < 8; ++depth) {
        const IrValue *v = store->operands[0];
        const IrInst *load = v->def;
        if (!load || load->op != IR_LOAD_OP || !(load->at.flags & IR_F_TAKE) ||
            (load->at.flags & IR_F_COPY) || load->operand_count != 1 || v->uses != 1 ||
            v->own != IR_OWNED || v->is_addr || v == e->f->self_from ||
            em_reg_of(e, v) || em_fp_reg_of(e, v)) break;
        const IrValue *src = load->operands[0];
        const EmHome *a = aggregate_local(e, src), *d = e->homes + v->id;
        if (!a || src == dst || src == e->f->self_from || !groups[src->id] || passed[src->id] ||
            (sources && sources[src->id]) || a->size != h->size || a->align != h->align ||
            d->kind != EM_HOME_SLOT || !d->offset || (d->offset & EM_BUFFER) ||
            d->size != a->size || d->align > a->align || src->ty != v->ty ||
            v->ty != store->operands[1]->ty || !plain_record(e, src->ty, 0)) break;
        p = at->prev;
        while (p && (p->op == IR_END_BORROW_OP || p->op == IR_DEBUG_VALUE_OP ||
                     p->op == IR_DESTROY_VALUE_OP)) p = p->prev;
        if (!p || p->op != IR_DEALLOC_STACK_OP || p->operand_count != 1 ||
            p->operands[0] != src || p->prev != load) break;
        if (!sources) sources = ONE_NEW_N(e->cx->scratch, uint32_t, e->f->value_count);
        sources[src->id] = dst->id + 1;
        sources[v->id] = src->id + 1;

        store = load->prev;
        if (!store || store->op != IR_STORE_OP || store->operand_count != 2 ||
            !(store->at.flags & IR_F_INIT) || (store->at.flags & IR_F_ASSIGN)) break;
        const IrValue *field = store->operands[1];
        const IrInst *project = field->def;
        uint32_t off;
        if (!project || project != store->prev || project->prev != src->def ||
            (project->op != IR_STRUCT_ELEMENT_ADDR_OP && project->op != IR_TUPLE_ELEMENT_ADDR_OP) ||
            project->operand_count != 1 || project->operands[0] != src || field->uses != 1 ||
            !tl_field_offset(e->cx, src->ty, project->at.decl, project->at.index, e->f->generics, &off) ||
            off) break;
        at = src->def;
    }
    return sources;
}

uint32_t *em_record_sources(EmFn *e, const uint32_t *groups, const bool *passed);
uint32_t *em_record_sources(EmFn *e, const uint32_t *groups, const bool *passed) {
    uint32_t *sources = NULL;
    ViewUse **uses = NULL;
    for (uint32_t b = 0; b < e->f->blocks.count; ++b) {
        for (const IrInst *i = e->f->blocks.items[b]->first; i; i = i->next) {
            const IrValue *src, *dst;
            if (i->op == IR_LOAD_OP && (i->at.flags & IR_F_COPY) && !(i->at.flags & IR_F_TAKE) &&
                i->operand_count == 1 && i->result_count == 1) {
                src = i->operands[0];
                dst = i->results[0];
                if (dst->is_addr || dst->own != IR_OWNED || dst->uses < 2 || dst->uses > 8 ||
                    dst == e->f->self_from) continue;
            } else {
                if ((i->op != IR_STORE_OP && i->op != IR_COPY_ADDR_OP) || i->operand_count != 2 ||
                    !(i->at.flags & IR_F_INIT) || (i->at.flags & (IR_F_TAKE | IR_F_ASSIGN))) continue;
                src = i->operands[0];
                dst = i->operands[1];
                if (i->op == IR_STORE_OP && src->def && src->def->op == IR_LOAD_OP &&
                    (src->def->at.flags & IR_F_TAKE)) {
                    sources = record_moves(e, i, groups, passed, sources);
                    continue;
                }
                if (!aggregate_local(e, dst) || !groups[dst->id] || passed[dst->id] ||
                    dst->def != i->prev || dst == e->f->self_from) continue;
            }
            if (i->op == IR_STORE_OP) {
                const IrInst *d = src->def;
                if (src->uses != 1 || !d || d->op != IR_LOAD_OP || !(d->at.flags & IR_F_COPY) ||
                    (d->at.flags & IR_F_TAKE) || d->operand_count != 1 || src == e->f->self_from) continue;
                const IrInst *p = i->prev;
                while (p && p->op == IR_ALLOC_STACK_OP) p = p->prev;
                if (p != d) continue;
                src = d->operands[0];
            }
            const EmHome *h = aggregate_local(e, src);
            if (!h || h->size <= 8 || h->size > 64 || src == dst || src->ty != dst->ty ||
                (dst->is_addr && (!groups[src->id] || passed[src->id])) ||
                src == e->f->self_from || !plain_record(e, src->ty, 0)) continue;
            if (!uses) uses = view_index(e).users;
            if (dst->is_addr ? !record_uses(e, uses, dst, i, 0) : !record_value(e, uses[dst->id])) continue;
            if (!record_uses(e, uses, src, NULL, 0) || !record_window(i, src, dst)) continue;
            if (!sources) sources = ONE_NEW_N(e->cx->scratch, uint32_t, e->f->value_count);
            sources[dst->id] = src->id + 1;
        }
    }
    return sources;
}

static bool view_reader(EmFn *e, const ViewUse *u) {
    const IrInst *i = u->inst;
    if (i->op == IR_DEALLOC_STACK_OP) return true;
    if (i->op == IR_LOAD_OP) return (i->at.flags & IR_F_TRIVIAL) != 0;
    return view_arg(e, u, true);
}

/* A case parameter or a load stored on separate edges may use its
 * source bytes until the local is written or popped. Walk backwards
 * from every reader to the case entry or defining load,
 * including the lifetime of a fresh, read-only local initialized from it.
 * Reject any other way of observing or modifying the source address. */
static void place_case_view(EmFn *e, const IrValue *slot, const IrValue *value,
                            const uint32_t *groups, ViewIndex index) {
    const EmHome *h = e->homes + slot->id;
    ViewUse **uses = index.users;
    const IrValue *copy = NULL;
    const IrBlock *work[64];
    uint32_t n = 0;
    bool stored = value->def != NULL;
    for (const ViewUse *u = uses[slot->id]; u; u = u->next) {
        const IrInst *i = u->inst;
        if (i->op == IR_LOAD_OP && (i->at.flags & IR_F_TRIVIAL)) continue;
        if (i->op == IR_STORE_OP && u->operand == 1 && (i->at.flags & IR_F_TRIVIAL)) continue;
        if (stored && (i->op == IR_SWITCH_ENUM_ADDR_OP ||
            (i->op == IR_ENUM_DATA_ADDR_OP && record_uses(e, uses, i->results[0], i, 1)))) continue;
        if (i->op != IR_DEALLOC_STACK_OP) return;
    }
    for (const ViewUse *u = uses[value->id]; u; u = u->next) {
        const IrInst *i = u->inst;
        if (n == 64) return;
        work[n++] = i->block;
        if (stored) {
            if (i->op != IR_STORE_OP || i->operand_count != 2) return;
            const IrValue *to = i->operands[1];
            if (u->operand || !(i->at.flags & IR_F_TRIVIAL) ||
                (!external_address(e, to) && !(to->def && to->def->op == IR_BEGIN_APPLY_OP))) return;
            continue;
        }
        if (i->op == IR_STRUCT_EXTRACT_OP || i->op == IR_TUPLE_EXTRACT_OP) continue;
        if (copy || i->op != IR_STORE_OP || u->operand || !(i->at.flags & IR_F_TRIVIAL)) return;
        copy = i->operands[1];
        if (!groups[copy->id] || !aggregate_local(e, copy) || i->prev != copy->def ||
            copy->ty != value->ty || copy == slot || copy == e->f->self_from ||
            e->homes[copy->id].align > h->align) return;
        for (const ViewUse *v = uses[copy->id]; v; v = v->next) {
            if (v->inst == i) continue;
            if (!view_reader(e, v) || n == 64) return;
            work[n++] = v->inst->block;
        }
    }
    if (stored && value->uses != n) return;
    for (uint32_t b = 0; b < n; ++b) {
        const IrBlock *bb = work[b];
        for (const ViewUse *u = uses[slot->id]; u; u = u->next)
            if (u->inst->block == bb &&
                (u->inst->op == IR_STORE_OP || u->inst->op == IR_DEALLOC_STACK_OP)) return;
        if (bb == value->block) continue;
        if (!index.preds[bb->id] || bb == e->f->blocks.items[0]) return;
        for (const ViewUse *u = index.preds[bb->id]; u; u = u->next) {
            const IrBlock *pred = u->inst->block;
            uint32_t j = 0;
            while (j < n && work[j] != pred) ++j;
            if (j < n) continue;
            if (n == 64) return;
            work[n++] = pred;
        }
    }
    e->homes[value->id].offset = h->offset;
    if (copy) e->homes[copy->id].offset = h->offset;
}

static void place_case_views(EmFn *e, const uint32_t *groups) {
    if (!groups) return;
    ViewIndex index = {0};
    for (uint32_t b = 0; b < e->f->blocks.count; ++b) {
        for (const IrInst *i = e->f->blocks.items[b]->first; i; i = i->next) {
            if (i->op != IR_LOAD_OP || !(i->at.flags & IR_F_TRIVIAL)) continue;
            const IrValue *v = i->results[0], *slot = i->operands[0];
            const EmHome *h = aggregate_local(e, slot);
            if (!h || !groups[slot->id] || h->size <= 8 || slot == e->f->self_from ||
                slot->uses > 64 || v->uses < 2 || v == e->f->self_from ||
                !aggregate_temp(e, v, v->uses) || v->ty != slot->ty) continue;
            if (!index.users) index = view_index(e);
            place_case_view(e, slot, v, groups, index);
        }
        const IrInst *sw = e->f->blocks.items[b]->last;
        if (sw->op != IR_SWITCH_ENUM_OP || !sw->operand_count || !sw->at.cases ||
            sw->at.case_count != sw->at.succ_count || !aggregate_temp(e, sw->operands[0], 1)) continue;
        const IrInst *load = sw->prev;
        if (!load || load != sw->operands[0]->def || load->op != IR_LOAD_OP ||
            !(load->at.flags & IR_F_TRIVIAL)) continue;
        const IrValue *slot = load->operands[0];
        const EmHome *h = aggregate_local(e, slot);
        if (!h || !groups[slot->id] || h->size <= 8 || slot == e->f->self_from || slot->uses > 64) continue;
        const TlEnum *en = tl_enum(e->cx, slot->ty, e->f->generics);
        if (!en) continue;
        for (uint32_t k = 0; k < sw->at.succ_count; ++k) {
            const IrSucc *edge = &sw->at.succs[k];
            if (edge->count || edge->block->params.count != 1 ||
                edge->block == e->f->blocks.items[0] || sw->at.cases[k].is_default) continue;
            const IrValue *v = edge->block->params.items[0];
            if (!v->uses || v == e->f->self_from || !aggregate_temp(e, v, v->uses) ||
                h->size < e->homes[v->id].size || h->align < e->homes[v->id].align ||
                !enum_plain_payload(e, en, sw->at.cases[k].decl)) continue;
            if (!index.users) index = view_index(e);
            if (!index.preds[edge->block->id]->next) place_case_view(e, slot, v, groups, index);
        }
    }
}

void em_place_aggregates(EmFn *e, const uint32_t *groups);
void em_place_aggregates(EmFn *e, const uint32_t *groups) {
    place_case_views(e, groups);
    for (uint32_t b = 0; b < e->f->blocks.count; ++b) {
        for (const IrInst *i = e->f->blocks.items[b]->first; i; i = i->next) {
            if (i->op == IR_STORE_OP && i->operand_count == 2 && (i->at.flags & IR_F_INIT) &&
                !(i->at.flags & IR_F_ASSIGN)) place_initial_copy(e, i, groups);
            if (i->op == IR_LOAD_OP && i->operand_count == 1 && i->result_count == 1 &&
                (i->at.flags & IR_F_TAKE) && !(i->at.flags & IR_F_COPY)) place_local_take(e, i, groups);
            if (!(i->at.flags & IR_F_TRIVIAL)) continue;
            if (i->op == IR_STORE_OP && i->operand_count == 2) {
                const EmHome *h = aggregate_local(e, i->operands[1]);
                const IrValue *v = i->operands[0];
                if (!h || h->size != e->homes[v->id].size) continue;
                /* A full-width trivial load immediately stored to a scoped
                 * allocation can use its destination as the result buffer.
                 * A valid source cannot partially overlap the entire local.
                 * The immediately following tag test may use the same
                 * bytes since there is no intervening write. */
                bool scoped = groups && groups[i->operands[1]->id];
                const IrInst *next = i->next;
                while (next && (next->op == IR_END_BORROW_OP || next->op == IR_DEBUG_VALUE_OP ||
                                next->op == IR_FIX_LIFETIME_OP || next->op == IR_END_LIFETIME_OP))
                    next = next->next;
                bool tested = next && next->op == IR_SWITCH_ENUM_OP &&
                              next->operand_count == 1 && next->operands[0] == v;
                if (scoped && h->size > 8 &&
                    v->def && v->def == i->prev && v->def->op == IR_LOAD_OP &&
                    v->def->operand_count == 1 && !aggregate_local(e, v->def->operands[0]) &&
                    (v->def->at.flags & IR_F_TRIVIAL) && aggregate_temp(e, v, tested ? 2 : 1))
                    e->homes[v->id].offset = h->offset;
                else {
                    /* A fresh local has no observers before allocation.
                     * Address projections do not end a previous lifetime
                     * or touch the bytes of a reused slot. */
                    const IrInst *p = i->prev;
                    const IrValue *dst = i->operands[1];
                    if (scoped && p == dst->def) {
                        p = p->prev;
                        while (p && (p->op == IR_STRUCT_ELEMENT_ADDR_OP ||
                                     p->op == IR_TUPLE_ELEMENT_ADDR_OP)) p = p->prev;
                    }
                    place_constructor(e, p, v, h->offset, h->size, 0, scoped);
                }
            } else if (i->op == IR_LOAD_OP && i->operand_count == 1 && i->result_count == 1) {
                const EmHome *h = aggregate_local(e, i->operands[0]);
                const IrValue *v = i->results[0];
                bool scoped = groups && groups[i->operands[0]->id];
                if (h && h->size == e->homes[v->id].size && aggregate_temp(e, v, v->uses) &&
                    ((v->uses == 1 && local_read(e, i->next, v, scoped)) ||
                     (scoped && h->size > 8 && edge_read(e, i->next, v))))
                    e->homes[v->id].offset = h->offset;
            }
        }
    }
}

/* ---- What a type is ---- */

const TlInfo *ev_info(EmFn *e, const Ty *t) {
    const TlInfo *info = tl_info(e->cx, t, e->f->generics);
    if (info && info->is.known) return info;
    ev_refuse(e, ONE_WHY_UNKNOWN, ONE_CAP_BASE,
              one_printf(e->cx->scratch, "layout of a type is not known: %s, %s", ty_str(e->cx, t), tl_info_gap(e->cx, t, e->f->generics)));
    return NULL;
}

bool ev_is_native(EmFn *e, const Ty *t) {
    const Ty *wrapped = ty_wrapped(e->cx, t);
    if (wrapped) t = wrapped;
    if (ty_is(t, TY_SELF)) t = t->as.inner;
    if (ty_is(t, TY_EXIST)) t = t->as.exist.superclass;
    else if (t && t->kind != TY_NOMINAL) t = ty_superclass(e->cx, t, e->f->generics);
    if (!t) return false;
    for (; t; t = ty_superclass(e->cx, t, e->f->generics)) {
        const Dcl *d = ty_decl(t);
        if (!d) return false;
        if (d->kind == DCL_ACTOR) return true;
        if (d->kind != DCL_CLASS || dcl_foreign(e->cx, d) || dcl_reach(e->cx, d) == DCL_OBJC) return false;
    }
    return true;
}

bool ev_metadata(EmFn *e, int reg, const Ty *t) {
    const Ty *formal = tl_layout_type(e->cx, t);
    if (!ty_known(formal)) return ev_refuse(e, ONE_WHY_UNKNOWN, ONE_CAP_GENERIC_TYPES, "no metadata for the layout of a type");
    return em_metadata(e, reg, formal);
}

bool ev_part_offset(EmFn *e, const Ty *t, uint32_t index, uint32_t *offset) {
    return tl_field_offset(e->cx, t, NULL, index, e->f->generics, offset) ||
           ev_refuse(e, ONE_WHY_UNKNOWN, ONE_CAP_BASE, "offset of a part of a value is not known");
}

bool ev_is_generic_form(EmFn *e, const Ty *lowered, const Ty *formal) {
    return lowered == formal || lowered == tl_lower(e->cx, formal, tl_opaque());
}

/* ---- References ---- */

typedef struct RefCalls { const char *retain, *release; } RefCalls;
static const RefCalls native_calls = {"swift_retain", "swift_release"};
static const RefCalls any_calls = {"swift_unknownObjectRetain", "swift_unknownObjectRelease"};
static const RefCalls bridge_calls = {"swift_bridgeObjectRetain", "swift_bridgeObjectRelease"};
static const RefCalls error_calls = {"swift_errorRetain", "swift_errorRelease"};
static const RefCalls block_calls = {"_Block_copy", "_Block_release"};
static const RefCalls unowned_calls = {"swift_unownedRetain", "swift_unownedRelease"};

static bool is_error(EmFn *e, const Ty *t) {
    const TlClass k = tl_class(e->cx, t, e->f->generics);
    return k.known && !k.single_ref && !k.address_only && !t->as.exist.any_object && !t->as.exist.superclass;
}

/* How the reference at the start of a value of type `t` is counted. NULL: `t` is not one reference followed by bits. */
static const RefCalls *calls_of(EmFn *e, const Ty *t) {
    switch (t->kind) {
    case TY_BUILTIN:
        if (sv_eq_cstr(t->as.builtin, "NativeObject")) return &native_calls;
        if (sv_eq_cstr(t->as.builtin, "BridgeObject")) return &bridge_calls;
        if (sv_eq_cstr(t->as.builtin, "AnyObject") || sv_eq_cstr(t->as.builtin, "UnknownObject")) return &any_calls;
        return NULL;
    case TY_NOMINAL:
        if (ty_decl(t)->kind != DCL_CLASS && ty_decl(t)->kind != DCL_ACTOR) return NULL;
        return ev_is_native(e, t) ? &native_calls : &any_calls;
    case TY_LFUNC: return t->as.lfunc->rep == IR_REP_BLOCK ? &block_calls : NULL;
    case TY_EXIST:
        if (is_error(e, t)) return &error_calls;
        return ev_is_native(e, t) ? &native_calls : &any_calls;
    case TY_REF: return &unowned_calls;            /* only the native one is a plain word */
    case TY_SELF: case TY_PARAM: case TY_ASSOC: case TY_OPAQUE: case TY_OPENED: case TY_PACK_ELEMENT:
        return ev_is_native(e, t) ? &native_calls : &any_calls;
    default: return NULL;
    }
}

static void count_reference(EmFn *e, int reg, const Ty *t, bool retain) {
    const RefCalls *calls = calls_of(e, t);
    if (!calls) {
        ev_refuse(e, ONE_WHY_UNKNOWN, ONE_CAP_BASE, "no known way to count a reference of this type");
        return;
    }
    ev_move(e, 0, reg);
    em_runtime(e, retain ? calls->retain : calls->release);
}

void em_retain(EmFn *e, int reg, const Ty *type) { count_reference(e, reg, type, true); }
void em_release(EmFn *e, int reg, const Ty *type) { count_reference(e, reg, type, false); }

/* ---- All references in a value that code may hold in registers ---- */

static bool count_all(EmFn *e, bool retain, const Ty *t, EmMem at, const EvClear *clear);

static bool count_parts(EmFn *e, bool retain, const Ty *t, EmMem at, const EvClear *clear) {
    const Ty *const *types;
    uint32_t count;
    if (!tl_parts(e->cx, t, e->f->generics, &types, &count)) {
        return ev_refuse(e, ONE_WHY_UNKNOWN, ONE_CAP_BASE, "parts of a value are not known");
    }
    if (!count) {
        const TlInfo *info = ev_info(e, t);
        return info && ((info->fixed && !info->size) ||
                        ev_refuse(e, ONE_WHY_UNKNOWN, ONE_CAP_BASE, "no known way to copy a value of this type"));
    }
    for (uint32_t i = 0; i < count; i++) {
        uint32_t offset;
        if (tl_class(e->cx, types[i], e->f->generics).trivial) continue;
        if (!ev_part_offset(e, t, i, &offset)) return false;
        if (!count_all(e, retain, types[i], em_at(at, offset), clear)) return false;
    }
    return true;
}

static bool counts(EmFn *e, const TlCase *c) {
    return c->payload && !tl_class(e->cx, c->payload, e->f->generics).trivial;
}

static bool case_single_ref(EmFn *e, const TlCase *c, EmMem at, const EvClear *clear,
                            const RefCalls **calls_out, uint64_t *mask_out) {
    if (!c->payload) return false;
    if (ty_is(c->payload, TY_LFUNC)) return false;
    const RefCalls *calls = calls_of(e, c->payload);
    if (!calls) return false;
    EvClear inside = {clear, c, at.offset};
    *calls_out = calls;
    *mask_out = ev_clear_mask(at, 8, &inside);
    return true;
}

static bool enum_uniform_single_ref(EmFn *e, const TlEnum *en, EmMem at, const EvClear *clear,
                                    const RefCalls **calls_out, uint64_t *mask_out,
                                    const Ty **payload_out) {
    if (!en || !en->case_count) return false;
    const RefCalls *first_calls = NULL;
    uint64_t first_mask = 0;
    const Ty *first_payload = NULL;
    for (uint32_t i = 0; i < en->case_count; i++) {
        const RefCalls *c_calls = NULL;
        uint64_t c_mask = 0;
        if (!case_single_ref(e, &en->cases[i], at, clear, &c_calls, &c_mask)) return false;
        if (!first_calls) {
            first_calls = c_calls;
            first_mask = c_mask;
            first_payload = en->cases[i].payload;
        } else if (c_calls != first_calls || c_mask != first_mask) {
            return false;
        }
    }
    if (calls_out) *calls_out = first_calls;
    if (mask_out) *mask_out = first_mask;
    if (payload_out) *payload_out = first_payload;
    return first_calls != NULL;
}

static bool ev_has_deinit_quiet(OneCx *cx, const Ty *t);

/* True if `t` is a fixed-size 8-byte copyable single-payload enum (such as
 * Optional<Class>) whose only payload case holds a single reference with no
 * tag bits and whose sole empty case is represented by all-zero bits. */
static bool enum_optional_single_ref(EmFn *e, const Ty *t, EmMem at, const EvClear *clear,
                                     const Ty **payload_out) {
    if (!ty_is(t, TY_NOMINAL) || ty_decl(t)->kind != DCL_ENUM) return false;
    const TlInfo *info = tl_info(e->cx, t, e->f->generics);
    if (!info || !info->is.known || !info->fixed || info->size != 8 ||
        info->is.address_only || info->is.trivial || !info->is.copyable)
        return false;
    if (ev_has_deinit_quiet(e->cx, t)) return false;
    const TlEnum *en = tl_enum(e->cx, t, e->f->generics);
    if (!en || en->open || en->case_count != 2) return false;
    const TlCase *pcase = NULL, *ecase = NULL;
    for (uint32_t i = 0; i < 2; i++) {
        if (en->cases[i].payload) pcase = &en->cases[i];
        else ecase = &en->cases[i];
    }
    if (!pcase || !ecase || pcase->tag != 0 || pcase->bit_count != 0) return false;
    if (ecase->bit_count != 1) return false;
    const TlBits *b = &ecase->bits[0];
    if (b->offset != 0 || b->size != 8 || b->mask != UINT64_MAX || b->value != 0) return false;
    if (ty_is(pcase->payload, TY_LFUNC) || !calls_of(e, pcase->payload)) return false;
    if (clear && ev_clear_mask(at, 8, clear) != 0) return false;
    if (payload_out) *payload_out = pcase->payload;
    return true;
}

static bool count_enum(EmFn *e, bool retain, const Ty *t, EmMem at, const EvClear *clear) {
    const Ty *opt_payload = NULL;
    if (enum_optional_single_ref(e, t, at, clear, &opt_payload)) {
        em_load(e, 0, at, 8);
        int done = em_label(e);
        em_jump_zero(e, 0, true, true, done);
        count_reference(e, 0, opt_payload, retain);
        em_place(e, done);
        return true;
    }
    const TlEnum *en = tl_enum(e->cx, t, e->f->generics);
    if (!en) return ev_refuse(e, ONE_WHY_UNKNOWN, ONE_CAP_ENUMS, "layout of an enum is not known");
    const Ty *uniform_payload = NULL;
    if (enum_uniform_single_ref(e, en, at, clear, NULL, NULL, &uniform_payload)) {
        EvClear inside = {clear, &en->cases[0], at.offset};
        ev_load_clean(e, 0, at, 8, &inside);
        count_reference(e, 0, uniform_payload, retain);
        return true;
    }
    int *labels = ONE_NEW_N(e->cx->scratch, int, en->case_count);
    const RefCalls **case_calls = ONE_NEW_N(e->cx->scratch, const RefCalls *, en->case_count);
    uint64_t *case_masks = ONE_NEW_N(e->cx->scratch, uint64_t, en->case_count);
    bool *is_shared = ONE_NEW_N(e->cx->scratch, bool, en->case_count);
    int done = em_label(e);
    uint32_t nt_cases = 0, nt_idx = 0;
    for (uint32_t i = 0; i < en->case_count; i++) {
        if (!counts(e, &en->cases[i])) {
            labels[i] = done;
            continue;
        }
        labels[i] = -1;
        nt_cases++;
        nt_idx = i;
        case_single_ref(e, &en->cases[i], at, clear, &case_calls[i], &case_masks[i]);
    }
    if (nt_cases == 0) {
        em_place(e, done);
        return true;
    }
    if (nt_cases == 1 && en->cases[nt_idx].bit_count == 1) {
        const TlCase *c = &en->cases[nt_idx];
        const TlBits *b = &c->bits[0];
        uint64_t all = b->size == 8 ? UINT64_MAX : (UINT64_C(1) << (b->size * 8u)) - 1u;
        uint64_t keep = b->mask & ~ev_clear_mask(em_at(at, b->offset), b->size, clear);
        if ((b->value & ~keep) == 0) {
            em_load(e, 10, em_at(at, b->offset), b->size);
            if ((keep & all) != all) {
                em_const(e, 11, keep);
                em_word(e, 0x8A000000u | 11u << 16 | 10u << 5 | 10u);
            }
            if (b->value == 0) {
                em_jump_zero(e, 10, true, false, done);
            } else {
                if (b->value < 4096) {
                    em_word(e, 0xF100001Fu | (uint32_t)b->value << 10 | 10u << 5);
                } else {
                    em_const(e, 11, b->value);
                    em_word(e, 0xEB00001Fu | 11u << 16 | 10u << 5);
                }
                em_jump_cond(e, EV_NE, done);
            }
            EvClear inside = {clear, c, at.offset};
            bool ok = count_all(e, retain, c->payload, at, &inside);
            em_place(e, done);
            return ok;
        }
    }
    for (uint32_t i = 0; i < en->case_count; i++) {
        if (labels[i] == done) continue;
        if (case_calls[i]) {
            int reused = -1;
            for (uint32_t j = 0; j < i; j++) {
                if (case_calls[j] == case_calls[i] && case_masks[j] == case_masks[i]) {
                    reused = labels[j];
                    break;
                }
            }
            if (reused >= 0) {
                labels[i] = reused;
                is_shared[i] = true;
                continue;
            }
        }
        labels[i] = em_label(e);
    }
    ev_enum_jump(e, en, at, clear, labels);
    bool ok = true;
    for (uint32_t i = 0; i < en->case_count; i++) {
        if (labels[i] == done || is_shared[i]) continue;
        EvClear inside = {clear, &en->cases[i], at.offset};
        em_place(e, labels[i]);
        ok &= count_all(e, retain, en->cases[i].payload, at, &inside);
        em_jump(e, done);
    }
    em_place(e, done);
    return ok;
}

/* A block that is still on the stack moves to the heap when it is copied, so the new address counts. */
static bool count_block(EmFn *e, bool retain, const Ty *t, EmMem at, const EvClear *clear) {
    if (retain && ev_clear_mask(at, 8, clear)) return ev_refuse(e, ONE_WHY_UNSUPPORTED, ONE_CAP_OBJC_CALLS, "block in the payload of an enum");
    em_load(e, 0, at, 8);
    count_reference(e, 0, t, retain);
    if (retain) em_store(e, 0, at, 8);
    return em_ok(e);
}

/* A struct or enum that cannot be copied may have a deinit. */
static bool find_deinit(EmFn *e, const Ty *t, bool *yes) {
    const Dcl *d = ty_is(t, TY_NOMINAL) ? ty_decl(t) : NULL;
    DclList members;
    *yes = false;
    if (!d || !(d->flags & DCL_F_NONCOPYABLE)) return true;
    if (!dcl_members(e->cx, d, &members)) {
        return ev_refuse(e, ONE_WHY_UNKNOWN, ONE_CAP_OWNERSHIP, "whether a type has a deinit is not known");
    }
    for (uint32_t i = 0; i < members.count; i++) *yes |= members.items[i]->kind == DCL_DEINIT;
    return true;
}

static bool runtime_op(EmFn *e, EmValueOp op, const Ty *t, EmMem to, EmMem from);

/* The value witness calls the deinit. It gets the value as it is, so bits of an enum around it must not be there. */
static bool run_deinit(EmFn *e, const Ty *t, EmMem at, const EvClear *clear) {
    const TlInfo *info = ev_info(e, t);
    if (!info) return false;
    for (uint32_t done = 0; done < info->size; done += 8) {
        uint32_t size = info->size - done < 8 ? info->size - done : 8;
        if (!ev_clear_mask(em_at(at, done), size, clear)) continue;
        return ev_refuse(e, ONE_WHY_UNSUPPORTED, ONE_CAP_OWNERSHIP, "a value with a deinit that shares bits with an enum around it");
    }
    return runtime_op(e, EM_DESTROY, t, at, at);
}

/* All that is in the value, without a deinit of its own. */
static bool count_inside(EmFn *e, bool retain, const Ty *t, EmMem at, const EvClear *clear) {
    if (ty_is(t, TY_NOMINAL) && ty_decl(t)->kind == DCL_ENUM) return count_enum(e, retain, t, at, clear);
    return count_parts(e, retain, t, at, clear);
}

/* lw_open_destroys has made calls of all deinits. One that is still here would never run. */
static bool has_deinit(EmFn *e, const Ty *t) {
    DclList members;
    if (!ty_is(t, TY_NOMINAL)) return false;
    if (!dcl_members(e->cx, ty_decl(t), &members)) return true;
    for (uint32_t i = 0; i < members.count; i++) if (members.items[i]->kind == DCL_DEINIT) return true;
    return false;
}

static bool count_all_raw(EmFn *e, bool retain, const Ty *t, EmMem at, const EvClear *clear);
static bool is_storage_in_memory(const Ty *t, TlClass k) { return ty_is(t, TY_REF) && k.address_only; }

/* ---- Outlined weak-hidden concrete value-op helpers ---- */

typedef enum EvOutlineOp {
    EV_OUT_RETAIN = 0,
    EV_OUT_DESTROY = 1,
    EV_OUT_COPY = 2,
} EvOutlineOp;

typedef struct EvOutlineStats {
    uint32_t nt_leaves;
    uint32_t nt_cases;
    uint32_t retain_calls;
    uint32_t release_calls;
    bool has_enum;
} EvOutlineStats;

typedef struct EvOutlineItem {
    EvOutlineOp op;
    const Ty *ty;
    uint32_t size;
    bool needs_x19;
    const char *symbol;        /* without leading underscore */
    uint32_t hash;
    struct EvOutlineItem *next;
} EvOutlineItem;

typedef struct EvOutlinePool {
    EmModule *em;
    EvOutlineItem *head, *tail;
    EvOutlineItem **slots;
    uint32_t slot_count, count;
} EvOutlinePool;

static _Thread_local struct {
    EmModule *em;
    EvOutlinePool *pool;
} ev_out_tls[8];

static EvOutlinePool *ev_pool_find(EmModule *em, bool create) {
    int empty = -1;
    for (int i = 0; i < 8; i++) {
        if (ev_out_tls[i].em == em) return ev_out_tls[i].pool;
        if (empty < 0 && !ev_out_tls[i].em) empty = i;
    }
    if (!create || empty < 0) return NULL;
    EvOutlinePool *p = ONE_NEW(em->cx->arena, EvOutlinePool);
    p->em = em;
    ev_out_tls[empty].em = em;
    ev_out_tls[empty].pool = p;
    return p;
}

void ev_reset_outlined(EmModule *em) {
    if (!em) return;
    for (int i = 0; i < 8; i++) {
        if (ev_out_tls[i].em == em) {
            ev_out_tls[i].em = NULL;
            ev_out_tls[i].pool = NULL;
        }
    }
}

static bool ev_has_forbidden_flags(const Ty *t) {
    enum { BAD = TY_HAS_OPAQUE | TY_HAS_OPENED | TY_HAS_PACK_ELEMENT | TY_HAS_PARAM | TY_HAS_ASSOC | TY_HAS_SELF };
    return !t || (t->flags & BAD) != 0 || ty_is_dependent(t);
}

static bool ev_has_deinit_quiet(OneCx *cx, const Ty *t) {
    if (!ty_is(t, TY_NOMINAL) || !(ty_decl(t)->flags & DCL_F_NONCOPYABLE)) return false;
    DclList members;
    if (!dcl_members(cx, ty_decl(t), &members)) return true;
    for (uint32_t i = 0; i < members.count; i++)
        if (members.items[i]->kind == DCL_DEINIT) return true;
    return false;
}

static bool ev_outline_analyze(EmFn *e, const Ty *t, bool in_enum, uint32_t depth, EvOutlineStats *out) {
    if (depth > 16 || ev_has_forbidden_flags(t)) return false;
    const TlClass k = tl_class(e->cx, t, NULL);
    if (!k.known || k.address_only || !k.copyable) return false;
    if (k.trivial) return true;
    if (ty_is(t, TY_LFUNC)) {
        const IrSig *sig = t->as.lfunc;
        if (sig->rep == IR_REP_BLOCK) {
            if (in_enum) return false;
            out->nt_leaves++;
            out->retain_calls += 2;  /* _Block_copy writes back, needs saved base */
            out->release_calls += 1;
            return true;
        }
        if (sig->noescape) return true;
        out->nt_leaves++;
        out->retain_calls += 1;
        out->release_calls += 1;
        return true;
    }
    if (calls_of(e, t)) {
        out->nt_leaves++;
        out->retain_calls += 1;
        out->release_calls += 1;
        return true;
    }
    if (ty_is(t, TY_NOMINAL) && ty_decl(t)->kind == DCL_ENUM) {
        if (ev_has_deinit_quiet(e->cx, t)) return false;
        if (enum_optional_single_ref(e, t, (EmMem){0, 0}, NULL, NULL)) {
            out->nt_leaves++;
            out->retain_calls += 1;
            out->release_calls += 1;
            return true;
        }
        const TlEnum *en = tl_enum(e->cx, t, NULL);
        if (!en || !en->case_count) return false;
        bool uniform = enum_uniform_single_ref(e, en, (EmMem){0, 0}, NULL, NULL, NULL, NULL);
        if (!uniform) out->has_enum = true;
        uint32_t max_r = 0, max_d = 0;
        for (uint32_t i = 0; i < en->case_count; i++) {
            const TlCase *c = &en->cases[i];
            if (!c->payload || tl_class(e->cx, c->payload, NULL).trivial) continue;
            if (!uniform) out->nt_cases++;
            EvOutlineStats sub = {0};
            if (!ev_outline_analyze(e, c->payload, true, depth + 1, &sub)) return false;
            out->nt_leaves += uniform ? (i == 0 ? sub.nt_leaves : 0) : sub.nt_leaves;
            out->nt_cases += sub.nt_cases;
            if (sub.retain_calls > max_r) max_r = sub.retain_calls;
            if (sub.release_calls > max_d) max_d = sub.release_calls;
        }
        out->retain_calls += max_r;
        out->release_calls += max_d;
        return true;
    }
    if (ev_has_deinit_quiet(e->cx, t)) return false;
    const Ty *const *types;
    uint32_t count;
    if (!tl_parts(e->cx, t, NULL, &types, &count) || !count) return false;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t offset;
        if (tl_class(e->cx, types[i], NULL).trivial) continue;
        if (!tl_field_offset(e->cx, t, NULL, i, NULL, &offset)) return false;
        if (!ev_outline_analyze(e, types[i], in_enum, depth + 1, out)) return false;
    }
    return true;
}

/* Reuse the same recursive checks as outlining. Forbid any component
 * needing a writeback, even if it occurs outside an enum payload. */
bool em_readonly_copy(EmFn *e, const Ty *t);
bool em_readonly_copy(EmFn *e, const Ty *t) {
    const TlInfo *info = tl_info(e->cx, t, e->f->generics);
    if (!info || !info->is.known || !info->fixed || !info->takable ||
        info->is.address_only || info->addressable) return false;
    EvOutlineStats stats = {0};
    return ev_outline_analyze(e, t, true, 0, &stats);
}

typedef struct EvBuf {
    char data[1024];
    uint32_t len;
    bool ok;
} EvBuf;

static void ev_buf_put(EvBuf *b, const char *s, uint32_t n) {
    if (!b->ok || n > sizeof(b->data) - 1 - b->len) {
        b->ok = false;
        return;
    }
    memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = '\0';
}

static void ev_buf_cstr(EvBuf *b, const char *s) { ev_buf_put(b, s, (uint32_t)strlen(s)); }

static void ev_buf_u32(EvBuf *b, uint32_t v) {
    char tmp[16];
    int n = snprintf(tmp, sizeof(tmp), "%u", v);
    if (n > 0) ev_buf_put(b, tmp, (uint32_t)n);
}

static bool ev_buf_sym_type(OneCx *cx, const Ty *t, bool wrap_len, EvBuf *b) {
    const char *ma = sym_metadata_access(cx, t);
    if (!ma) return false;
    size_t len = strlen(ma);
    const char *body = ma;
    if (len > 4 && ma[0] == '$' && ma[1] == 's' && ma[len - 2] == 'M' && ma[len - 1] == 'a') {
        body = ma + 2;
        len -= 4;
    } else if (len > 2 && ma[len - 2] == 'M' && ma[len - 1] == 'a') {
        len -= 2;
    } else {
        return false;
    }
    if (wrap_len) {
        ev_buf_cstr(b, "S");
        ev_buf_u32(b, (uint32_t)len);
        ev_buf_cstr(b, "_");
    }
    ev_buf_put(b, body, (uint32_t)len);
    return b->ok;
}

static bool ev_encode_lowered(OneCx *cx, const Ty *t, uint32_t depth, EvBuf *b) {
    if (!b->ok || depth > 16 || ev_has_forbidden_flags(t)) return false;
    if (!(t->flags & TY_HAS_LOWERED)) return ev_buf_sym_type(cx, t, true, b);
    const Ty *wrapped = ty_wrapped(cx, t);
    if (wrapped) {
        ev_buf_cstr(b, "O");
        return ev_encode_lowered(cx, wrapped, depth + 1, b);
    }
    if (ty_is(t, TY_TUPLE)) {
        ev_buf_cstr(b, "T");
        ev_buf_u32(b, t->as.tuple.count);
        ev_buf_cstr(b, "_");
        for (uint32_t i = 0; i < t->as.tuple.count; i++) {
            if (!ev_encode_lowered(cx, t->as.tuple.elems[i].type, depth + 1, b)) return false;
        }
        return b->ok;
    }
    if (ty_is(t, TY_LFUNC)) {
        const IrSig *sig = t->as.lfunc;
        char tag[3] = {'F', (char)('0' + (int)sig->rep), sig->noescape ? 'n' : 'e'};
        ev_buf_put(b, tag, 3);
        return b->ok;
    }
    if (ty_is(t, TY_BUILTIN)) {
        ev_buf_cstr(b, "B");
        ev_buf_u32(b, t->as.builtin.len);
        ev_buf_cstr(b, "_");
        ev_buf_put(b, t->as.builtin.ptr, t->as.builtin.len);
        return b->ok;
    }
    if (ty_is(t, TY_REF)) {
        char tag[2] = {'R', (char)('0' + (int)t->as.ref.kind)};
        ev_buf_put(b, tag, 2);
        return ev_encode_lowered(cx, t->as.ref.type, depth + 1, b);
    }
    if (ty_is(t, TY_METATYPE) || ty_is(t, TY_EXIST_META)) {
        char tag[2] = {'M', (char)('0' + (int)t->meta)};
        ev_buf_put(b, tag, 2);
        return b->ok;
    }
    return false;
}

static bool ev_build_symbol(OneCx *cx, EvOutlineOp op, const Ty *t, EvBuf *b) {
    static const char *const kPrefix[3] = {"one_vo_r", "one_vo_d", "one_vo_c"};
    b->len = 0;
    b->ok = true;
    b->data[0] = '\0';
    ev_buf_cstr(b, kPrefix[op]);
    if (t->flags & TY_HAS_LOWERED) {
        ev_buf_cstr(b, "L_");
        if (!ev_encode_lowered(cx, t, 0, b)) return false;
    } else {
        ev_buf_cstr(b, "_");
        if (!ev_buf_sym_type(cx, t, false, b)) return false;
    }
    ev_buf_cstr(b, "H"); /* never ends in "Tu" (gate.c async check) */
    return b->ok;
}

static uint32_t ev_sym_hash(const char *s, uint32_t len) {
    uint32_t h = 2166136261u;
    for (uint32_t i = 0; i < len; i++) h = (h ^ (uint8_t)s[i]) * 16777619u;
    return h;
}

static const char *ev_pool_get(EmModule *em, EvOutlineOp op, const Ty *t, uint32_t size, bool needs_x19) {
    EvBuf b;
    if (!ev_build_symbol(em->cx, op, t, &b)) return NULL;
    EvOutlinePool *p = ev_pool_find(em, true);
    if (!p) return NULL;
    uint32_t hash = ev_sym_hash(b.data, b.len);
    if (!p->slots || p->count * 2u >= p->slot_count) {
        uint32_t ncap = p->slot_count ? p->slot_count * 2u : 64u;
        EvOutlineItem **nslots = ONE_NEW_N(em->cx->arena, EvOutlineItem *, ncap);
        uint32_t mask = ncap - 1u;
        for (EvOutlineItem *it = p->head; it; it = it->next) {
            uint32_t idx = it->hash & mask;
            while (nslots[idx]) idx = (idx + 1u) & mask;
            nslots[idx] = it;
        }
        p->slots = nslots;
        p->slot_count = ncap;
    }
    uint32_t mask = p->slot_count - 1u;
    uint32_t idx = hash & mask;
    while (p->slots[idx]) {
        EvOutlineItem *it = p->slots[idx];
        if (it->hash == hash && strcmp(it->symbol, b.data) == 0) return it->symbol;
        idx = (idx + 1u) & mask;
    }
    EvOutlineItem *it = ONE_NEW(em->cx->arena, EvOutlineItem);
    char *sym = one_alloc(em->cx->arena, b.len + 1u);
    memcpy(sym, b.data, b.len + 1u);
    *it = (EvOutlineItem){.op = op, .ty = t, .size = size, .needs_x19 = needs_x19, .symbol = sym, .hash = hash};
    if (p->tail) p->tail->next = it;
    else p->head = it;
    p->tail = it;
    p->slots[idx] = it;
    p->count++;
    return sym;
}

static _Thread_local bool ev_in_outline_emit = false;

static const char *ev_outline_symbol(EmFn *e, EvOutlineOp op, const Ty *t) {
    if (!e->em || !e->em->rt || !e->em->ir || ev_has_forbidden_flags(t)) return NULL;
    if (e->f && e->f->is_thunk && !e->f->symbol) return NULL;
    if (ev_in_outline_emit) return NULL;
    const TlInfo *info = tl_info(e->cx, t, NULL);
    if (!info || !info->is.known || !info->fixed || info->is.trivial || info->is.address_only || !info->size) return NULL;
    if (is_storage_in_memory(t, info->is) || ev_is_opaque_exist(e, t)) return NULL;
    EvOutlineStats stats = {0};
    if (!ev_outline_analyze(e, t, false, 0, &stats)) return NULL;
    uint32_t calls = op == EV_OUT_DESTROY ? stats.release_calls : stats.retain_calls;
    if (!calls || (!stats.has_enum && stats.nt_leaves < 2)) return NULL;
    /* Under -O, inline concrete fixed-layout enums with 1-2 small non-trivial
     * payload cases instead of calling out-of-line value-op helpers. */
    if (stats.has_enum && e->cx->options && e->cx->options->optimize == ONE_LEVEL_SPEED &&
        stats.nt_cases <= 2u && stats.nt_leaves <= 2u && calls <= 2u && info->size <= 32u) {
        return NULL;
    }
    return ev_pool_get(e->em, op, t, info->size, calls >= 2);
}

static bool ev_call_outlined_unary(EmFn *e, EvOutlineOp op, const Ty *t, EmMem at) {
    const char *sym = ev_outline_symbol(e, op, t);
    if (!sym) return false;
    em_lea(e, 0, at);
    em_runtime(e, sym);
    return true;
}

static bool ev_call_outlined_copy(EmFn *e, const Ty *t, EmMem to, EmMem from) {
    const char *sym = ev_outline_symbol(e, EV_OUT_COPY, t);
    if (!sym) return false;
    if (from.base == 0) {
        if (to.base == 1) {
            em_lea(e, 9, to);
            em_lea(e, 1, from);
            ev_move(e, 0, 9);
        } else {
            em_lea(e, 1, from);
            em_lea(e, 0, to);
        }
    } else {
        em_lea(e, 0, to);
        em_lea(e, 1, from);
    }
    em_runtime(e, sym);
    return true;
}

static bool ev_emit_one_outlined(EmModule *em, const EvOutlineItem *it) {
    OneCx *cx = em->cx;
    const char *outer = cx->symbol;
    const char *name = one_printf(cx->arena, "_%s", it->symbol);
    cx->symbol = it->symbol;
    IrFunc fake_f = {.symbol = it->symbol, .loc = one_no_loc(), .end = one_no_loc()};
    EmFnState state = {.mark = one_mark(cx)};
    EmPlan plan = {0};
    EmFn e = {.em = em, .cx = cx, .f = &fake_f, .frame = EM_SYNC, .state = &state, .plan = &plan};
    uint32_t start = 0;
    bool ok = em_define_symbol(em, one_no_loc(), name, IR_SHARED, em->cg->secs.text, 2, &start);
    if (ok) {
        em->body_open = true;
        em_word(&e, 0xA9BF7BFDu);                                    /* stp x29, x30, [sp, #-16]! */
        em_word(&e, 0x910003FDu);                                    /* mov x29, sp */
        if (it->needs_x19) {
            em_word(&e, 0xD10043FFu);                                /* sub sp, sp, #16 */
            em_word(&e, 0xA93F4FB4u);                                /* stp x20, x19, [x29, #-16] */
        }
        if (it->op == EV_OUT_COPY) {
            em_copy_bytes(&e, (EmMem){0, 0}, (EmMem){1, 0}, it->size);
        }
        int base = 0;
        if (it->needs_x19) {
            ev_move(&e, 19, 0);
            base = 19;
        }
        ok = count_all_raw(&e, it->op != EV_OUT_DESTROY, it->ty, (EmMem){(uint8_t)base, 0}, NULL);
        if (it->needs_x19) {
            em_word(&e, 0xA97F4FB4u);                                /* ldp x20, x19, [x29, #-16] */
            em_word(&e, 0x910003BFu);                                /* mov sp, x29 */
        }
        em_word(&e, 0xA8C17BFDu);                                    /* ldp x29, x30, [sp], #16 */
        em_word(&e, 0xD65F03C0u);                                    /* ret */
        ok = ok && em_patch_branches(&e) && em_ok(&e);
        em->body_open = false;
    }
    if (ok) {
        uint32_t saves = it->needs_x19 ? ((1u << 19) | (1u << 20)) : 0u;
        ok = em_range(em, (EmRange){.kind = EM_RANGE_CODE, .section = em->cg->secs.text,
                                    .start = start, .end = em_pc(&e), .symbol = name,
                                    .says_saves = true, .saves = saves});
    }
    cx->symbol = outer;
    return ok;
}

bool ev_emit_outlined(EmModule *em) {
    if (!em) return false;
    EvOutlinePool *p = ev_pool_find(em, false);
    if (!p) return true;
    bool ok = true;
    ev_in_outline_emit = true;
    for (EvOutlineItem *it = p->head; it && ok; it = it->next) {
        ok = ev_emit_one_outlined(em, it);
    }
    ev_in_outline_emit = false;
    ev_reset_outlined(em);
    return ok;
}

static bool count_all_raw(EmFn *e, bool retain, const Ty *t, EmMem at, const EvClear *clear) {
    const TlClass k = tl_class(e->cx, t, e->f->generics);
    if (!k.known) return ev_refuse(e, ONE_WHY_UNKNOWN, ONE_CAP_BASE, "kind of a type is not known");
    if (!k.copyable && has_deinit(e, t)) return ev_refuse(e, ONE_WHY_BUG, ONE_CAP_OWNERSHIP, "a value with a deinit goes away without it");
    if (k.trivial) return true;
    if (k.address_only) return ev_refuse(e, ONE_WHY_BUG, ONE_CAP_BASE, "a value that lives in memory was taken apart");
    if (ty_is(t, TY_LFUNC)) {
        const IrSig *sig = t->as.lfunc;
        if (sig->rep == IR_REP_BLOCK) return count_block(e, retain, t, at, clear);
        if (sig->noescape) return true;            /* its context belongs to somebody else */
        ev_load_clean(e, 0, em_at(at, 8), 8, clear);
        em_runtime(e, retain ? native_calls.retain : native_calls.release);
        return true;
    }
    if (calls_of(e, t)) {
        ev_load_clean(e, 0, at, 8, clear);
        count_reference(e, 0, t, retain);
        return true;
    }
    bool deinit;
    if (!find_deinit(e, t, &deinit)) return false;
    return deinit && !retain ? run_deinit(e, t, at, clear) : count_inside(e, retain, t, at, clear);
}

static bool count_all(EmFn *e, bool retain, const Ty *t, EmMem at, const EvClear *clear) {
    if (!clear && ev_call_outlined_unary(e, retain ? EV_OUT_RETAIN : EV_OUT_DESTROY, t, at)) return true;
    return count_all_raw(e, retain, t, at, clear);
}

/* ---- One operation on one value of any type ---- */

/* Through the value witnesses in the metadata of the type. */
static bool runtime_op(EmFn *e, EmValueOp op, const Ty *t, EmMem to, EmMem from) {
    static const int witness[] = {
        [EM_COPY] = EV_VW_COPY, [EM_COPY_ASSIGN] = EV_VW_COPY_ASSIGN, [EM_TAKE] = EV_VW_TAKE,
        [EM_TAKE_ASSIGN] = EV_VW_TAKE_ASSIGN, [EM_DESTROY] = EV_VW_DESTROY,
    };
    if (!ev_pin(e, &to) || (op != EM_DESTROY && !ev_pin(e, &from))) return false;
    int meta = op == EM_DESTROY ? 1 : 2;
    if (!ev_metadata(e, meta, t)) return false;
    em_lea(e, 0, to);
    if (op != EM_DESTROY) em_lea(e, 1, from);
    ev_call_witness(e, meta, witness[op]);
    return true;
}

/* The new value is in place before the old one goes: its deinit may look at the variable. */
static bool assign_op(EmFn *e, EmValueOp op, const Ty *t, uint32_t size, uint32_t align, EmMem to, EmMem from) {
    if (!ev_pin(e, &to)) return false;
    EmMem old = em_scratch(e, size, align);
    em_copy_bytes(e, old, to, size);
    em_copy_bytes(e, to, from, size);
    if (op == EM_COPY_ASSIGN && !count_all(e, true, t, to, NULL)) return false;
    return count_all(e, false, t, old, NULL);
}

bool em_value_op(EmFn *e, EmValueOp op, const Ty *t, EmMem to, EmMem from) {
    const TlInfo *info = ev_info(e, t);
    if (!info) return false;
    if (info->is.trivial && info->fixed) {
        if (op != EM_DESTROY) em_copy_bytes(e, to, from, info->size);
        return true;
    }
    if (is_storage_in_memory(t, info->is)) return ev_ref_op(e, op, t, to, from);
    if (ev_is_opaque_exist(e, t)) return ev_exist_op(e, op, t, to, from);
    if (info->is.address_only) return runtime_op(e, op, t, to, from);
    switch (op) {
    case EM_TAKE:
        em_copy_bytes(e, to, from, info->size);
        return true;
    case EM_COPY: {
        const Ty *opt_payload = NULL;
        if (enum_optional_single_ref(e, t, (EmMem){0, 0}, NULL, &opt_payload)) {
            if (!ev_pin(e, &to)) return false;
            em_load(e, 0, from, 8);
            em_store(e, 0, to, 8);
            int done = em_label(e);
            em_jump_zero(e, 0, true, true, done);
            count_reference(e, 0, opt_payload, true);
            em_place(e, done);
            return true;
        }
        if (ev_call_outlined_copy(e, t, to, from)) return true;
        if (!ev_pin(e, &to)) return false;
        em_copy_bytes(e, to, from, info->size);
        return count_all(e, true, t, to, NULL);
    }
    case EM_DESTROY: {
        const Ty *opt_payload = NULL;
        if (enum_optional_single_ref(e, t, (EmMem){0, 0}, NULL, &opt_payload)) {
            em_load(e, 0, to, 8);
            int done = em_label(e);
            em_jump_zero(e, 0, true, true, done);
            count_reference(e, 0, opt_payload, false);
            em_place(e, done);
            return true;
        }
        if (ev_call_outlined_unary(e, EV_OUT_DESTROY, t, to)) return true;
        return ev_pin(e, &to) && count_all(e, false, t, to, NULL);
    }
    case EM_COPY_ASSIGN:
    case EM_TAKE_ASSIGN: return assign_op(e, op, t, info->size, info->align, to, from);
    }
    return false;
}

/* ---- Handlers ---- */

bool em_op_copy_value(EmFn *e, const IrInst *i) {
    const IrValue *from = i->operands[0], *to = i->results[0];
    if (!ev_size(e, to)) return true;
    /* Integer split temporaries can borrow an unused preserved FP
     * register. A bitwise transfer preserves the complete word. */
    if (em_reg_of(e, from) && em_fp_reg_of(e, to)) {
        em_word(e, 0x9e670000u | (uint32_t)em_reg_of(e, from) << 5 | (uint32_t)em_fp_reg_of(e, to));
        return em_ok(e);
    }
    if (em_fp_reg_of(e, from) && em_reg_of(e, to)) {
        em_word(e, 0x9e660000u | (uint32_t)em_fp_reg_of(e, from) << 5 | (uint32_t)em_reg_of(e, to));
        return em_ok(e);
    }
    return em_value_op(e, EM_COPY, from->ty, em_home(e, to), em_home(e, from)) && em_ok(e);
}

/* `discard self` */
static bool lost_its_deinit(const IrValue *v) {
    while (v->def && v->def->op == IR_MOVE_VALUE_OP) v = v->def->operands[0];
    return v->def && v->def->op == IR_DROP_DEINIT_OP;
}

bool em_op_destroy_value(EmFn *e, const IrInst *i) {
    const IrValue *v = i->operands[0];
    bool deinit;
    if (!find_deinit(e, v->ty, &deinit)) return false;
    if (!ev_size(e, v) && !deinit) return true;
    EmMem home = ev_size(e, v) ? em_home(e, v) : (EmMem){EV_FP, 0};          /* a deinit runs for a value without bits as well */
    if (deinit && lost_its_deinit(v)) return (!ev_size(e, v) || count_inside(e, false, v->ty, home, NULL)) && em_ok(e);
    return em_value_op(e, EM_DESTROY, v->ty, home, home) && em_ok(e);
}

static EmValueOp addr_op(const IrInst *i) {
    bool take = (i->at.flags & IR_F_TAKE) != 0, init = (i->at.flags & IR_F_INIT) != 0;
    return take ? (init ? EM_TAKE : EM_TAKE_ASSIGN) : (init ? EM_COPY : EM_COPY_ASSIGN);
}

bool em_op_copy_addr(EmFn *e, const IrInst *i) {
    const IrValue *src = i->operands[0], *dst = i->operands[1];
    const EmHome *a = aggregate_local(e, src), *b = aggregate_local(e, dst);
    if (a && b && src != dst && a->offset == b->offset && a->size == b->size &&
        src->ty == dst->ty && addr_op(i) == EM_COPY && em_readonly_copy(e, src->ty))
        return count_all(e, true, src->ty, em_home(e, src), NULL) && em_ok(e);
    em_get_addr(e, 0, i->operands[1]);
    em_get_addr(e, 1, i->operands[0]);
    return em_value_op(e, addr_op(i), i->operands[0]->ty, (EmMem){0, 0}, (EmMem){1, 0}) && em_ok(e);
}

bool em_op_destroy_addr(EmFn *e, const IrInst *i) {
    em_get_addr(e, 0, i->operands[0]);
    return em_value_op(e, EM_DESTROY, i->operands[0]->ty, (EmMem){0, 0}, (EmMem){0, 0}) && em_ok(e);
}

/* Builtin.retain and its like: the count changes, the value stays. */
static bool count_operand(EmFn *e, const IrInst *i, bool retain) {
    const IrValue *v = i->operands[0];
    return !ev_size(e, v) || (count_all(e, retain, v->ty, em_home(e, v), NULL) && em_ok(e));
}
bool em_op_retain_value(EmFn *e, const IrInst *i) { return count_operand(e, i, true); }
bool em_op_release_value(EmFn *e, const IrInst *i) { return count_operand(e, i, false); }

bool em_op_autorelease_value(EmFn *e, const IrInst *i) {
    const IrValue *v = i->operands[0];
    const Ty *wrapped = ty_wrapped(e->cx, v->ty);
    if (!calls_of(e, wrapped ? wrapped : v->ty) || ev_size(e, v) < 8) {
        return em_refuse(e, ONE_WHY_UNSUPPORTED, ONE_CAP_OBJC_CALLS, i, "autorelease of something that is not one reference");
    }
    em_load(e, 0, em_home(e, v), 8);
    em_runtime(e, "objc_autorelease");
    return em_ok(e);
}

/* ---- What the frame plan has to keep ----
 * It runs before any home exists, so only types are asked here. */

EmNeeds em_value_op_needs(EmFn *e, EmValueOp op, const Ty *t) {
    const TlInfo *info = tl_info(e->cx, t, e->f->generics);
    if (!info || !info->is.known || (info->is.trivial && info->fixed)) return (EmNeeds){0, 0};
    uint32_t old = ev_is_opaque_exist(e, t) ? EV_EXIST_TABLES + 8u * ev_table_count(t) : info->is.address_only ? 0 : info->size;
    bool assign = op == EM_COPY_ASSIGN || op == EM_TAKE_ASSIGN;
    return (EmNeeds){assign ? old : 0, 2};
}

static uint32_t rounded(uint32_t size) { return (size + 15u) & ~15u; }

static uint32_t home_size(EmFn *e, const IrValue *v) {
    const TlInfo *info = v->is_addr ? NULL : tl_info(e->cx, v->ty, e->f->generics);
    return info ? info->size : 8;
}

/* What em_edge takes for the larger edge. */
static uint32_t edge_scratch(EmFn *e, const IrInst *i) {
    uint32_t most = 0;
    for (uint32_t k = 0; k < i->at.succ_count; k++) {
        const IrSucc *s = &i->at.succs[k];
        uint32_t sum = 0;
        for (uint32_t n = 0; n < s->count; n++) sum += rounded(home_size(e, i->operands[s->first + n]));
        if (sum > most) most = sum;
    }
    return most;
}

static EmNeeds cast_needs(EmFn *e, const IrInst *i) {
    const IrBlock *yes = i->at.succs[0].block;
    uint32_t size = yes->params.count ? home_size(e, yes->params.items[0]) : 0;
    return (EmNeeds){rounded(size > 8 ? size : 8) + 16 + edge_scratch(e, i), 1};       /* 16: the object of a metatype */
}

EmNeeds em_value_needs(EmFn *e, const IrInst *i) {
    const Ty *t = i->operand_count ? i->operands[0]->ty : NULL;
    switch (i->op) {
    case IR_COPY_ADDR_OP: return em_value_op_needs(e, addr_op(i), t);
    case IR_DESTROY_ADDR_OP: return em_value_op_needs(e, EM_DESTROY, t);
    case IR_STORE_OP: return i->at.flags & IR_F_ASSIGN ? em_value_op_needs(e, EM_TAKE_ASSIGN, t) : (EmNeeds){0, 0};
    case IR_INJECT_ENUM_ADDR_OP: case IR_SWITCH_ENUM_ADDR_OP: case IR_SELECT_ENUM_ADDR_OP:
        return (EmNeeds){edge_scratch(e, i), tl_class(e->cx, t, e->f->generics).address_only};
    case IR_SWITCH_ENUM_OP: return (EmNeeds){edge_scratch(e, i), 0};
    case IR_CHECKED_CAST_BR_OP: return cast_needs(e, i);
    case IR_CHECKED_CAST_ADDR_BR_OP: return (EmNeeds){24 + edge_scratch(e, i), 3};
    case IR_UNCONDITIONAL_CAST_OP: return (EmNeeds){0, 3};
    case IR_UNCONDITIONAL_CAST_REF_OP: return (EmNeeds){16, 1};
    case IR_LOAD_REF_OP: case IR_STORE_REF_OP: return (EmNeeds){8, 1};
    case IR_VALUE_METATYPE_OP: case IR_EXISTENTIAL_METATYPE_OP: return (EmNeeds){24, 1};
    case IR_PROJECT_ERROR_BOX_OP: case IR_OPEN_ERROR_BOX_OP: return (EmNeeds){24, 0};
    case IR_OPEN_EXISTENTIAL_REF_OP: case IR_OPEN_EXISTENTIAL_META_OP: return (EmNeeds){8, 0};
    case IR_INIT_EXISTENTIAL_ADDR_OP: case IR_OPEN_EXISTENTIAL_ADDR_OP: case IR_ALLOC_ERROR_BOX_OP:
    case IR_ALLOC_REF_OP: case IR_ALLOC_REF_DYNAMIC_OP: case IR_DEALLOC_PARTIAL_REF_OP: case IR_REF_TAIL_ADDR_OP:
        return (EmNeeds){0, 1};
    default: return (EmNeeds){0, 0};
    }
}
