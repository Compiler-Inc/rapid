/* Eliminate a temporary sequence window consumed by a single traversal.
 * For an immutable integer range, stepping the original iterator has no
 * effects. Preserve the actual range creation, checks and loop body. */
#include "ir_sequence.h"
#include "ir_loop.h"
#include "ir_opt_inlinable.h"
#include "tl.h"

typedef struct {
    IrInst *call, *make, *store, *take, *extract, *release, *next;
    IrValue *source, *range, *argument;
    const Dcl *lower, *upper, *integer;
    IrBlock *body, *exit;
    IrLoop *loop;
    IrWindowKind kind;
    bool sized;
} Window;

static const IrFunc *library(const IrInst *call) {
    if (!call || call->op != IR_APPLY_OP || !call->operand_count || call->at.sig) return NULL;
    const IrInst *ref = call->operands[0]->def;
    const IrFunc *fn = ref && ref->op == IR_FUNCTION_REF_OP ? ref->at.func : NULL;
    return fn && fn->decl && fn->decl->image && !fn->is_dynamic_replaceable && !fn->context &&
           !fn->refused && fn->sig && !fn->sig->async && !fn->sig->error &&
           fn->sig->coro == IR_CORO_NONE ? fn : NULL;
}

static bool unary(const IrInst *i, IrOp op, const IrValue *v) {
    return i && i->op == op && i->operand_count == 1 && i->operands[0] == v;
}

static IrValue *input(const IrInst *use, IrValue *slot, uint32_t flags) {
    const IrInst *i = ir_sequence_writer(use, slot);
    return i && i->op == IR_STORE_OP && i->at.flags == flags && i->operands[1] == slot
        ? i->operands[0] : NULL;
}

static IrValue *original(IrValue *v) {
    while (v && v->def && (v->def->op == IR_COPY_VALUE_OP || v->def->op == IR_BEGIN_BORROW_OP))
        v = v->def->operands[0];
    return v;
}

static const IrInst *producer(IrValue *v, uint32_t flags) {
    const IrInst *load = v ? v->def : NULL;
    if (!load || load->op != IR_LOAD_OP || load->at.flags != flags) return NULL;
    IrValue *slot = load->operands[0];
    const IrInst *make = ir_sequence_writer(load, slot);
    return make && make->op == IR_APPLY_OP && !make->at.flags && !make->result_count &&
           make->operand_count == 3 && make->operands[1] == slot ? make : NULL;
}

/* Look through a lazy view and type erasure, but never through an
 * arbitrary iterator factory. Accept a range iterator only when its
 * current position is still the lower bound. */
static bool range_source(IrModule *m, Window *w, bool lazy) {
    OneCx *cx = m->cx;
    IrValue *v = w->source;
    if (lazy) {
        const IrInst *view = producer(original(input(w->call, v, IR_F_INIT)), IR_F_TAKE);
        const IrFunc *fn = library(view);
        if (!fn || fn->decl->kind != DCL_ACCESSOR || fn->decl->acc != DCL_GET ||
            !dcl_is_known(cx, fn->decl->parent, DCL_K_SEQUENCE_LAZY)) return false;
        v = input(view, view->operands[2], IR_F_INIT);
    }
    v = original(v);
    if (!v || !ty_is(v->ty, TY_NOMINAL) || v->ty->as.nominal.arg_count != 1 ||
        !dcl_is_known(cx, ty_decl(v->ty), DCL_K_ANY_SEQUENCE)) return false;
    const Ty *element = v->ty->as.nominal.args[0];
    const IrInst *init = v->def;
    const IrFunc *fn = library(init);
    if (!fn || fn->decl->kind != DCL_INIT || dcl_nominal(cx, fn->decl) != ty_decl(v->ty) ||
        fn->decl->image != ty_decl(v->ty)->image || fn->sig->param_count != 2 ||
        fn->sig->params[0].conv != IR_INDIRECT_IN || init->operand_count != 3 ||
        init->at.flags || !dcl_is_known(cx, ty_decl(element), DCL_K_INT)) return false;
    v = input(init, init->operands[1], IR_F_TRIVIAL);
    w->sized = v && dcl_is_known(cx, ty_decl(v->ty), DCL_K_RANGE);
    if (v && !w->sized && dcl_is_known(cx, ty_decl(v->ty), DCL_K_INDEXING_ITERATOR)) {
        const IrInst *make = producer(v, IR_F_TRIVIAL);
        if (!make || !ir_sequence_witness(m, make, DCL_K_SEQUENCE, IR_INDIRECT_IN)) return false;
        v = input(make, make->operands[2], IR_F_TRIVIAL);
    }
    DclList fields;
    if (!v || !ty_is(v->ty, TY_NOMINAL) || v->ty->as.nominal.arg_count != 1 ||
        v->ty->as.nominal.args[0] != element || !dcl_is_known(cx, ty_decl(v->ty), DCL_K_RANGE) ||
        !(ty_decl(v->ty)->flags & DCL_F_FROZEN) ||
        !dcl_fields(cx, ty_decl(v->ty), &fields) || fields.count != 2) return false;
    w->range = v;
    w->lower = fields.items[0];
    w->upper = fields.items[1];
    if (tl_field_type(cx, v->ty, w->lower, NULL) != element ||
        tl_field_type(cx, v->ty, w->upper, NULL) != element ||
        !dcl_fields(cx, ty_decl(element), &fields) || fields.count != 1) return false;
    w->integer = fields.items[0];
    return tl_field_type(cx, element, w->integer, NULL) == ty_builtin(cx, "Int64");
}

static bool window(IrModule *m, IrInst *call, Window *w) {
    if (call->at.flags || (call->operand_count != 3 && call->operand_count != 4)) return false;
    IrValue *source = call->operands[call->operand_count - 1];
    if ((!source->is_addr && source->own != IR_OWNED) || !ty_is(source->ty, TY_NOMINAL) ||
        ty_is_dependent(source->ty)) return false;
    OneCx *cx = m->cx;
    bool lazy = source->is_addr;
    if (!dcl_is_known(cx, ty_decl(source->ty), lazy ? DCL_K_LAZY_SEQUENCE : DCL_K_ANY_SEQUENCE))
        return false;
    const IrFunc *fn = library(call);
    if (!fn || fn->sig->param_count != 2 || fn->sig->result_count != 1 ||
        fn->sig->params[1].conv != (lazy ? IR_INDIRECT_IN : IR_IN_OWNED)) return false;
    const Dcl *d = fn->decl;
    if (dcl_is_known(cx, d, lazy ? DCL_K_SEQUENCE_DROP_FIRST : DCL_K_ANY_SEQUENCE_DROP_FIRST))
        w->kind = IR_WINDOW_DROP_FIRST;
    else if (dcl_is_known(cx, d, lazy ? DCL_K_SEQUENCE_DROP_LAST : DCL_K_ANY_SEQUENCE_DROP_LAST))
        w->kind = IR_WINDOW_DROP_LAST;
    else if (dcl_is_known(cx, d, lazy ? DCL_K_SEQUENCE_PREFIX : DCL_K_ANY_SEQUENCE_PREFIX))
        w->kind = IR_WINDOW_PREFIX;
    else if (dcl_is_known(cx, d, lazy ? DCL_K_SEQUENCE_SUFFIX : DCL_K_ANY_SEQUENCE_SUFFIX))
        w->kind = IR_WINDOW_SUFFIX;
    else return false;
    w->call = call;
    w->source = source;
    w->argument = call->operands[call->operand_count - 2];
    return !w->argument->is_addr && dcl_is_known(cx, ty_decl(w->argument->ty), DCL_K_INT) &&
           range_source(m, w, lazy);
}

/* A transferred temporary consists of its initializer, one consuming
 * read and deallocation. All three must stay in the same block. */
static bool temporary(const IrValue *v, const IrInst *read) {
    if (!v->def || v->def->op != IR_ALLOC_STACK_OP || v->def->operand_count ||
        v->def->block != read->block || v->uses != 3)
        return false;
    for (const IrInst *i = read->next; i; i = i->next)
        if (unary(i, IR_DEALLOC_STACK_OP, v)) return true;
    return false;
}

static bool iterator_input(IrModule *m, Window *w) {
    IrInst *make = w->call->next;
    for (; make && make->op != IR_APPLY_OP; make = make->next) {
        switch (make->op) {
        case IR_FUNCTION_REF_OP: case IR_WITNESS_METHOD_OP:
        case IR_ALLOC_STACK_OP: case IR_DEALLOC_STACK_OP: break;
        case IR_STORE_OP:
            if (w->store || make->at.flags != IR_F_INIT) return false;
            w->store = make;
            break;
        case IR_LOAD_OP:
            if (w->take || make->at.flags != IR_F_TAKE) return false;
            w->take = make;
            break;
        default: return false;
        }
    }
    if (!make || make->at.flags || (make->operand_count != 2 && make->operand_count != 3))
        return false;
    w->make = make;
    IrValue *v = make->operands[make->operand_count - 1];
    const IrInst *ref = make->operands[0]->def;
    if (ref && ref->op == IR_WITNESS_METHOD_OP) {
        if (!v->is_addr || ref->at.ty != v->ty || ref->at.conf_count != 1 ||
            !dcl_is_known(m->cx, ref->at.decl, DCL_K_MAKE_ITERATOR) ||
            !dcl_is_known(m->cx, ty_decl(v->ty), DCL_K_ARRAY)) return false;
    } else if (!ir_sequence_witness(m, make, DCL_K_SEQUENCE, v->is_addr ? IR_INDIRECT_IN : IR_IN_OWNED))
        return false;
    if (w->store) {
        if (!temporary(v, make) || w->store->operands[1] != v) return false;
        v = w->store->operands[0];
    }
    if (v->uses != 1 || v->is_addr || v->own != IR_OWNED) return false;
    if (!w->take) return v->def == w->call && w->call->result_count == 1;
    IrValue *slot = w->take->operands[0];
    return v->def == w->take && !w->call->result_count && w->call->operands[1] == slot &&
           temporary(slot, w->take);
}

/* The iterator can be a direct value, a stack slot, or a value taken
 * from an indirect result. It cannot be shared with another consumer. */
static bool iterator_uses(Window *w, IrValue *it) {
    IrInst *make = w->make;
    IrBlock *end = w->exit;
    if (end->first->op == IR_BR_OP) end = end->first->at.succs[0].block;
    w->release = end->first;
    if (it->is_addr)
        return !make->result_count && make->operand_count == 3 && make->operands[1] == it &&
               it->def && it->def->op == IR_ALLOC_STACK_OP && it->def->block == make->block &&
               it->uses == 4 && unary(w->release, IR_DESTROY_ADDR_OP, it) &&
               unary(w->release->next, IR_DEALLOC_STACK_OP, it);
    if (it->uses != 2 || it->own != IR_OWNED || !unary(w->release, IR_DESTROY_VALUE_OP, it)) return false;
    if (make->result_count == 1) return it->def == make;
    if (make->operand_count != 3 || make->result_count || !it->def || it->def != make->next ||
        it->def->op != IR_LOAD_OP || it->def->at.flags != IR_F_TAKE ||
        it->def->operands[0] != make->operands[1] || !temporary(make->operands[1], it->def)) return false;
    w->extract = it->def;
    return true;
}

static bool traversal(IrModule *m, IrLoopInfo *loops, Window *w) {
    IrBlock *pre = w->call->block;
    IrBlock *header = pre->last->at.succs[0].block;
    IrLoop *loop = ir_loop_of(loops, header);
    IrInst *test = header->last;
    if (!loop || loop->preheader != pre || loop->header != header || header->params.count ||
        !loop->is_single_entry || header->preds.count != loop->latches.count + 1 ||
        test->at.succ_count != 2 || test->operand_count != 1 ||
        test->at.cases[0].is_default || test->at.cases[1].is_default) return false;
    for (uint32_t j = 0; j < loop->latches.count; ++j)
        if (loop->latches.items[j]->last->op != IR_BR_OP) return false;
    w->loop = loop;
    unsigned some = test->at.succs[0].block->params.count ? 0 : 1;
    w->body = test->at.succs[some].block;
    w->exit = test->at.succs[1 - some].block;
    if (w->body->params.count != 1 || w->exit->params.count || !ir_loop_contains(loop, w->body) ||
        ir_loop_contains(loop, w->exit) ||
        w->body->params.items[0]->ty != w->range->ty->as.nominal.args[0]) return false;
    IrValue *option = test->operands[0];
    IrInst *load = option->def;
    if (!dcl_is_known(m->cx, ty_decl(option->ty), DCL_K_OPTIONAL) || option->uses != 1 ||
        !load || load->block != header || load->op != IR_LOAD_OP || load->at.flags != IR_F_TRIVIAL)
        return false;
    IrInst *next = load->prev;
    IrValue *out = load->operands[0];
    if (!next || next->op != IR_APPLY_OP || next->operand_count != 3 || next->result_count ||
        next->at.flags || next->operands[1] != out || !temporary(out, load) ||
        !unary(load->next, IR_DEALLOC_STACK_OP, out) || load->next->next != test)
        return false;
    IrValue *it = next->operands[2];
    w->next = next;
    if (!ir_sequence_witness(m, next, DCL_K_ITERATOR, it->is_addr ? IR_INDIRECT_INOUT : IR_IN_GUARANTEED) ||
        !iterator_input(m, w) || !iterator_uses(w, it)) return false;
    /* Scope references are not included in instruction use counts. */
    const IrFunc *f = pre->func;
    for (uint32_t k = 0; k < f->scopes.count; ++k) {
        const IrValue *v = f->scopes.items[k]->value;
        if (v && v->def && (v->def == w->call || v->def == w->take || v->def == w->make ||
                            v->def == w->extract || v->def == load)) return false;
    }
    return true;
}

/* Clamp using the unsigned distance. Even a valid half-open range can
 * have more elements than fit in a positive signed integer. */
IrValue *ir_sequence_limit(IrB *b, IrWindowKind kind, bool sized, IrValue *lo, IrValue *hi,
                           IrValue *n, IrBlock *ready) {
    const Ty *word = lo->ty, *bit = ty_builtin(b->m->cx, "Int1");
    IrValue *zero = irb_int(b, word, 0);
    IrValue *negative = irb_builtin(b, "cmp_slt_Int64", NULL, bit, (IrValue *[]){n, zero}, 2);
    irb_cond_fail(b, negative, "negative sequence length");
    IrValue *length = irb_builtin(b, "sub_Int64", NULL, word, (IrValue *[]){hi, lo}, 2);
    /* A nonempty suffix requests a capacity hint. Dropping zero from
     * the back copies the entire input. Both paths query a range's
     * count, which traps if its distance is unrepresentable. A fresh
     * iterator has no such count. */
    if (sized && (kind == IR_WINDOW_SUFFIX || kind == IR_WINDOW_DROP_LAST)) {
        const char *cmp = kind == IR_WINDOW_SUFFIX ? "cmp_ne_Int64" : "cmp_eq_Int64";
        IrValue *needs = irb_builtin(b, cmp, NULL, bit, (IrValue *[]){n, zero}, 2);
        IrValue *large = irb_builtin(b, "cmp_slt_Int64", NULL, bit, (IrValue *[]){length, zero}, 2);
        IrValue *overflow = irb_builtin(b, "and_Int1", NULL, bit, (IrValue *[]){needs, large}, 2);
        irb_cond_fail(b, overflow, "sequence count overflow");
    }
    IrValue *within = irb_builtin(b, "cmp_ult_Int64", NULL, bit, (IrValue *[]){n, length}, 2);
    bool front = kind == IR_WINDOW_DROP_FIRST || kind == IR_WINDOW_PREFIX;
    IrValue *cut = irb_builtin(b, front ? "add_Int64" : "sub_Int64", NULL, word,
                               (IrValue *[]){front ? lo : hi, n}, 2);
    IrSucc edges[] = {{ready, 1, 1}, {ready, 2, 1}};
    irb_inst(b, IR_COND_BR_OP, (IrValue *[]){within, cut, front ? hi : lo}, 3,
             &(IrAttrs){.succs = edges, .succ_count = 2}, NULL, 0);
    return irb_param(b, ready, word, false, IR_NONE);
}

static void rewrite(IrModule *m, IrFunc *f, Window *w) {
    const Ty *word = ty_builtin(m->cx, "Int64"), *bit = ty_builtin(m->cx, "Int1");
    IrB b = {.m = m, .f = f, .block = w->call->block, .loc = w->call->loc, .scope = w->call->scope};
    IrBlock *ready = irb_block(&b), *header = w->loop->header;
    ir_sequence_split(w->call, ready);
    IrValue *lo = irb_field(&b, irb_field(&b, w->range, w->lower), w->integer);
    IrValue *hi = irb_field(&b, irb_field(&b, w->range, w->upper), w->integer);
    IrValue *n = irb_field(&b, w->argument, w->integer);
    IrValue *bound = ir_sequence_limit(&b, w->kind, w->sized, lo, hi, n, ready);
    ir_insert_before(w->call, w->source->is_addr ? IR_DESTROY_ADDR_OP : IR_DESTROY_VALUE_OP,
                     &w->source, 1, NULL, NULL, 0);
    if (w->kind == IR_WINDOW_DROP_FIRST || w->kind == IR_WINDOW_SUFFIX) lo = bound;
    else hi = bound;

    ir_remove(header->last);
    ir_remove(w->next->next);
    ir_remove(w->next);
    ir_remove(w->release);
    if (w->extract) ir_remove(w->extract);
    ir_remove(w->make);
    if (w->store) ir_remove(w->store);
    if (w->take) ir_remove(w->take);
    ir_remove(w->call);

    ir_remove(ready->last);
    irb_at(&b, ready);
    irb_br(&b, header, &lo, 1);
    IrValue *i = irb_param(&b, header, word, false, IR_NONE);
    irb_at(&b, header);
    IrValue *more = irb_builtin(&b, "cmp_slt_Int64", NULL, bit, (IrValue *[]){i, hi}, 2);
    IrValue *item = irb_struct(&b, w->body->params.items[0]->ty, &i, 1);
    IrSucc branch[] = {{w->body, 1, 1}, {w->exit, 2, 0}};
    irb_inst(&b, IR_COND_BR_OP, (IrValue *[]){more, item}, 2,
             &(IrAttrs){.succs = branch, .succ_count = 2}, NULL, 0);
    for (uint32_t j = 0; j < w->loop->latches.count; ++j) {
        IrBlock *latch = w->loop->latches.items[j];
        ir_remove(latch->last);
        irb_at(&b, latch);
        IrValue *one = irb_int(&b, word, 1);
        IrValue *next = irb_builtin(&b, "add_Int64", NULL, word, (IrValue *[]){i, one}, 2);
        irb_br(&b, header, &next, 1);
    }
}

bool ir_sequence_windows(IrModule *m, IrFunc *f, Arena *arena) {
    if (!ir_opt_module_mode(m->cx) || m->cx->options->optimize != ONE_LEVEL_SPEED ||
        m->cx->options->debug_variables || f->generics || f->spec_origin || f->inlinable_ext ||
        f->template_helper || f->blocks.count < 3 || !f->sig || f->sig->async || f->sig->coro != IR_CORO_NONE)
        return false;
    uint32_t changed = 0, count = f->blocks.count;
    IrLoopInfo *loops = NULL;
    for (uint32_t k = 0; k < count && changed < 8; ++k) {
        IrBlock *pre = f->blocks.items[k];
        if (pre->last->op != IR_BR_OP || pre->last->at.succs[0].block->last->op != IR_SWITCH_ENUM_OP)
            continue;
        for (IrInst *call = pre->first; call; call = call->next) {
            if (call->op != IR_APPLY_OP) continue;
            Window w = {0};
            if (!window(m, call, &w)) continue;
            if (!loops) loops = ir_loop_build(f, NULL, arena);
            if (loops->has_irreducible_cycles || !traversal(m, loops, &w)) continue;
            rewrite(m, f, &w);
            ir_preds(f);
            loops = NULL;
            ++changed;
            break;
        }
    }
    return changed != 0;
}
