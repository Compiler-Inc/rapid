/*
 * ir_verify.c: checks one function in three steps, each of which may rely on the ones before:
 *   1. the links: blocks, instructions, values, use counts (here);
 *   2. every instruction by itself (ir_verify_ops.c), every type, and that a definition dominates its uses (here);
 *   3. ownership, borrows and stack order along every path (ir_verify_flow.c).
 * Each step walks the function once. The first mistake is reported, and the function is given up.
 */
#include "ir_pass.h"

#include <stdarg.h>
#include <stdio.h>

/* ---- Reports ---- */

static bool report(Vf *v, const char *place, OneWhy why, const char *fmt, va_list args) {
    char text[256], where[96] = "";
    vsnprintf(text, sizeof text, fmt, args);
    if (v->at && v->at_block) snprintf(where, sizeof where, "%s in bb%u: ", ir_op_info[v->at->op].name, v->at_block->id);
    else if (v->at_block) snprintf(where, sizeof where, "bb%u: ", v->at_block->id);
    one_refuse_at(v->cx, place, ONE_VERIFY, why, ONE_CAP_BASE, v->at ? v->at->loc : v->f->loc, "%s%s", where, text);
    return false;
}

bool vf_bad(Vf *v, const char *place, const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    report(v, place, ONE_WHY_BUG, fmt, args);
    va_end(args);
    return false;
}

bool vf_unknown(Vf *v, const char *place, const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    report(v, place, ONE_WHY_UNKNOWN, fmt, args);
    va_end(args);
    return false;
}

/* ---- Step 1: the links ---- */

static bool enter_value(Vf *v, IrValue *x, const IrInst *def, IrBlock *block, uint32_t index) {
    if (!x || !x->ty) return VF_BAD(v, "a value or its type is missing");
    if (x->id >= v->f->value_count || v->values[x->id]) return VF_BAD(v, "value number %u is not the only one", x->id);
    if (x->def != def || x->index != index || (!def && x->block != block)) return VF_BAD(v, "value %u does not know where it is made", x->id);
    v->values[x->id] = x;
    v->order[x->id] = v->at_order;
    return true;
}

static bool enter_inst(Vf *v, IrInst *i, IrBlock *b) {
    if (i->block != b) return VF_BAD(v, "the instruction belongs to another block");
    if (i->op == IR_OP_NONE || i->op >= IR_OP_COUNT) return VF_BAD(v, "no such instruction");
    bool ends = (ir_op_info[i->op].flags & IR_OPF_TERM) != 0;
    if (ends != (i->next == NULL)) return VF_BAD(v, ends ? "something follows the end of the block" : "the block does not end");
    for (uint32_t r = 0; r < i->result_count; r++)
        if (!enter_value(v, i->results[r], i, b, r)) return false;
    for (uint32_t s = 0; s < i->at.succ_count; s++) {
        const IrBlock *to = i->at.succs[s].block;
        if (!to || to->func != v->f || to->id >= v->f->block_count) return VF_BAD(v, "successor %u is no block of the function", s);
        if (to == v->f->blocks.items[0]) return VF_BAD(v, "nothing may go back to the entry block");
        if ((uint64_t)i->at.succs[s].first + i->at.succs[s].count > i->operand_count) return VF_BAD(v, "successor %u takes operands that are not there", s);
    }
    return true;
}

static bool enter_block(Vf *v, IrBlock *b, bool *seen) {
    v->at = NULL;
    v->at_block = b;
    if (b->func != v->f || b->id >= v->f->block_count || seen[b->id]) return VF_BAD(v, "the block is not the only one with its number");
    seen[b->id] = true;
    for (uint32_t p = 0; p < b->params.count; p++)
        if (!enter_value(v, b->params.items[p], NULL, b, p)) return false;
    const IrInst *before = NULL;
    for (IrInst *i = b->first; i; before = i, i = i->next) {
        v->at_order++;
        v->at = i;
        if (i->prev != before) return VF_BAD(v, "the instructions are not linked in both directions");
        if (!enter_inst(v, i, b)) return false;
    }
    if (!before) return VF_BAD(v, "the block is empty");
    return b->last == before || VF_BAD(v, "the block has another last instruction");
}

static bool uses_match(Vf *v, const uint32_t *uses) {
    v->at = NULL;
    v->at_block = NULL;
    for (uint32_t id = 0; id < v->f->value_count; id++)
        if (v->values[id] && v->values[id]->uses != uses[id])
            return VF_BAD(v, "value %u has %u uses but counts %u", id, uses[id], v->values[id]->uses);
    return true;
}

static bool links(Vf *v) {
    IrFunc *f = v->f;
    bool *seen = ONE_NEW_N(v->arena, bool, f->block_count + 1);
    uint32_t *uses = ONE_NEW_N(v->arena, uint32_t, f->value_count + 1);
    for (uint32_t b = 0; b < f->blocks.count; b++)
        if (!enter_block(v, f->blocks.items[b], seen)) return false;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        v->at_block = f->blocks.items[b];
        for (IrInst *i = v->at_block->first; i; i = i->next) {
            v->at = i;
            for (uint32_t s = 0; s < i->at.succ_count; s++)
                if (!seen[i->at.succs[s].block->id]) return VF_BAD(v, "successor %u is not among the blocks", s);
            for (uint32_t n = 0; n < i->operand_count; n++) {
                const IrValue *x = i->operands[n];
                if (!x || x->id >= f->value_count || v->values[x->id] != x) return VF_BAD(v, "operand %u is no value of the function", n);
                uses[x->id]++;
            }
        }
    }
    return uses_match(v, uses);
}

/* ---- Types ---- */

static void note_open(Vf *v, uint32_t id) { *ONE_PUSH(v->arena, &v->opens) = id; }

static void find_opened_sig(Vf *v, const IrSig *sig);

static void find_opened_list(Vf *v, const Ty *const *types, uint32_t count);

/* Collects the opened and pack element types in `t`. The flags keep it out of types that have none. */
static void find_opened(Vf *v, const Ty *t) {
    if (!t || !(t->flags & (TY_HAS_OPENED | TY_HAS_PACK_ELEMENT))) return;
    switch (t->kind) {
    case TY_OPENED: note_open(v, t->as.opened.id); find_opened(v, t->as.opened.exist); return;
    case TY_PACK_ELEMENT: note_open(v, t->as.pack_element.id); return;
    case TY_NOMINAL: find_opened_list(v, t->as.nominal.args, t->as.nominal.arg_count); return;
    case TY_PACK: find_opened_list(v, t->as.pack.elems, t->as.pack.count); return;
    case TY_TUPLE:
        for (uint32_t i = 0; i < t->as.tuple.count; i++) find_opened(v, t->as.tuple.elems[i].type);
        return;
    case TY_FUNC:
        for (uint32_t i = 0; i < t->as.func.param_count; i++) find_opened(v, t->as.func.params[i].type);
        find_opened(v, t->as.func.result);
        find_opened(v, t->as.func.thrown);
        find_opened(v, t->as.func.global_actor);
        return;
    case TY_LFUNC: find_opened_sig(v, t->as.lfunc); return;
    case TY_EXIST:
        find_opened(v, t->as.exist.superclass);
        for (uint32_t i = 0; i < t->as.exist.req_count; i++) find_opened(v, t->as.exist.reqs[i].type);
        return;
    case TY_ASSOC: find_opened(v, t->as.assoc.base); return;
    case TY_OPAQUE:
        if (t->as.opaque.subs && t->as.opaque.subs->sig) find_opened_list(v, t->as.opaque.subs->types, t->as.opaque.subs->sig->param_count);
        return;
    case TY_REF: find_opened(v, t->as.ref.type); return;
    case TY_METATYPE: case TY_EXIST_META: case TY_PACK_EXPANSION: case TY_SELF: case TY_ERROR_BOX: case TY_BLOCK_STORAGE:
        find_opened(v, t->as.inner);
        return;
    default: return;
    }
}

static void find_opened_list(Vf *v, const Ty *const *types, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) find_opened(v, types[i]);
}

static void find_opened_sig(Vf *v, const IrSig *sig) {
    for (uint32_t i = 0; i < sig->param_count; i++) find_opened(v, sig->params[i].ty);
    for (uint32_t i = 0; i < sig->result_count; i++) find_opened(v, sig->results[i].ty);
    for (uint32_t i = 0; i < sig->yield_count; i++) find_opened(v, sig->yields[i].ty);
    if (sig->error) find_opened(v, sig->error->ty);
}

static bool slots_reduced(Vf *v, const IrSlotTy *slots, uint32_t count, const GenSig *in) {
    for (uint32_t i = 0; i < count; i++)
        if (ty_reduce(v->cx, slots[i].ty, in) != slots[i].ty) return false;
    return true;
}

/* A generic function has parameters of its own, and its types are reduced for these. */
static bool reduced(Vf *v, const Ty *t) {
    if (t->kind != TY_LFUNC || !t->as.lfunc->generics) return ty_reduce(v->cx, t, v->f->generics) == t;
    const IrSig *s = t->as.lfunc;
    return slots_reduced(v, s->params, s->param_count, s->generics) && slots_reduced(v, s->results, s->result_count, s->generics) &&
           slots_reduced(v, s->yields, s->yield_count, s->generics) && (!s->error || slots_reduced(v, s->error, 1, s->generics));
}

const VfType *vf_type(Vf *v, const Ty *t) {
    uint32_t id = id_map_get(&v->type_ids, t);
    if (id != ID_MAP_NONE) return &v->types.items[id];
    if (!ty_known(t)) { VF_BAD(v, "a type is not known"); return NULL; }
    if (!reduced(v, t)) { VF_BAD(v, "a type is not reduced"); return NULL; }
    VfType f = {.type = t, .is = tl_class(v->cx, t, v->f->generics), .first_open = v->opens.count};
    if (!f.is.known) { VF_UNKNOWN(v, "how a type is held"); return NULL; }
    find_opened(v, t);
    f.open_count = v->opens.count - f.first_open;
    id = v->types.count;
    *ONE_PUSH(v->arena, &v->types) = f;
    id_map_put(&v->type_ids, t, id);
    return &v->types.items[id];
}

/* A formal function type or a metatype without representation where a lowered type has to be. */
static bool has_formal_part(OneCx *cx, const Ty *t) {
    if (t->kind == TY_FUNC) return true;
    if (t->kind == TY_METATYPE || t->kind == TY_EXIST_META) return t->meta == TY_META_NONE;
    if (t->kind == TY_TUPLE) {
        for (uint32_t i = 0; i < t->as.tuple.count; i++)
            if (has_formal_part(cx, t->as.tuple.elems[i].type)) return true;
        return false;
    }
    const Ty *wrapped = ty_wrapped(cx, t);
    return wrapped && has_formal_part(cx, wrapped);
}

static const VfOpener *opener_of(const Vf *v, uint32_t id) {
    const uint32_t at = id_map_get(&v->opener_ids, (const void *)((uintptr_t)id + 1u));
    return at == ID_MAP_NONE ? NULL : &v->openers.items[at];
}

static bool in_scope(Vf *v, const uint32_t *ids, uint32_t count) {
    for (uint32_t n = 0; n < count; n++) {
        const VfOpener *o = opener_of(v, ids[n]);
        if (!o) return VF_BAD(v, "nothing opens type number %u", ids[n]);
        bool before = o->inst->block == v->at_block ? o->order <= v->at_order : ir_dominates(v->dom, o->inst->block, v->at_block);
        if (!before) return VF_BAD(v, "opened type number %u is not valid here", ids[n]);
    }
    return true;
}

static bool type_here(Vf *v, const Ty *t) {
    if (!t) return true;
    if (!(t->flags & (TY_HAS_OPENED | TY_HAS_PACK_ELEMENT))) return vf_type(v, t) != NULL;
    const VfType *f = vf_type(v, t);
    return f && in_scope(v, v->opens.items + f->first_open, f->open_count);
}

/* Formal types are not held by anybody, so only what every type has to keep is asked of them. */
static bool formal_here(Vf *v, const Ty *t) {
    if (!t) return true;
    if (!ty_known(t)) return VF_BAD(v, "a type is not known");
    if (!(t->flags & (TY_HAS_PARAM | TY_HAS_ASSOC | TY_HAS_OPENED | TY_HAS_PACK_ELEMENT))) return true;
    if (!reduced(v, t)) return VF_BAD(v, "a type is not reduced");
    uint32_t first = v->opens.count;
    find_opened(v, t);
    uint32_t count = v->opens.count - first;
    v->opens.count = first;
    return in_scope(v, v->opens.items + first, count);
}

static bool value_type(Vf *v, const IrValue *x) {
    if (!type_here(v, x->ty)) return false;
    const TlClass is = vf_type(v, x->ty)->is;
    if (has_formal_part(v->cx, x->ty)) return VF_BAD(v, "value %u has a formal type", x->id);
    if (x->is_addr) return x->own == IR_NONE || VF_BAD(v, "address %u cannot have ownership", x->id);
    if (is.address_only) return VF_BAD(v, "value %u is of a type that exists only in memory", x->id);
    return !is.trivial || x->own == IR_NONE || VF_BAD(v, "trivial value %u cannot have ownership", x->id);
}

static bool types_of(Vf *v, const IrInst *i) {
    for (uint32_t r = 0; r < i->result_count; r++)
        if (!value_type(v, i->results[r])) return false;
    if (!formal_here(v, i->at.ty) || !formal_here(v, i->at.ty2)) return false;
    const Substs *subs = i->at.subs;
    for (uint32_t n = 0; subs && subs->sig && n < subs->sig->param_count; n++)
        if (!formal_here(v, subs->types[n])) return false;
    for (uint32_t c = 0; c < i->at.conf_count; c++)
        if (!i->at.confs[c]) return VF_BAD(v, "conformance %u is missing", c);
    return true;
}

/* ---- Step 2: instructions ---- */

/* The id that the instruction opens; false: it opens none. */
static bool opens(const IrInst *i, uint32_t *id) {
    const Ty *t = i->at.ty;
    switch (i->op) {
    case IR_OPEN_PACK_ELEMENT_OP: *id = i->at.index; return true;
    case IR_OPEN_EXISTENTIAL_META_OP:
        while (t && (t->kind == TY_METATYPE || t->kind == TY_EXIST_META)) t = t->as.inner;
        break;
    case IR_OPEN_EXISTENTIAL_ADDR_OP: case IR_OPEN_EXISTENTIAL_REF_OP: case IR_OPEN_ERROR_BOX_OP: break;
    default: return false;
    }
    if (!ty_is(t, TY_OPENED)) return false;
    *id = t->as.opened.id;
    return true;
}

static bool find_openers(Vf *v) {
    uint32_t order = 0, id;
    for (uint32_t b = 0; b < v->f->blocks.count; b++) {
        v->at_block = v->f->blocks.items[b];
        for (const IrInst *i = v->at_block->first; i; i = i->next) {
            order++;
            if (!opens(i, &id)) continue;
            v->at = i;
            if (id >= v->f->opened_count) return VF_BAD(v, "opened type number %u was never given out", id);
            if (opener_of(v, id)) return VF_BAD(v, "type number %u is opened twice", id);
            id_map_put(&v->opener_ids, (const void *)((uintptr_t)id + 1u), v->openers.count);
            *ONE_PUSH(v->arena, &v->openers) = (VfOpener){i, order};
        }
    }
    return true;
}

static bool dominated(Vf *v, const IrInst *i) {
    for (uint32_t n = 0; n < i->operand_count; n++) {
        const IrValue *x = i->operands[n];
        const IrBlock *from = x->def ? x->def->block : x->block;
        bool before = from == i->block ? v->order[x->id] < v->at_order || !x->def : ir_dominates(v->dom, from, i->block);
        if (!before) return VF_BAD(v, "operand %u is not made on every path that leads here", n);
    }
    return true;
}

static IrOwn param_own(IrConv c, bool trivial) {
    if (trivial || ir_conv_is_addr(c)) return IR_NONE;
    return c == IR_IN_OWNED ? IR_OWNED : c == IR_IN_GUARANTEED ? IR_GUARANTEED : IR_UNOWNED;
}

static bool same_inside(OneCx *cx, const Ty *said, const Ty *real);

static bool all_same_inside(OneCx *cx, const Ty *const *said, const Ty *const *real, uint32_t count) {
    for (uint32_t i = 0; i < count; i++)
        if (!same_inside(cx, said[i], real[i])) return false;
    return true;
}

/* A signature says `some P` to those outside; the body may know what lies behind it. */
static bool same_inside(OneCx *cx, const Ty *said, const Ty *real) {
    if (said == real) return true;
    if (!(said->flags & TY_HAS_OPAQUE)) return false;
    if (said->kind == TY_OPAQUE) {
        const Ty *behind = dcl_opaque_underlying(cx, said->as.opaque.owner, said->as.opaque.index);
        const Substs *subs = said->as.opaque.subs;
        return behind && same_inside(cx, subs ? ty_subst(cx, behind, subs, NULL) : behind, real);
    }
    if (said->kind != real->kind) return false;
    if (said->kind == TY_NOMINAL)
        return said->as.nominal.decl == real->as.nominal.decl && said->as.nominal.arg_count == real->as.nominal.arg_count &&
               all_same_inside(cx, said->as.nominal.args, real->as.nominal.args, real->as.nominal.arg_count);
    if (said->kind != TY_TUPLE || said->as.tuple.count != real->as.tuple.count) return false;
    for (uint32_t i = 0; i < real->as.tuple.count; i++)
        if (!same_inside(cx, said->as.tuple.elems[i].type, real->as.tuple.elems[i].type)) return false;
    return true;
}

static bool entry_param(Vf *v, const IrSlotTy *slot, uint32_t *next) {
    const IrBlock *b = v->f->blocks.items[0];
    if (*next == b->params.count) return VF_BAD(v, "the entry block has too few parameters");
    const IrValue *p = b->params.items[(*next)++];
    if (!same_inside(v->cx, slot->ty, p->ty) || p->is_addr != ir_conv_is_addr(slot->conv)) return VF_BAD(v, "parameter %u is not as in the signature", p->index);
    const VfType *t = vf_type(v, p->ty);
    return t && (p->own == param_own(slot->conv, t->is.trivial) || VF_BAD(v, "parameter %u has the wrong ownership", p->index));
}

static bool entry(Vf *v) {
    const IrSig *sig = v->f->sig;
    uint32_t next = 0;
    v->at = NULL;
    v->at_block = v->f->blocks.items[0];
    for (uint32_t r = 0; r < sig->result_count; r++)
        if (ir_conv_is_addr(sig->results[r].conv) && !entry_param(v, &sig->results[r], &next)) return false;
    if (ir_sig_error_addr(sig) && !entry_param(v, sig->error, &next)) return false;
    for (uint32_t p = 0; p < sig->param_count; p++)
        if (!entry_param(v, &sig->params[p], &next)) return false;
    return next == v->at_block->params.count || VF_BAD(v, "the entry block has too many parameters");
}

static bool instructions(Vf *v) {
    v->at_order = 0;
    for (uint32_t n = 0; n < v->f->blocks.count; n++) {
        const IrBlock *b = v->f->blocks.items[n];
        v->at_block = b;
        v->at = NULL;
        for (uint32_t p = 0; p < b->params.count; p++)
            if (!value_type(v, b->params.items[p])) return false;
        for (const IrInst *i = b->first; i; i = i->next) {
            v->at_order++;
            v->at = i;
            if (!types_of(v, i) || !vf_op(v, i) || !vf_edges(v, i)) return false;
            if (v->reached[b->id] && !dominated(v, i)) return false;
        }
    }
    return true;
}

/* ---- The whole ---- */

static void find_reached(Vf *v) {
    uint32_t count;
    IrBlock *const *order = ir_order(v->f, v->arena, &count);
    v->reached = ONE_NEW_N(v->arena, bool, v->f->block_count + 1);
    for (uint32_t i = 0; i < count; i++) v->reached[order[i]->id] = true;
    v->dom = ir_dom(v->f, v->arena);
}

static bool verify(OneCx *cx, IrFunc *f, Arena *arena) {
    Vf v = {.cx = cx, .f = f, .arena = arena};
    v.type_ids.arena = v.opener_ids.arena = arena;
    if (f->is_declaration) return !f->blocks.count || VF_BAD(&v, "a declaration has a body");
    if (!f->sig) return VF_BAD(&v, "the function has no signature");
    if (!f->blocks.count) return VF_BAD(&v, "the function has no body");
    v.values = ONE_NEW_N(arena, IrValue *, f->value_count + 1);
    v.order = ONE_NEW_N(arena, uint32_t, f->value_count + 1);
    if (!links(&v)) return false;
    ir_preds(f);
    find_reached(&v);
    return find_openers(&v) && entry(&v) && instructions(&v) && vf_flow(&v);
}

bool ir_verify_func(IrModule *m, IrFunc *f) {
    Arena arena;
    const char *outer = m->cx->symbol;
    arena_init(&arena, 64u * 1024u);
    m->cx->symbol = f->symbol;
    bool ok = verify(m->cx, f, &arena);
    m->cx->symbol = outer;
    arena_free(&arena);
    return ok;
}

bool ir_verify(IrModule *m) {
    bool ok = true;
    for (uint32_t i = 0; i < m->funcs.count; i++)
        if (!m->funcs.items[i]->refused && !ir_verify_func(m, m->funcs.items[i])) ok = false;
    return ok;
}
