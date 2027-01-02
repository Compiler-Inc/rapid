/* Forward a trivial enum across short joins without materializing it in
 * the producer's temporary. Each predecessor performs the same writes, in
 * order, then branches to the original continuation. */
#include "ir_join.h"
#include "ir_opt_cfg.h"

static bool stored(const IrInst *i, const IrValue *slot) {
    return i && i->op == IR_STORE_OP && i->at.flags == IR_F_TRIVIAL && i->operands[1] == slot &&
           i->operands[0]->own == IR_NONE && i->operands[0]->def &&
           i->operands[0]->def->op == IR_ENUM_OP && i->operands[0]->def->operand_count <= 1;
}

static IrValue *local(const IrInst *read) {
    if (!read || read->op != IR_LOAD_OP || read->at.flags != IR_F_TRIVIAL ||
        read->results[0]->own != IR_NONE) return NULL;
    IrValue *slot = read->operands[0];
    return slot->def && slot->def->op == IR_ALLOC_STACK_OP && !slot->def->operand_count ? slot : NULL;
}

static IrValue *switch_slot(const IrBlock *bb) {
    const IrInst *load = bb->first, *sw = bb->last;
    if (bb->params.count || load->next != sw || sw->op != IR_SWITCH_ENUM_OP ||
        sw->operand_count != 1 || sw->at.succ_count != sw->at.case_count) return NULL;
    IrValue *slot = local(load);
    return slot && sw->operands[0] == load->results[0] && sw->operands[0]->uses == 1 ? slot : NULL;
}

static bool forward_stores(IrBlock *bb, const bool *pinned) {
    IrInst *load = bb->first, *br = bb->last;
    if (br->op != IR_BR_OP || br->operand_count || bb->params.count ||
        bb->preds.count < 2 || bb->preds.count > 4) return false;
    IrValue *slot = local(load);
    if (!slot || slot->uses != bb->preds.count + 2 || pinned[slot->id] ||
        pinned[load->results[0]->id]) return false;
    IrInst *end = br->prev;
    IrValue *out = switch_slot(br->at.succs[0].block);
    if (!out || out == slot || !end || end->op != IR_DEALLOC_STACK_OP ||
        end->operands[0] != slot || !end->prev || end->prev->op != IR_STORE_OP ||
        end->prev->operands[1] != out) return false;
    unsigned writes = 0;
    for (IrInst *i = load->next; i != end; i = i->next) {
        if (i->op == IR_TUPLE_ELEMENT_ADDR_OP || i->op == IR_STRUCT_ELEMENT_ADDR_OP) {
            if (!i->next || i->next->op != IR_STORE_OP || i->next->operands[1] != i->results[0] ||
                i->results[0]->uses != 1 || pinned[i->results[0]->id]) return false;
            i = i->next;
        }
        if (i->op != IR_STORE_OP || i->at.flags != IR_F_TRIVIAL ||
            i->operands[0] != load->results[0] || ++writes > 3) return false;
    }
    if (!writes || writes != load->results[0]->uses) return false;
    for (uint32_t k = 0; k < bb->preds.count; ++k) {
        IrInst *in = bb->preds.items[k]->last;
        if (in->op != IR_BR_OP || in->operand_count || in->at.succs[0].block != bb ||
            !stored(in->prev, slot)) return false;
    }
    for (uint32_t k = 0; k < bb->preds.count; ++k) {
        IrInst *in = bb->preds.items[k]->last;
        IrInst *old = in->prev;
        for (IrInst *i = load->next; i != end; i = i->next) {
            IrValue *dst;
            if (i->op == IR_STORE_OP) dst = i->operands[1];
            else {
                dst = ir_insert_before(in, i->op, i->operands, 1, &i->at, NULL, 0)->results[0];
                i = i->next;
            }
            IrValue *args[] = {old->operands[0], dst};
            ir_insert_before(in, IR_STORE_OP, args, 2, &i->at, NULL, 0);
        }
        ir_remove(old);
        in->at.succs[0].block = br->at.succs[0].block;
    }
    return true;
}

/* Some incoming cases may still be unknown. Leave those edges and the
 * original switch intact. No other use may observe a store we remove. */
static bool direct_cases(IrFunc *f, IrBlock *bb, const bool *pinned) {
    IrInst *load = bb->first, *sw = bb->last;
    IrValue *slot = switch_slot(bb);
    if (!slot || pinned[load->results[0]->id] || pinned[slot->id] ||
        bb->preds.count > 12) return false;
    uint32_t uses = 1;
    for (uint32_t k = 0; k < sw->at.succ_count; ++k) {
        IrBlock *arm = sw->at.succs[k].block;
        if (arm == bb || arm->preds.count != 1 || arm->first->op != IR_DEALLOC_STACK_OP ||
            arm->first->operands[0] != slot) return false;
        ++uses;
    }
    for (uint32_t k = 0; k < bb->preds.count; ++k) {
        const IrInst *br = bb->preds.items[k]->last;
        const IrInst *put = br->prev;
        if (br->op != IR_BR_OP || br->operand_count || !put || put->op != IR_STORE_OP ||
            put->at.flags != IR_F_TRIVIAL || put->operands[1] != slot) return false;
        ++uses;
    }
    if (uses != slot->uses) return false;
    bool changed = false;
    for (uint32_t k = 0; k < bb->preds.count; ++k) {
        IrInst *br = bb->preds.items[k]->last;
        IrInst *put = br->prev;
        if (!stored(put, slot)) continue;
        IrValue *v = put->operands[0];
        uint32_t selected = sw->at.case_count;
        for (uint32_t c = 0; c < sw->at.case_count; ++c) {
            const IrCase *tag = &sw->at.cases[c];
            if (tag->is_default) selected = c;
            else if (tag->decl == v->def->at.decl) {
                selected = c;
                break;
            }
        }
        if (selected >= sw->at.case_count) continue;
        IrBlock *arm = sw->at.succs[selected].block;
        IrValue *payload = sw->at.cases[selected].is_default ? v :
                           v->def->operand_count ? v->def->operands[0] : NULL;
        if (arm->params.count != (payload != NULL) ||
            (payload && (payload->is_addr || payload->own != IR_NONE ||
                         payload->ty != arm->params.items[0]->ty))) continue;
        IrB b = {.m = f->module, .f = f, .block = br->block, .loc = br->loc, .scope = br->scope};
        ir_remove(put);
        ir_remove(br);
        irb_br(&b, arm, &payload, payload != NULL);
        changed = true;
    }
    return changed;
}

bool ir_forward_enum_stores(IrFunc *f, Arena *a, const bool *pinned) {
    ONE_VEC(IrInst *) temps = {0};
    ir_preds(f);
    for (uint32_t k = 1; k < f->blocks.count; ++k) {
        IrBlock *bb = f->blocks.items[k];
        if (forward_stores(bb, pinned)) *ONE_PUSH(a, &temps) = bb->first->operands[0]->def;
    }
    if (temps.count) {
        (void)ir_opt_cfg_remove_unreachable(f, a);
        for (uint32_t k = 0; k < temps.count; ++k)
            if (temps.items[k]->block) ir_remove(temps.items[k]);
        ir_preds(f);
    }
    bool changed = false;
    for (uint32_t k = 1; k < f->blocks.count; ++k)
        changed |= direct_cases(f, f->blocks.items[k], pinned);
    if (changed) {
        ir_preds(f);
        (void)ir_opt_cfg_remove_unreachable(f, a);
    }
    return changed || temps.count;
}
/* A case payload is supplied before the other edge arguments move. Keep
 * the explicit arguments live across that supply, then move all values
 * together in a normal branch. This also exposes the switch to splitting
 * of locally stored enum values. */
bool ir_split_payload_edges(IrFunc *f, Arena *arena) {
    uint32_t count = f->blocks.count;
    for (uint32_t k = 0; k < count; ++k) {
        IrInst *sw = f->blocks.items[k]->last;
        if (sw->op != IR_SWITCH_ENUM_OP || sw->operand_count < 2 || ir_own_operands(sw) != 1)
            continue;
        uint32_t w = 1;
        for (uint32_t s = 0; s < sw->at.succ_count; ++s) {
            IrSucc *edge = &sw->at.succs[s];
            IrBlock *dst = edge->block;
            IrValue **in = sw->operands + edge->first;
            edge->first = w;
            if (!edge->count) continue;
            bool trivial = dst->params.count == edge->count + 1;
            for (uint32_t p = 0; trivial && p < dst->params.count; ++p)
                trivial = dst->params.items[p]->own == IR_NONE && !dst->params.items[p]->is_addr;
            if (!trivial) {
                for (uint32_t p = 0; p < edge->count; ++p) sw->operands[w++] = in[p];
                continue;
            }
            IrB b = {.m = f->module, .f = f, .scope = sw->scope, .loc = sw->loc};
            edge->block = irb_block(&b);
            irb_at(&b, edge->block);
            IrValue **args = ONE_NEW_N(arena, IrValue *, dst->params.count);
            args[0] = irb_param(&b, b.block, dst->params.items[0]->ty, false, IR_NONE);
            for (uint32_t p = 0; p < edge->count; ++p) {
                args[p + 1] = in[p];
                --in[p]->uses;
            }
            irb_br(&b, dst, args, dst->params.count);
            edge->count = 0;
        }
        sw->operand_count = w;
    }
    if (f->blocks.count == count) return false;
    ir_preds(f);
    return true;
}
