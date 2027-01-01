/*
 * Transfer a consuming collection copy to the array stored in a transparent
 * value wrapper. This optimizes the default witness itself, including calls
 * made by separately compiled consumers. It does not change whether a
 * collection offers contiguous storage to its clients.
 */
#include "ir_sequence.h"
#include "ir_opt.h"
#include "ir_opt_inlinable.h"
#include "tl.h"

#include <string.h>

typedef enum AccessKind { START, LIMIT, STEP, ELEMENT, UNAVAILABLE, ITERATOR } AccessKind;

typedef struct IrArrayAccess {
    const IrFunc *impl;
    const Dcl *field;
    AccessKind kind;
    struct IrArrayAccess *next;
} IrArrayAccess;

static bool integer(const IrValue *v, uint64_t n) {
    uint64_t value;
    return ir_opt_integer_literal(v, &value, NULL) && value == n;
}

/* Recognize the returned value and also account for every potential trap.
 * A unit increment cannot overflow before the end of a zero-based array. */
static bool unit_step(const IrBlock *bb, const IrInst *wrap) {
    const IrInst *add = wrap->operands[0]->def;
    if (!add) return false;
    bool checked = add->op == IR_TUPLE_EXTRACT_OP && add->at.index == 0;
    if (checked) add = add->operands[0]->def;
    if (!add || add->op != IR_BUILTIN_OP ||
        ir_find_builtin(add->at.text) != (checked ? IR_BI_SADD_O : IR_BI_ADD) ||
        !integer(add->operands[1], 1)) return false;
    const IrInst *read = add->operands[0]->def;
    if (!read || read->op != IR_STRUCT_EXTRACT_OP || read->operands[0] != bb->params.items[0])
        return false;
    for (const IrInst *i = bb->first; i != wrap; i = i->next) {
        if (i == read || i == add || i->op == IR_INTEGER_LITERAL_OP) continue;
        if (checked && i->op == IR_TUPLE_EXTRACT_OP && i->operands[0]->def == add) continue;
        if (checked && i->op == IR_COND_FAIL_OP) {
            const IrInst *flag = i->operands[0]->def;
            if (flag && flag->op == IR_TUPLE_EXTRACT_OP && flag->at.index == 1 &&
                flag->operands[0]->def == add) continue;
        }
        return false;
    }
    return true;
}

bool ir_array_count_semantics(OneCx *cx, const Dcl *property) {
    const StrView *texts = NULL;
    uint32_t n = 0;
    if (!dcl_semantics(cx, property, &texts, &n)) return false;
    for (uint32_t j = 0; j < n; ++j)
        if (sv_eq_cstr(texts[j], "array.get_count")) return true;
    return false;
}

/* Match a direct projection, not just a field with a compatible type.
 * Reject a shifted index, transformed result or any extra instruction. */
static bool getter(OneCx *cx, const IrBlock *bb, IrArrayAccess *a) {
    const IrInst *field = bb->first;
    const IrInst *ref = field->next;
    if (!bb->params.count || field->op != IR_STRUCT_EXTRACT_OP ||
        field->operands[0] != bb->params.items[bb->params.count - 1] ||
        !dcl_is_known(cx, ty_decl(field->results[0]->ty), DCL_K_ARRAY) ||
        !ref || ref->op != IR_FUNCTION_REF_OP) return false;
    const Dcl *d = ref->at.func->decl;
    if (!d || !d->image || d->kind != DCL_ACCESSOR || d->acc != DCL_GET ||
        !dcl_is_known(cx, dcl_nominal(cx, d), DCL_K_ARRAY) ||
        dcl_module_of(d) != dcl_module_of(ty_decl(field->results[0]->ty))) return false;
    a->field = field->at.decl;
    const IrInst *call = ref->next;
    const IrInst *ret = bb->last;
    if (d->parent->kind == DCL_VAR) {
        a->kind = LIMIT;
        return bb->params.count == 1 && call->op == IR_APPLY_OP && call->next == ret &&
               call->operand_count == 2 && call->operands[0]->def == ref && call->operands[1]->def == field &&
               ret->operands[0]->def == call && ir_array_count_semantics(cx, d->parent);
    }
    if (d->parent->kind != DCL_SUBSCRIPT || bb->params.count != 2 ||
        !dcl_is_known(cx, ty_decl(bb->params.items[0]->ty), DCL_K_INT) ||
        call->op != IR_ALLOC_STACK_OP) return false;
    const IrInst *slot = call;
    call = slot->next;
    if (call->op != IR_APPLY_OP || call->operand_count != 4 ||
        call->operands[0]->def != ref || call->operands[1]->def != slot ||
        call->operands[2] != bb->params.items[0] || call->operands[3]->def != field) return false;
    const IrInst *load = call->next;
    a->kind = ELEMENT;
    return load->op == IR_LOAD_OP && (load->at.flags & IR_F_TRIVIAL) &&
           load->operands[0]->def == slot && ret->operands[0]->def == load &&
           load->next->op == IR_DEALLOC_STACK_OP && load->next->operands[0]->def == slot &&
           load->next->next == ret;
}

/* An iterator can be forwarded without exposing the underlying array as
 * a collection. Require the exact projection and transfer, including the
 * returned iterator, so skipped elements and observable setup are excluded. */
static bool array_iterator(OneCx *cx, const IrBlock *bb, IrArrayAccess *a) {
    const IrInst *field = bb->first, *ref = field->next;
    if (bb->params.count != 1 || field->op != IR_STRUCT_EXTRACT_OP ||
        field->operands[0] != bb->params.items[0] ||
        !dcl_is_known(cx, ty_decl(field->results[0]->ty), DCL_K_ARRAY) ||
        !ref || ref->op != IR_FUNCTION_REF_OP || !ref->at.func || !ref->at.func->decl ||
        !ref->at.func->decl->image || !ref->at.func->symbol ||
        strcmp(ref->at.func->symbol, "$sSlss16IndexingIteratorVyxG0B0RtzrlE04makeB0ACyF"))
        return false;
    const IrInst *out = ref->next, *arg = out->next;
    if (out->op != IR_ALLOC_STACK_OP || arg->op != IR_ALLOC_STACK_OP) return false;
    const IrInst *copy = arg->next, *store = copy->next;
    if (copy->op != IR_COPY_VALUE_OP || copy->operands[0]->def != field ||
        store->op != IR_STORE_OP || !(store->at.flags & IR_F_INIT) ||
        store->operands[0]->def != copy || store->operands[1]->def != arg) return false;
    const IrInst *call = store->next;
    if (call->op != IR_APPLY_OP || call->operand_count != 3 || call->operands[0]->def != ref ||
        call->operands[1]->def != out || call->operands[2]->def != arg) return false;
    const IrInst *load = call->next;
    a->kind = ITERATOR;
    a->field = field->at.decl;
    return load->op == IR_LOAD_OP && load->operands[0]->def == out && (load->at.flags & IR_F_TAKE) &&
           load->next->op == IR_DEALLOC_STACK_OP && load->next->operands[0]->def == arg &&
           load->next->next->op == IR_DEALLOC_STACK_OP && load->next->next->operands[0]->def == out &&
           load->next->next->next == bb->last && bb->last->operands[0]->def == load;
}

/* Accessors can be lowered to pointer operations well before a late witness
 * thunk is requested. Keep the proven source-level access, module-locally. */
void ir_sequence_record_access(IrModule *m, IrFunc *f) {
    if (!ir_opt_module_mode(m->cx) || m->cx->options->optimize != ONE_LEVEL_SPEED ||
        m->cx->options->debug_variables || f->is_thunk || f->is_dynamic_replaceable ||
        f->spec_origin || !f->decl || f->decl->image || (f->decl->flags & (DCL_F_DYNAMIC | DCL_F_OBJC)) ||
        f->blocks.count != 1 || !f->sig ||
        f->sig->rep != IR_REP_METHOD || f->sig->async || f->sig->coro != IR_CORO_NONE ||
        f->sig->erased_iso || f->sig->caller_iso) return;
    const IrBlock *bb = f->blocks.items[0];
    if (!bb->first || bb->last->op != IR_RETURN_OP || !bb->params.count) return;
    const IrInst *first = bb->first, *wrap = bb->last->prev;
    OneCx *cx = m->cx;
    IrArrayAccess access = {.impl = f, .next = m->array_accesses};
    if (first->op == IR_INJECT_ENUM_ADDR_OP && first == wrap && !bb->last->operand_count &&
        first->operands[0] == bb->params.items[0] && ty_is(first->operands[0]->ty, TY_NOMINAL) &&
        dcl_is_known(cx, ty_decl(first->operands[0]->ty), DCL_K_OPTIONAL)) {
        access.kind = UNAVAILABLE;
    } else if (f->generics || f->sig->error || bb->last->operand_count != 1) {
        return;
    } else if (wrap && wrap->op == IR_STRUCT_OP && wrap->operand_count == 1 &&
               bb->last->operands[0]->def == wrap && dcl_is_known(cx, ty_decl(wrap->at.ty), DCL_K_INT)) {
        if (bb->params.count == 1 && first->next == wrap && first->op == IR_INTEGER_LITERAL_OP &&
            wrap->operands[0]->def == first && integer(wrap->operands[0], 0)) access.kind = START;
        else if (bb->params.count == 2 && dcl_is_known(cx, ty_decl(bb->params.items[0]->ty), DCL_K_INT) &&
                 unit_step(bb, wrap)) access.kind = STEP;
        else return;
    } else if (f->decl->kind == DCL_FUNC && sv_eq_cstr(f->decl->name, "makeIterator")) {
        if (!array_iterator(cx, bb, &access)) return;
    } else if (f->decl->kind != DCL_ACCESSOR || f->decl->acc != DCL_GET || !getter(cx, bb, &access)) {
        return;
    }
    m->array_accesses = ONE_NEW(cx->arena, IrArrayAccess);
    *m->array_accesses = access;
}

static const IrArrayAccess *access_for(IrModule *m, const Dcl *decl) {
    if (decl->kind == DCL_ACCESSOR && decl->acc == DCL_READ && (decl->flags & DCL_F_IMPLICIT))
        decl = dcl_accessor(m->cx, decl->parent, DCL_GET);
    for (const IrArrayAccess *p = m->array_accesses; p; p = p->next)
        if (p->impl->decl == decl && !p->impl->refused) return p;
    return NULL;
}

/* Resolve the actual witnesses, including extensions. Custom iterators,
 * counts, distances, bulk copies and observable storage hooks must survive.
 * An explicitly unavailable storage hook does not implement a bulk copy. */
static bool forwarding(IrModule *m, const Dcl *type, const Dcl *field, const Dcl *target,
                       const Dcl **requirement) {
    OneCx *cx = m->cx;
    unsigned seen = 0;
    bool sequence = dcl_is_known(cx, dcl_nominal(cx, target), DCL_K_SEQUENCE);
    *requirement = NULL;
    for (unsigned k = 0; k < (sequence ? 1u : 2u); ++k) {
        const Dcl *proto = dcl_known(cx, k ? DCL_K_COLLECTION : DCL_K_SEQUENCE);
        const DclConf *conf = NULL;
        const DclReq *reqs = NULL;
        uint32_t count;
        if (!proto || !dcl_find_conformance(cx, type, proto, &conf) || !conf || conf->conditional ||
            conf->sig || conf->preconcurrency || conf->unavailable || conf->iso.kind != DCL_ISO_NONE ||
            !dcl_requirements(cx, proto, &reqs, &count)) return false;
        for (uint32_t n = 0; n < count; ++n) {
            if (reqs[n].kind != DCL_REQ_FUNC) continue;
            const Dcl *r = reqs[n].decl;
            DclWitness w = {0};
            if (!r || !dcl_witness(cx, conf, r, &w) || !w.decl) return false;
            if (w.is_default) {
                if (!w.decl->image || dcl_module_of(w.decl) != dcl_module_of(proto)) return false;
                if (sequence && dcl_nominal(cx, w.decl) != proto) return false;
                if (!k && w.decl == target) *requirement = r;
                continue;
            }
            const IrArrayAccess *a = access_for(m, w.decl);
            if (!a || (a->field && a->field != field)) return false;
            if (sequence && a->kind == ITERATOR && sv_eq_cstr(r->name, "makeIterator")) {
                seen |= 1u << ITERATOR;
                continue;
            }
            if (!k && a->kind == UNAVAILABLE) continue;
            if (!k || a->kind == UNAVAILABLE || a->kind == ITERATOR) return false;
            if (a->kind == START || a->kind == LIMIT) {
                if (r->kind != DCL_ACCESSOR || r->parent->kind != DCL_VAR ||
                    !sv_eq_cstr(r->parent->name, a->kind == START ? "startIndex" : "endIndex")) return false;
            } else if (a->kind == STEP) {
                const DclParam *params = NULL;
                uint32_t pc;
                if (r->kind != DCL_FUNC || !dcl_params(cx, r, &params, &pc) || pc != 1 ||
                    !sv_eq_cstr(params[0].label, "after")) return false;
            } else if (r->kind != DCL_ACCESSOR || r->parent->kind != DCL_SUBSCRIPT) return false;
            if (seen & (1u << a->kind)) return false;
            seen |= 1u << a->kind;
        }
    }
    if (sequence) return *requirement && sv_eq_cstr((*requirement)->name, "_copyToContiguousArray") &&
                         seen == (1u << ITERATOR);
    return *requirement && seen == ((1u << START) | (1u << LIMIT) | (1u << STEP) | (1u << ELEMENT));
}

static bool forward_copy(IrModule *m, IrFunc *f, uint32_t mark) {
    if (!m->array_accesses || !f->is_thunk || f->generics || f->blocks.count != 1 ||
        !f->sig || f->sig->rep != IR_REP_WITNESS || f->sig->param_count != 1 ||
        f->sig->params[0].conv != IR_INDIRECT_IN || f->sig->result_count != 1 ||
        f->sig->results[0].conv != IR_OUT_OWNED) return false;
    IrBlock *bb = f->blocks.items[0];
    if (bb->params.count != 1 || bb->first->op != IR_FUNCTION_REF_OP) return false;
    IrInst *call = bb->first->next;
    IrValue *self = bb->params.items[0];
    const IrFunc *callee = bb->first->at.func;
    const Substs *s = call->at.subs;
    OneCx *cx = m->cx;
    if (call->op != IR_APPLY_OP || call->operand_count != 2 || call->operands[0]->def != bb->first ||
        call->operands[1] != self || call->result_count != 1 || !s || !s->sig ||
        s->sig->param_count != 1 || s->types[0] != self->ty || !callee->decl || !callee->decl->image ||
        (!dcl_is_known(cx, dcl_nominal(cx, callee->decl), DCL_K_COLLECTION) &&
         !dcl_is_known(cx, dcl_nominal(cx, callee->decl), DCL_K_SEQUENCE)) ||
        !callee->sig || callee->sig->param_count != 1 || callee->sig->params[0].conv != IR_INDIRECT_IN ||
        !ty_is(self->ty, TY_NOMINAL) || self->ty->as.nominal.arg_count) return false;
    const Dcl *type = ty_decl(self->ty);
    DclList fields;
    if (type->kind != DCL_STRUCT || type->image || (type->flags & (DCL_F_RESILIENT | DCL_F_NONCOPYABLE)) ||
        !dcl_fields(cx, type, &fields) || fields.count != 1) return false;
    const Dcl *field = fields.items[0];
    const Ty *array = ty_of_member(cx, self->ty, field, NULL);
    const Dcl *req = NULL;
    if (!dcl_is_known(cx, ty_decl(array), DCL_K_ARRAY) || !forwarding(m, type, field, callee->decl, &req))
        return false;
    const IrSig *method = tl_sig_of(cx, (TlFuncRef){.decl = req, .entry = TL_ENTRY_SELF});
    if (!method || method->rep != IR_REP_WITNESS || !method->generics ||
        method->generics->param_count != 1 || method->generics->conf_count != 1) return false;
    const Substs *subs = ty_substs(cx, method->generics, &array, NULL);
    const IrSig *sig = subs ? ir_sig_subst(cx, method, subs, NULL) : NULL;
    if (!sig || sig->result_count != 1 || sig->results[0].ty != call->results[0]->ty ||
        sig->results[0].conv != IR_OUT_OWNED || sig->param_count != 1 ||
        sig->params[0].ty != array || sig->params[0].conv != IR_INDIRECT_IN ||
        subs->confs[0]->proto != req->parent || !one_clean_since(cx, mark)) return false;

    /* The method consumes the entire wrapper. Its only field transfers
     * directly to the array's own witness, which can share native storage. */
    IrInst *project = ir_insert_before(call, IR_STRUCT_ELEMENT_ADDR_OP, &self, 1,
                                       &(IrAttrs){.decl = field}, NULL, 0);
    IrAttrs at = {.decl = req, .ty = array, .sig = method, .confs = subs->confs, .conf_count = 1};
    IrInst *witness = ir_insert_before(call, IR_WITNESS_METHOD_OP, NULL, 0, &at, NULL, 0);
    --call->operands[0]->uses;
    call->operands[0] = witness->results[0];
    ++call->operands[0]->uses;
    --self->uses;
    call->operands[1] = project->results[0];
    ++call->operands[1]->uses;
    call->at.subs = subs;
    return true;
}

bool ir_sequence_forward_copy(IrModule *m, IrFunc *f) {
    const uint32_t mark = one_mark(m->cx);
    if (forward_copy(m, f, mark)) return true;
    /* Failure to resolve a speculative witness leaves the call intact. */
    m->cx->refusals.count = mark;
    return false;
}
