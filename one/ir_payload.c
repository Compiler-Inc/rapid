/* Destructure a boxed enum without first manufacturing a second owner
 * of the box. Only the copied payload survives the borrow. */
#include "ir_sequence.h"
#include "tl.h"

static bool unary(const IrInst *i, IrOp op, const IrValue *arg) {
    return i && i->op == op && i->operand_count == 1 && i->operands[0] == arg;
}

static bool exclusive_field(const IrInst *source) {
    if (!source || source->op != IR_STRUCT_ELEMENT_ADDR_OP) return false;
    const IrFunc *f = source->block->func;
    const IrValue *base = source->operands[0];
    uint32_t first = ir_sig_first_param(f->sig);
    return !base->def && base->block == f->blocks.items[0] && base->index >= first &&
           base->index - first < f->sig->param_count &&
           f->sig->params[base->index - first].conv == IR_INDIRECT_INOUT;
}

/* The projection is used once, to initialize a fresh stack slot. No call,
 * write to the source or other release may intervene before the box dies. */
static IrInst *copied_payload(const IrBlock *bb, const bool *pinned) {
    IrValue *box = bb->params.items[0];
    IrInst *project = bb->first;
    if (box->own != IR_OWNED || box->uses != 2 || pinned[box->id] ||
        !unary(project, IR_PROJECT_BOX_OP, box) || project->results[0]->uses != 1) return NULL;
    IrInst *slot = project->next;
    if (!slot || slot->op != IR_ALLOC_STACK_OP || slot->operand_count) return NULL;
    const TlInfo *layout = tl_info(bb->func->module->cx, slot->results[0]->ty, NULL);
    if (!layout || !layout->is.known || !layout->is.copyable || layout->is.address_only ||
        !layout->fixed || layout->raw_layout || layout->addressable || !layout->takable) return NULL;
    IrInst *copy = slot->next;
    if (!copy || copy->op != IR_COPY_ADDR_OP || copy->at.flags != IR_F_INIT ||
        copy->operands[0] != project->results[0] || copy->operands[1] != slot->results[0])
        return NULL;
    for (IrInst *p = copy->next; p; p = p->next) {
        if (unary(p, IR_DESTROY_VALUE_OP, box)) return p;
        if (unary(p, IR_TUPLE_ELEMENT_ADDR_OP, slot->results[0])) continue;
        if (p->op == IR_LOAD_OP && (p->at.flags == IR_F_TAKE || p->at.flags == IR_F_TRIVIAL) &&
            unary(p->operands[0]->def, IR_TUPLE_ELEMENT_ADDR_OP, slot->results[0])) continue;
        return NULL;
    }
    return NULL;
}

/* When an owned field of the copied tuple is assigned back to the
 * scrutinee, transfer the take directly. The only operations between
 * assignment and cleanup must be trivial result construction. */
static void forward_taken_field(IrInst *end, const IrInst *source, const bool *pinned) {
    IrInst *take = end->prev, *copy = end->next;
    if (!take || take->op != IR_LOAD_OP || take->at.flags != IR_F_TAKE ||
        !unary(copy, IR_COPY_VALUE_OP, take->results[0])) return;
    IrValue *owned = take->results[0], *dup = copy->results[0];
    if (owned->own != IR_OWNED || owned->uses != 2 || dup->uses != 1 ||
        pinned[owned->id] || pinned[dup->id]) return;
    IrInst *field = copy->next;
    if (!unary(field, IR_STRUCT_ELEMENT_ADDR_OP, source->operands[0]) ||
        field->at.decl != source->at.decl) return;
    IrInst *store = field->next;
    if (!store || store->op != IR_STORE_OP || store->at.flags != IR_F_ASSIGN ||
        store->operands[0] != dup || store->operands[1] != field->results[0]) return;
    IrInst *release = store->next;
    for (; release; release = release->next) {
        if (unary(release, IR_DESTROY_VALUE_OP, owned)) break;
        if (release->op == IR_INJECT_ENUM_ADDR_OP || release->op == IR_INIT_ENUM_DATA_ADDR_OP) continue;
        if ((release->op == IR_LOAD_OP || release->op == IR_STORE_OP) &&
            release->at.flags == IR_F_TRIVIAL) continue;
        return;
    }
    if (!release) return;
    store->operands[0] = owned;
    ++owned->uses;
    --dup->uses;
    ir_remove(copy);
    ir_remove(release);
}

static bool borrow_switch(IrInst *sw, const bool *pinned) {
    if (!sw || sw->op != IR_SWITCH_ENUM_OP || sw->operand_count != 1 || sw->at.case_count != 2 ||
        sw->at.succ_count != 2 || sw->at.cases[0].is_default || sw->at.cases[1].is_default)
        return false;
    IrValue *value = sw->operands[0];
    IrInst *load = value->def;
    if (!load || load != sw->prev || load->op != IR_LOAD_OP || load->at.flags != IR_F_COPY ||
        value->own != IR_OWNED || value->uses != 1 || pinned[value->id]) return false;
    IrInst *source = load->operands[0]->def;
    if (!exclusive_field(source)) return false;
    IrBlock *some = sw->at.succs[0].block, *empty = sw->at.succs[1].block;
    if (!some->params.count) {
        IrBlock *tmp = some;
        some = empty;
        empty = tmp;
    }
    if (some == sw->block || empty == sw->block || some->preds.count != 1 || empty->preds.count != 1 ||
        some->params.count != 1 || empty->params.count) return false;
    IrInst *end = copied_payload(some, pinned);
    if (!end) return false;
    forward_taken_field(end, source, pinned);
    load->op = IR_LOAD_BORROW_OP;
    load->at.flags = 0;
    value->own = IR_GUARANTEED;
    some->params.items[0]->own = IR_GUARANTEED;
    ir_insert_before(end, IR_END_BORROW_OP, &value, 1, NULL, NULL, 0);
    ir_insert_before(empty->first, IR_END_BORROW_OP, &value, 1, NULL, NULL, 0);
    ir_remove(end);
    return true;
}

bool ir_borrow_boxed_payloads(IrFunc *f, const bool *pinned) {
    if (f->generics || f->sig->async || f->sig->coro != IR_CORO_NONE) return false;
    bool changed = false;
    for (uint32_t k = 0; k < f->blocks.count; ++k)
        changed |= borrow_switch(f->blocks.items[k]->last, pinned);
    return changed;
}
