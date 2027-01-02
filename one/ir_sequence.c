/*
 * Reuse a scalar query on an immutable sequence across loop iterations.
 * Analyze the library body while it still has protocol requirements and the
 * caller still has the concrete array substitutions. After specialization
 * these turn into nested loops, opaque storage calls and reference traffic.
 */
#include "ir_sequence.h"
#include "ir_loop.h"
#include "ir_opt.h"
#include "ir_opt_inlinable.h"
#include "ir_specialize.h"
#include "tl.h"

static bool value_element(OneCx *cx, const Ty *ty) {
    if (!ty_is(ty, TY_NOMINAL) || ty->as.nominal.arg_count) return false;
    const Dcl *d = ty_decl(ty);
    if (!d || !d->image) return false;
    static const DclKnown values[] = {
        DCL_K_INT, DCL_K_UINT, DCL_K_INT8, DCL_K_UINT8, DCL_K_INT16, DCL_K_UINT16,
        DCL_K_INT32, DCL_K_UINT32, DCL_K_INT64, DCL_K_UINT64, DCL_K_BOOL,
        DCL_K_STRING, DCL_K_SUBSTRING, DCL_K_CHARACTER
    };
    for (uint32_t i = 0; i < sizeof(values) / sizeof(*values); ++i)
        if (dcl_is_known(cx, d, values[i])) return true;
    return false;
}

static bool array_value(OneCx *cx, const Ty *ty) {
    return ty_is(ty, TY_NOMINAL) && ty->as.nominal.arg_count == 1 &&
           dcl_is_known(cx, ty_decl(ty), DCL_K_ARRAY) && value_element(cx, ty->as.nominal.args[0]);
}

bool ir_sequence_scalar_step(const IrInst *i) {
    switch (i->op) {
    case IR_INTEGER_LITERAL_OP: case IR_STRUCT_OP: case IR_STRUCT_EXTRACT_OP:
    case IR_TUPLE_OP: case IR_TUPLE_EXTRACT_OP: case IR_COND_FAIL_OP:
    case IR_BR_OP: case IR_COND_BR_OP: case IR_RETURN_OP:
        return true;
    case IR_BUILTIN_OP:
        switch (ir_find_builtin(i->at.text)) {
        case IR_BI_ADD: case IR_BI_SUB: case IR_BI_MUL:
        case IR_BI_SADD_O: case IR_BI_UADD_O: case IR_BI_SSUB_O:
        case IR_BI_USUB_O: case IR_BI_SMUL_O: case IR_BI_UMUL_O:
        case IR_BI_AND: case IR_BI_OR: case IR_BI_XOR: case IR_BI_CMP:
        case IR_BI_SHL: case IR_BI_ASHR: case IR_BI_LSHR:
        case IR_BI_TRUNC: case IR_BI_SEXT: case IR_BI_ZEXT:
            return true;
        default: return false;
        }
    default: return false;
    }
}

/* A noncapturing function can still read globals or call user code. Only
 * allow arithmetic on the arguments themselves, including direct reads of
 * elements passed by address. Checked arithmetic stays at the first use. */
static bool predicate(const IrValue *v) {
    const IrInst *cast = v->def;
    if (!cast || cast->op != IR_THIN_TO_THICK_OP) return false;
    const IrInst *ref = cast->operands[0]->def;
    if (!ref || ref->op != IR_FUNCTION_REF_OP) return false;
    const IrFunc *f = ref->at.func;
    if (!f || f->is_dynamic_replaceable || f->refused || !f->blocks.count ||
        f->generics || !f->sig || f->sig->async || f->sig->caller_iso || f->sig->erased_iso) return false;
    for (uint32_t k = 0; k < f->blocks.count; ++k) {
        for (IrInst *i = f->blocks.items[k]->first; i; i = i->next) {
            if (ir_sequence_scalar_step(i)) continue;
            if (i->op != IR_LOAD_OP || !(i->at.flags & IR_F_TRIVIAL)) return false;
            const IrValue *addr = i->operands[0];
            if (addr->def || addr->block != f->blocks.items[0]) return false;
        }
    }
    return true;
}

/* The only possible inputs are value arrays and proven predicates. Follow
 * forwarding wrappers and transparent helpers, failing closed on missing
 * bodies, other witnesses, captures, or effects outside local temporaries. */
static bool query_body(OneCx *cx, const IrFunc *f, unsigned depth, unsigned *budget) {
    if (!depth || !f || f->refused || f->is_dynamic_replaceable || !f->blocks.count ||
        !f->decl || !f->decl->image || !f->sig || f->sig->async || f->sig->coro != IR_CORO_NONE ||
        f->sig->caller_iso || f->sig->erased_iso ||
        dcl_module_of(f->decl) != dcl_module_of(dcl_known(cx, DCL_K_SEQUENCE))) return false;
    for (uint32_t k = 0; k < f->blocks.count; ++k) {
        for (const IrInst *i = f->blocks.items[k]->first; i; i = i->next) {
            if (!*budget) return false;
            --*budget;
            if (ir_sequence_scalar_step(i)) continue;
            switch (i->op) {
            case IR_ALLOC_STACK_OP: case IR_DEALLOC_STACK_OP:
            case IR_LOAD_OP: case IR_STORE_OP: case IR_COPY_ADDR_OP:
            case IR_DESTROY_ADDR_OP: case IR_DESTROY_VALUE_OP:
            case IR_BEGIN_ACCESS_OP: case IR_END_ACCESS_OP:
            case IR_TAKE_ENUM_DATA_ADDR_OP: case IR_SWITCH_ENUM_ADDR_OP:
            case IR_SWITCH_ENUM_OP: case IR_ENUM_OP: case IR_METATYPE_OP:
            case IR_CONVERT_ESCAPE_OP:
            case IR_THROW_OP: case IR_UNREACHABLE_OP:
                break;
            case IR_FUNCTION_REF_OP:
                if (!query_body(cx, i->at.func, depth - 1, budget)) return false;
                break;
            case IR_WITNESS_METHOD_OP: {
                if (!ty_is(i->at.ty, TY_PARAM) && !ty_is(i->at.ty, TY_ASSOC)) return false;
                const Dcl *p = i->at.decl->parent;
                if (!dcl_is_known(cx, p, DCL_K_SEQUENCE) && !dcl_is_known(cx, p, DCL_K_ITERATOR) &&
                    !dcl_is_known(cx, p, DCL_K_COMPARABLE) && !dcl_is_known(cx, p, DCL_K_EQUATABLE))
                    return false;
                break;
            }
            case IR_PARTIAL_APPLY_OP:
                if (!i->operands[0]->def || i->operands[0]->def->op != IR_WITNESS_METHOD_OP ||
                    i->operand_count != 2 || !ty_is(i->operands[1]->ty, TY_METATYPE)) return false;
                break;
            case IR_TRY_APPLY_OP: case IR_APPLY_OP: {
                const IrValue *callee = i->operands[0];
                if (!callee->def) {
                    if (callee->block != f->blocks.items[0]) return false;
                } else if (callee->def->op != IR_FUNCTION_REF_OP &&
                           callee->def->op != IR_WITNESS_METHOD_OP) return false;
                break;
            }
            default: return false;
            }
        }
    }
    return true;
}

static bool query(OneCx *cx, const IrInst *call) {
    const Substs *subs = call->at.subs;
    if (!subs || !subs->sig || !subs->sig->param_count || call->result_count != 1 ||
        call->results[0]->is_addr || call->results[0]->own != IR_NONE ||
        !call->results[0]->uses || (call->at.flags & IR_F_AWAIT)) return false;
    const IrInst *ref = call->operands[0]->def;
    if (!ref || ref->op != IR_FUNCTION_REF_OP || !ref->at.func->decl ||
        !ref->at.func->decl->image || !array_value(cx, subs->types[0])) return false;
    const IrFunc *target = ref->at.func;
    const Dcl *result = ty_decl(call->results[0]->ty);
    if ((!dcl_is_known(cx, result, DCL_K_BOOL) && !dcl_is_known(cx, result, DCL_K_INT)) ||
        !dcl_is_known(cx, dcl_nominal(cx, target->decl), DCL_K_SEQUENCE)) return false;
    for (uint32_t j = 1; j < subs->sig->param_count; ++j)
        if (!array_value(cx, subs->types[j]) && !dcl_is_known(cx, ty_decl(subs->types[j]), DCL_K_NEVER))
            return false;
    for (uint32_t j = 1; j < call->operand_count; ++j) {
        const IrValue *arg = call->operands[j];
        if (arg->is_addr) {
            if (!arg->def || (arg->def->op != IR_ALLOC_STACK_OP && arg->def->op != IR_STORE_BORROW_OP) ||
                (!array_value(cx, arg->ty) && !dcl_is_known(cx, ty_decl(arg->ty), DCL_K_NEVER)))
                return false;
        } else if (!predicate(arg)) return false;
    }
    unsigned budget = 384;
    return query_body(cx, target, 5, &budget);
}

/* A local let may go through a once initializer. The first query still
 * executes that access in place. Subsequent accesses can only return the
 * same storage. Exclude external addressors and the initialization itself. */
static bool query_global(IrOp op) {
    return op == IR_GLOBAL_ADDR_OP || op == IR_GLOBAL_INIT_ADDR_OP;
}

static bool stable_global(const IrInst *i) {
    const IrGlobal *g = i->at.global;
    if (!g || !g->is_let || g->is_tls) return false;
    if (i->op == IR_GLOBAL_ADDR_OP) return true;
    const IrFunc *f = i->block->func;
    return !g->is_declaration && g->token && g->init_once && g->addressor &&
           g->init_once != f && !g->init_once->is_declaration && !g->init_once->is_dynamic_replaceable &&
           g->addressor != f && !g->addressor->is_declaration && !g->addressor->is_dynamic_replaceable;
}

/* Include argument copies, indirect inputs, and their cleanups. All values
 * but the scalar result must be local to this region. In particular, never
 * skip consumption of an owned value or a destroy of an unrelated slot. */
static bool setup(IrOp op) {
    return op == IR_FUNCTION_REF_OP || op == IR_THIN_TO_THICK_OP ||
           query_global(op) || op == IR_LOAD_OP || op == IR_COPY_VALUE_OP ||
           op == IR_ALLOC_STACK_OP || op == IR_STORE_OP || op == IR_STORE_BORROW_OP;
}

static bool region(OneCx *cx, IrLoop *loop, IrInst *call, IrInst **start, IrInst **after) {
    IrInst *first = call, *end = call->next;
    unsigned count = 0;
    while (first->prev && setup(first->prev->op)) {
        if (++count > 32) return false;
        first = first->prev;
    }
    while (end && (end->op == IR_DESTROY_ADDR_OP || end->op == IR_DEALLOC_STACK_OP ||
                   end->op == IR_END_BORROW_OP)) {
        if (++count > 48) return false;
        end = end->next;
    }
    if (!end || first == call) return false;
    for (IrInst *i = first; i != end; i = i->next) {
        if (query_global(i->op) && !stable_global(i)) return false;
        if (i->op == IR_LOAD_OP && (!(i->at.flags & IR_F_COPY) || !i->operands[0]->def ||
            !query_global(i->operands[0]->def->op) || !array_value(cx, i->results[0]->ty))) return false;
        if (i->op == IR_STORE_OP && (!(i->at.flags & IR_F_INIT) || !i->operands[1]->def ||
            i->operands[1]->def->op != IR_ALLOC_STACK_OP)) return false;
        if (i->op == IR_COPY_VALUE_OP && !array_value(cx, i->results[0]->ty)) return false;
        /* A guaranteed array may be lent to an indirect parameter. Only
         * the source can live outside the region, never the borrow itself. */
        if (i->op == IR_STORE_BORROW_OP && (i->operands[0]->own != IR_GUARANTEED ||
            !array_value(cx, i->operands[0]->ty) || !i->operands[1]->def ||
            i->operands[1]->def->op != IR_ALLOC_STACK_OP)) return false;
        for (uint32_t j = 0; j < i->operand_count; ++j) {
            IrValue *v = i->operands[j];
            if (j == 0 && (i->op == IR_COPY_VALUE_OP || i->op == IR_STORE_BORROW_OP) &&
                ir_loop_is_invariant_val(loop, v)) continue;
            if (!v->def || v->def->block != first->block) return false;
            IrInst *p = first;
            while (p != i && p != v->def) p = p->next;
            if (p == i) return false;
        }
        if (i == call) continue;
        for (uint32_t j = 0; j < i->result_count; ++j) {
            IrValue *v = i->results[j];
            uint32_t uses = 0;
            for (IrInst *p = i->next; p != end; p = p->next)
                for (uint32_t n = 0; n < p->operand_count; ++n) uses += p->operands[n] == v;
            if (uses != v->uses) return false;
        }
    }
    *start = first;
    *after = end;
    return true;
}

void ir_sequence_split(IrInst *first, IrBlock *tail) {
    IrBlock *head = first->block;
    tail->first = first;
    tail->last = head->last;
    head->last = first->prev;
    if (first->prev) first->prev->next = NULL;
    else head->first = NULL;
    first->prev = NULL;
    ir_opt_set_tail_block(first, tail);
}

/* Keep the first evaluation at its original point. This avoids speculating
 * work or traps on a zero-trip loop or across the iterator's first step.
 * The call dominates the latch, so each backedge carries a valid result. */
static void reuse(IrFunc *f, Arena *a, IrLoop *loop, IrInst *call, IrInst *first, IrInst *end) {
    IrB b = {.m = f->module, .f = f, .loc = call->loc, .scope = call->scope};
    OneCx *cx = b.m->cx;
    IrBlock *header = loop->header, *head = first->block;
    IrBlock *work = irb_block(&b), *hit = irb_block(&b), *join = irb_block(&b);
    IrBlock *latch = ir_loop_single_latch(loop);
    const Ty *bit = ty_builtin(cx, "Int1"), *ty = call->results[0]->ty;
    IrValue *ready = irb_param(&b, header, bit, false, IR_NONE);
    IrValue *saved = irb_param(&b, header, ty, false, IR_NONE);
    IrValue *result = irb_param(&b, join, ty, false, IR_NONE);
    IrValue **by = ONE_NEW_N(a, IrValue *, f->value_count);
    by[call->results[0]->id] = result;
    ir_replace_uses(f, by);
    ir_sequence_split(end, join);
    ir_sequence_split(first, work);
    if (latch == head) latch = join;

    irb_at(&b, head);
    irb_cond_br(&b, ready, hit, work);
    irb_at(&b, hit);
    irb_br(&b, join, &saved, 1);
    irb_at(&b, work);
    irb_br(&b, join, call->results, 1);

    ir_remove(loop->preheader->last);
    irb_at(&b, loop->preheader);
    IrValue *zero = irb_int(&b, bit, 0);
    IrValue *initial = dcl_is_known(cx, ty_decl(ty), DCL_K_BOOL) ? zero : irb_int(&b, ty_builtin(cx, "Int64"), 0);
    IrValue *empty = irb_struct(&b, ty, &initial, 1);
    irb_br(&b, header, (IrValue *[]){zero, empty}, 2);
    ir_remove(latch->last);
    irb_at(&b, latch);
    IrValue *one = irb_int(&b, bit, 1);
    irb_br(&b, header, (IrValue *[]){one, result}, 2);
    ir_preds(f);
}

bool ir_sequence_reuse(IrModule *m, IrFunc *f, Arena *arena) {
    if (!ir_opt_module_mode(m->cx) || m->cx->options->optimize != ONE_LEVEL_SPEED ||
        m->cx->options->debug_variables || f->generics || f->spec_origin || f->inlinable_ext ||
        f->template_helper || f->blocks.count < 3 || !f->sig || f->sig->async || f->sig->coro != IR_CORO_NONE)
        return false;
    IrLoopInfo *info = NULL;
    for (uint32_t k = 0; k < f->blocks.count; ++k) {
        IrBlock *bb = f->blocks.items[k];
        for (IrInst *i = bb->first; i; i = i->next) {
            if (i->op != IR_APPLY_OP) continue;
            const IrInst *ref = i->operands[0]->def;
            bool fold = !i->result_count && i->operand_count == 5 && ref && ref->op == IR_FUNCTION_REF_OP &&
                        dcl_is_known(m->cx, ref->at.func->decl, DCL_K_SEQUENCE_REDUCE);
            if (!fold && !query(m->cx, i)) continue;
            if (!info) info = ir_loop_build(f, NULL, arena);
            if (info->has_irreducible_cycles) return false;
            IrLoop *loop = ir_loop_of(info, bb);
            if (!loop || !loop->is_single_entry || !loop->preheader || loop->header == bb ||
                loop->header->params.count || loop->header->preds.count != 2 ||
                loop->preheader->last->op != IR_BR_OP) continue;
            IrBlock *latch = ir_loop_single_latch(loop);
            if (!latch || latch->last->op != IR_BR_OP || !ir_dom_dominates(info->dom, bb, latch)) continue;
            IrInst *first, *end;
            if (fold) {
                if (!ir_sequence_reduce_region(m->cx, loop, i, &first, &end)) continue;
            } else if (!region(m->cx, loop, i, &first, &end)) continue;
            reuse(f, arena, loop, fold ? i->next : i, first, end);
            return true;
        }
    }
    return false;
}

/*
 * A position returned by a full traversal of a collection's indices
 * already has an ordinal. Keep that ordinal on the loop header when
 * computing distances between positions from the same immutable value.
 */
typedef struct IndexWalk {
    IrValue *index, *base, *position;
    IrLoop *loop;
    IrInst *increment;
} IndexWalk;

typedef struct IndexDistance {
    IrInst *call, *first, *last;
    IndexWalk *from, *to;
} IndexDistance;

static bool operand(const IrInst *i, IrOp op, const IrValue *v) {
    return i && i->op == op && i->operand_count == 1 && i->operands[0] == v;
}

static bool wraps(const Ty *ty, const Ty *element) {
    return ty_is(ty, TY_NOMINAL) && ty->as.nominal.arg_count == 1 && ty->as.nominal.args[0] == element;
}

/* Restrict the proof to frozen library views over native arrays of
 * scalars. Do not assume a user conformance, a lazy callback or a
 * reference-backed collection has unobservable distance operations. */
static bool immutable_base(OneCx *cx, const Ty *ty, const Dcl *protocol) {
    if (!ty_known(ty) || ty_is_dependent(ty) || !ty_is(ty, TY_NOMINAL)) return false;
    const Dcl *d = ty_decl(ty);
    DclList fields;
    if (!d || d->image != protocol->image || dcl_module_of(d) != dcl_module_of(protocol) ||
        d->kind != DCL_STRUCT || !(d->flags & DCL_F_FROZEN) || ty->as.nominal.arg_count != 1 ||
        !dcl_fields(cx, d, &fields) || fields.count != 1 ||
        tl_field_type(cx, ty, fields.items[0], NULL) != ty->as.nominal.args[0]) return false;
    const Ty *base = ty->as.nominal.args[0];
    if (!ty_is(base, TY_NOMINAL) || !dcl_is_known(cx, ty_decl(base), DCL_K_ARRAY)) return false;
    while (ty_is(base, TY_NOMINAL) && dcl_is_known(cx, ty_decl(base), DCL_K_ARRAY)) {
        if (base->as.nominal.arg_count != 1) return false;
        base = base->as.nominal.args[0];
    }
    if (!value_element(cx, base)) return false;
    TlClass scalar = tl_class(cx, base, NULL);
    const Conf *conf = NULL;
    const Dcl *bidirectional = dcl_known(cx, DCL_K_BIDIRECTIONAL_COLLECTION);
    return scalar.known && scalar.trivial && bidirectional &&
           ty_conforms(cx, ty, bidirectional, NULL, &conf) == TY_YES && conf &&
           conf->kind == CONF_CONCRETE && conf->stated && !conf->stated->retroactive &&
           conf->stated->where && conf->stated->where->image == protocol->image;
}

/* Resolve the actual entry, including a protocol extension selected by
 * the library. A same-typed overload is insufficient. The two relevant
 * Collection requirements are distinguished by their signatures.
 * One is a getter producing a view over Self. The other has type
 * (Index, Index) -> Int with Index distinct from Int. */
bool ir_sequence_witness(IrModule *m, const IrInst *call, DclKnown proto, IrConv self) {
    const IrInst *ref = call->operands[0]->def;
    const IrFunc *fn = ref && ref->op == IR_FUNCTION_REF_OP ? ref->at.func : NULL;
    if (!fn || fn->refused || !fn->decl || !fn->decl->image || fn->is_dynamic_replaceable ||
        fn->context || !fn->sig || fn->sig->async || fn->sig->error || fn->sig->coro != IR_CORO_NONE ||
        !fn->sig->param_count || fn->sig->params[fn->sig->param_count - 1].conv != self) return false;
    const Ty *type = call->operands[call->operand_count - 1]->ty;
    const Dcl *p = dcl_known(m->cx, proto), *d = fn->decl;
    const Conf *conf = NULL;
    if (!p || d->image != p->image || dcl_module_of(d) != dcl_module_of(p) ||
        !ty_is(type, TY_NOMINAL) || !ty_decl(type) || ty_decl(type)->image != p->image ||
        ty_conforms(m->cx, type, p, NULL, &conf) != TY_YES || !conf || !conf->stated ||
        !conf->stated->where || conf->stated->where->image != p->image || conf->stated->retroactive)
        return false;
    DclWitness impl;
    if (proto != DCL_K_COLLECTION) {
        DclKnown req = proto == DCL_K_SEQUENCE ? DCL_K_MAKE_ITERATOR : DCL_K_NEXT;
        return ir_spec_witness(m, conf, dcl_known(m->cx, req), &impl) && impl.decl == d;
    }
    if (call->operand_count == 3 && (d->kind != DCL_ACCESSOR || d->acc != DCL_GET)) return false;
    const DclReq *entries = NULL;
    uint32_t count = 0;
    if (!dcl_requirements(m->cx, p, &entries, &count)) return false;
    for (uint32_t k = 0; k < count; ++k) {
        const Dcl *r = entries[k].decl;
        if (entries[k].kind != DCL_REQ_FUNC || !r || r->kind != d->kind || !sv_eq(r->name, d->name))
            continue;
        if (ir_spec_witness(m, conf, r, &impl) && impl.decl == d) return true;
    }
    return false;
}

/* Prove the iterator is freshly initialized in the preheader. Its only
 * other uses are a single next() in the header and final destruction. */
static bool full_walk(IrModule *m, IrLoopInfo *loops, IndexWalk *w) {
    IrValue *arg = w->index;
    IrBlock *body = arg->block;
    if (arg->def || arg->is_addr || arg->own != IR_NONE || body->params.count != 1 ||
        body->preds.count != 1) return false;
    IrBlock *header = body->preds.items[0];
    IrLoop *loop = ir_loop_of(loops, header);
    IrBlock *latch = loop ? ir_loop_single_latch(loop) : NULL;
    if (!loop || !latch || loop->header != header || header->params.count || header->preds.count != 2 ||
        !loop->is_single_entry || !loop->preheader || loop->preheader->last->op != IR_BR_OP ||
        latch->last->op != IR_BR_OP || !ir_dom_dominates(loops->dom, body, latch)) return false;
    IrInst *test = header->last;
    if (test->op != IR_SWITCH_ENUM_OP || test->at.succ_count != 2 || test->operand_count != 1)
        return false;
    IrValue *option = test->operands[0];
    IrInst *load = option->def;
    if (!wraps(option->ty, arg->ty) || !dcl_is_known(m->cx, ty_decl(option->ty), DCL_K_OPTIONAL) ||
        !load || load->op != IR_LOAD_OP || !(load->at.flags & IR_F_TRIVIAL) || load->block != header)
        return false;
    IrInst *next = load->prev;
    IrValue *out = load->operands[0];
    if (!next || next->op != IR_APPLY_OP || next->operand_count != 3 || next->result_count ||
        next->operands[1] != out || !out->def || out->def->op != IR_ALLOC_STACK_OP || out->uses != 3 ||
        !operand(load->next, IR_DEALLOC_STACK_OP, out) ||
        !ir_sequence_witness(m, next, DCL_K_ITERATOR, IR_INDIRECT_INOUT)) return false;
    IrValue *it = next->operands[2];
    IrBlock *pre = loop->preheader;
    if (!it->def || it->def->op != IR_ALLOC_STACK_OP || it->block != pre || it->uses != 4) return false;
    IrBlock *exit = test->at.succs[0].block == body ? test->at.succs[1].block : test->at.succs[0].block;
    if (exit->first->op == IR_BR_OP) exit = exit->first->at.succs[0].block;
    if (!operand(exit->first, IR_DESTROY_ADDR_OP, it) || !operand(exit->first->next, IR_DEALLOC_STACK_OP, it))
        return false;
    IrInst *make = pre->last->prev;
    if (!make || make->op != IR_DEALLOC_STACK_OP) return false;
    IrValue *input = make->operands[0];
    make = make->prev;
    if (!make || make->op != IR_APPLY_OP || make->operand_count != 3 || make->result_count ||
        make->operands[1] != it || make->operands[2] != input || !wraps(it->ty, input->ty) ||
        !ir_sequence_witness(m, make, DCL_K_SEQUENCE, IR_INDIRECT_IN)) return false;
    if (input->uses != 3 || !input->def || input->def->op != IR_ALLOC_STACK_OP || input->block != pre)
        return false;
    IrInst *store = input->def->next;
    if (!store || store->op != IR_STORE_OP || !(store->at.flags & IR_F_INIT) ||
        store->operands[1] != input) return false;
    IrInst *take = store->operands[0]->def;
    if (!take || take->op != IR_LOAD_OP || !(take->at.flags & IR_F_TAKE) || take->block != pre)
        return false;
    IrValue *indices = take->operands[0];
    IrInst *get = take->prev;
    if (!get || get->op != IR_APPLY_OP || get->result_count || get->operand_count != 3 ||
        get->operands[1] != indices || !wraps(input->ty, w->base->ty) || !indices->def ||
        indices->def->op != IR_ALLOC_STACK_OP || indices->block != pre || indices->uses != 3)
        return false;
    IrValue *self = get->operands[2];
    if (!self->def || self->def->op != IR_STORE_BORROW_OP || self->def->operands[0] != w->base ||
        !operand(take->next, IR_END_BORROW_OP, self) ||
        !operand(take->next->next, IR_DEALLOC_STACK_OP, self->def->operands[1]) ||
        !operand(take->next->next->next, IR_DEALLOC_STACK_OP, indices) ||
        !ir_sequence_witness(m, get, DCL_K_COLLECTION, IR_INDIRECT_IN_GUARANTEED)) return false;
    w->loop = loop;
    return true;
}

/* The fast path may bypass only the two trivial spills and one local
 * borrow that feed this call. Keep all argument evaluations in place. */
static bool distance_args(IrModule *m, IrFunc *f, IrInst *call, IndexDistance *d, IrValue **args) {
    if (call->op != IR_APPLY_OP || call->operand_count != 4 || call->result_count != 1 ||
        !dcl_is_known(m->cx, ty_decl(call->results[0]->ty), DCL_K_INT)) return false;
    IrValue *a = call->operands[1], *b = call->operands[2], *self = call->operands[3];
    if (a->ty != b->ty || !ty_is(a->ty, TY_NOMINAL) || a->ty == call->results[0]->ty ||
        !self->def || self->def->op != IR_STORE_BORROW_OP || self->def->next != call ||
        self->uses != 2) return false;
    IrValue *storage = self->def->operands[1], *base = self->def->operands[0];
    if (base->def || base->block != f->blocks.items[0] || base->own != IR_GUARANTEED ||
        !storage->def || storage->def->op != IR_ALLOC_STACK_OP || storage->uses != 2 ||
        storage->def->next != self->def) return false;
    IrInst *start = storage->def, *end = call->next;
    if (!operand(end, IR_END_BORROW_OP, self) || !operand(end->next, IR_DEALLOC_STACK_OP, storage))
        return false;
    end = end->next->next;
    for (unsigned k = 2; k; --k) {
        IrValue *slot = call->operands[k];
        if (!slot->def || slot->def->op != IR_ALLOC_STACK_OP || slot->uses != 3 ||
            !operand(end, IR_DEALLOC_STACK_OP, slot)) return false;
        IrInst *put = slot->def->next;
        if (!put || put->op != IR_STORE_OP || !(put->at.flags & IR_F_TRIVIAL) ||
            put->operands[1] != slot || put->next != start || put->operands[0]->def) return false;
        args[k - 1] = put->operands[0];
        start = slot->def;
        end = end->next;
    }
    const Dcl *protocol = dcl_known(m->cx, DCL_K_COLLECTION);
    DclList fields;
    const Ty *result = call->results[0]->ty;
    if (!dcl_fields(m->cx, ty_decl(result), &fields) || fields.count != 1 ||
        tl_field_type(m->cx, result, fields.items[0], NULL) != ty_builtin(m->cx, "Int64"))
        return false;
    if (!end || !protocol || !immutable_base(m->cx, base->ty, protocol) ||
        !ir_sequence_witness(m, call, DCL_K_COLLECTION, IR_INDIRECT_IN_GUARANTEED)) return false;
    const IrFunc *fn = call->operands[0]->def->at.func;
    if (fn->decl->kind != DCL_FUNC || fn->sig->param_count != 3 ||
        fn->sig->params[0].conv != IR_INDIRECT_IN_GUARANTEED ||
        fn->sig->params[1].conv != IR_INDIRECT_IN_GUARANTEED) return false;
    *d = (IndexDistance){.call = call, .first = start, .last = end->prev};
    args[2] = base;
    return true;
}

static IndexWalk *find_walk(IrModule *m, IrLoopInfo *loops, IrValue *index, IrValue *base,
                            IndexWalk *walks, uint32_t *count) {
    for (uint32_t k = 0; k < *count; ++k)
        if (walks[k].index == index) return walks[k].base == base ? &walks[k] : NULL;
    if (*count == 8) return NULL;
    IndexWalk *walk = &walks[*count];
    *walk = (IndexWalk){.index = index, .base = base};
    if (!full_walk(m, loops, walk)) return NULL;
    ++*count;
    return walk;
}

/* Logical lengths can exceed the signed range even with native storage.
 * Latch the sign bit on overflow, including across unsigned wraparound.
 * Such positions always take the original call with the actual indices. */
static void add_position(IrB *b, IndexWalk *w) {
    if (w->position) return;
    const Ty *word = ty_builtin(b->m->cx, "Int64");
    IrBlock *pre = w->loop->preheader, *header = w->loop->header;
    IrBlock *latch = ir_loop_single_latch(w->loop);
    IrValue *p = w->position = irb_param(b, header, word, false, IR_NONE);
    ir_remove(pre->last);
    irb_at(b, pre);
    IrValue *zero = irb_int(b, word, 0);
    irb_br(b, header, &zero, 1);
    ir_remove(latch->last);
    irb_at(b, latch);
    IrValue *one = irb_int(b, word, 1), *mask = irb_int(b, word, INT64_MIN);
    w->increment = one->def;
    IrValue *inc = irb_builtin(b, "add_Int64", NULL, word, (IrValue *[]){p, one}, 2);
    IrValue *high = irb_builtin(b, "and_Int64", NULL, word, (IrValue *[]){p, mask}, 2);
    IrValue *next = irb_builtin(b, "or_Int64", NULL, word, (IrValue *[]){inc, high}, 2);
    irb_br(b, header, &next, 1);
}

static void use_positions(IrB *b, IndexDistance *d, Arena *arena) {
    OneCx *cx = b->m->cx;
    const Ty *word = ty_builtin(cx, "Int64"), *ty = d->call->results[0]->ty;
    IrBlock *head = d->call->block;
    IrBlock *fast = irb_block(b), *slow = irb_block(b), *join = irb_block(b);
    IrValue *result = irb_param(b, join, ty, false, IR_NONE);
    IrValue **by = ONE_NEW_N(arena, IrValue *, b->f->value_count);
    by[d->call->results[0]->id] = result;
    ir_replace_uses(b->f, by);
    ir_sequence_split(d->last->next, join);
    ir_sequence_split(d->first, slow);
    irb_at(b, head);
    IrValue *from = d->from->position, *to = d->to->position;
    IrValue *bits = irb_builtin(b, "or_Int64", NULL, word, (IrValue *[]){from, to}, 2);
    IrValue *zero = irb_int(b, word, 0);
    IrValue *ok = irb_builtin(b, "cmp_sge_Int64", NULL, ty_builtin(cx, "Int1"),
                              (IrValue *[]){bits, zero}, 2);
    irb_cond_br(b, ok, fast, slow);
    irb_at(b, fast);
    IrValue *delta = irb_builtin(b, "sub_Int64", NULL, word, (IrValue *[]){to, from}, 2);
    IrValue *distance = irb_struct(b, ty, &delta, 1);
    irb_br(b, join, &distance, 1);
    irb_at(b, slow);
    irb_br(b, join, d->call->results, 1);
}

/* If a traversal finishes before its enclosing loop advances, the next
 * traversal of the same value has the same extent. Once measured, a
 * scalar loop using only positions can iterate without asking for each
 * index again. The first visit and overly large extents use the iterator. */
static const IndexDistance *distance_at(const IndexDistance *calls, uint32_t n, const IrInst *i) {
    for (uint32_t k = 0; k < n; ++k)
        if (calls[k].first == i) return &calls[k];
    return NULL;
}

static bool scalar_body_step(OneCx *cx, const IrInst *i) {
    if (i->operand_count > 4 || i->result_count > 1 || i->at.succ_count) return false;
    if (i->result_count && i->results[0]->own != IR_NONE) return false;
    switch (i->op) {
    case IR_BEGIN_ACCESS_OP: case IR_END_ACCESS_OP:
        return !ir_may_call(i);
    case IR_LOAD_OP: case IR_STORE_OP:
        return i->at.flags & IR_F_TRIVIAL;
    case IR_ALLOC_STACK_OP: {
        TlClass c = tl_class(cx, i->at.ty, NULL);
        return !i->operand_count && c.known && c.trivial && !c.address_only;
    }
    case IR_DEALLOC_STACK_OP:
        return i->operands[0]->block == i->block;
    case IR_WITNESS_METHOD_OP:
        /* Lowered arithmetic can leave its original method reference. */
        return !i->operand_count && i->result_count == 1 && !i->results[0]->uses;
    case IR_FUNCTION_REF_OP: case IR_METATYPE_OP:
        return true;
    default:
        return ir_sequence_scalar_step(i);
    }
}

/* Require a single scalar body without early exits or escaping values.
 * Do not copy an iterator step, callback, or a use of the index itself. */
static bool counted_body(OneCx *cx, const IndexWalk *inner, const IndexWalk *outer,
                         const IndexDistance *calls, uint32_t n) {
    IrBlock *header = inner->loop->header, *body = inner->index->block;
    IrInst *ref = header->first;
    IrValue *optional = header->last->operands[0];
    IrInst *next = optional->def->prev;
    if (optional->uses != 1 || ref != next->operands[0]->def || ref->results[0]->uses != 1 ||
        ref->next != next->operands[1]->def || ref->next->next != next ||
        optional->def->next->next != header->last) return false;

    uint32_t uses = 0, cost = 0;
    for (IrInst *i = body->first; i != inner->increment; i = i->next) {
        if (!i || ++cost > 96) return false;
        const IndexDistance *d = distance_at(calls, n, i);
        if (d) {
            if ((d->from != inner && d->from != outer) || (d->to != inner && d->to != outer)) return false;
            uses += (d->from == inner) + (d->to == inner);
            i = d->last;
        } else if (!scalar_body_step(cx, i)) return false;
    }
    if (!uses || uses != inner->index->uses) return false;
    /* No definition in the original body may be live on the other path.
     * Its bounded size keeps this local use count cheap. */
    for (IrInst *i = body->first; i != inner->increment; i = i->next) {
        for (uint32_t j = 0; j < i->result_count; ++j) {
            const IrValue *v = i->results[j];
            uint32_t local = 0;
            for (IrInst *p = i->next; p != inner->increment; p = p->next)
                for (uint32_t k = 0; k < p->operand_count; ++k) local += p->operands[k] == v;
            if (local != v->uses) return false;
        }
    }
    return true;
}

static void copy_counted_body(IrB *b, const IndexWalk *inner, IrValue *pos,
                              const IndexDistance *calls, uint32_t n, Arena *arena) {
    IrValue **map = ONE_NEW_N(arena, IrValue *, b->f->value_count);
    for (IrInst *i = inner->index->block->first; i != inner->increment; i = i->next) {
        if (i->op == IR_WITNESS_METHOD_OP) continue;
        b->loc = i->loc;
        const IndexDistance *d = distance_at(calls, n, i);
        if (d) {
            IrValue *from = d->from == inner ? pos : d->from->position;
            IrValue *to = d->to == inner ? pos : d->to->position;
            IrValue *delta = irb_builtin(b, "sub_Int64", NULL, pos->ty, (IrValue *[]){to, from}, 2);
            IrValue *result = d->call->results[0];
            map[result->id] = irb_struct(b, result->ty, &delta, 1);
            i = d->last;
            continue;
        }
        IrValue *ops[4];
        for (uint32_t k = 0; k < i->operand_count; ++k) {
            IrValue *input = i->operands[k];
            ops[k] = map[input->id] ? map[input->id] : input;
        }
        IrAttrs at = i->at;
        if (i->op == IR_ALLOC_STACK_OP) at.decl = NULL;
        const Ty *type = i->op == IR_BUILTIN_OP ? i->results[0]->ty : NULL;
        IrInst *clone = irb_inst(b, i->op, ops, i->operand_count, &at, type ? &type : NULL, type ? 1 : 0);
        if (i->result_count) map[i->results[0]->id] = clone->results[0];
    }
}

static void carry_extent(IrB *b, IrBlock *pred, IrValue *extent) {
    IrBlock *header = pred->last->at.succs[0].block;
    IrValue *position = pred->last->operands[0];
    ir_remove(pred->last);
    irb_at(b, pred);
    if (!extent) extent = irb_int(b, position->ty, -1);
    irb_br(b, header, (IrValue *[]){position, extent}, 2);
}

static bool reuse_extent(IrB b, IndexWalk *inner, IndexWalk *outer, const IndexDistance *calls,
                         uint32_t count, Arena *arena) {
    IrLoop *loop = inner->loop;
    if (loop->parent != outer->loop || loop->blocks.count != 2 || loop->exit_edges.count != 1 ||
        ir_loop_single_latch(loop) != inner->index->block || inner->base != outer->base) return false;
    IrBlock *exit = loop->exit_edges.items[0].to, *latch = ir_loop_single_latch(outer->loop);
    if (exit->preds.count != 1 || exit->params.count || exit->first->op != IR_BR_OP ||
        exit->first->at.succs[0].block != latch || latch->params.count || latch->preds.count != 1 ||
        !counted_body(b.m->cx, inner, outer, calls, count)) return false;

    const Ty *word = inner->position->ty, *bit = ty_builtin(b.m->cx, "Int1");
    IrValue *cached = irb_param(&b, outer->loop->header, word, false, IR_NONE);
    IrValue *length = irb_param(&b, latch, word, false, IR_NONE);
    carry_extent(&b, outer->loop->preheader, NULL);
    carry_extent(&b, latch, length);
    ir_remove(exit->last);
    irb_at(&b, exit);
    irb_br(&b, latch, &inner->position, 1);

    /* Keep the original iterator initialization and cleanup in both
     * paths. The only operation bypassed here is advancing the iterator. */
    IrBlock *pre = loop->preheader, *first = irb_block(&b), *repeat = irb_block(&b);
    IrBlock *check = irb_block(&b), *body = irb_block(&b), *done = irb_block(&b);
    IrValue *pos = irb_param(&b, check, word, false, IR_NONE);
    IrValue *zero = pre->last->operands[0];
    ir_remove(pre->last);
    irb_at(&b, pre);
    IrValue *have = irb_builtin(&b, "cmp_sge_Int64", NULL, bit, (IrValue *[]){cached, zero}, 2);
    irb_cond_br(&b, have, repeat, first);
    irb_at(&b, first);
    irb_br(&b, loop->header, &zero, 1);
    irb_at(&b, repeat);
    irb_br(&b, check, &zero, 1);
    irb_at(&b, check);
    IrValue *more = irb_builtin(&b, "cmp_slt_Int64", NULL, bit, (IrValue *[]){pos, cached}, 2);
    irb_cond_br(&b, more, body, done);
    irb_at(&b, body);
    copy_counted_body(&b, inner, pos, calls, count, arena);
    IrValue *one = irb_int(&b, word, 1);
    IrValue *next = irb_builtin(&b, "add_Int64", NULL, word, (IrValue *[]){pos, one}, 2);
    irb_br(&b, check, &next, 1);
    irb_at(&b, done);
    irb_br(&b, latch, &cached, 1);
    return true;
}

bool ir_sequence_distances(IrModule *m, IrFunc *f, Arena *arena) {
    if (!ir_opt_module_mode(m->cx) || m->cx->options->optimize != ONE_LEVEL_SPEED ||
        m->cx->options->debug_variables || f->generics || f->spec_origin || f->inlinable_ext ||
        f->template_helper || f->blocks.count < 3 || !f->sig || f->sig->async || f->sig->coro != IR_CORO_NONE)
        return false;
    IndexDistance calls[8];
    IndexWalk walks[8];
    uint32_t count = 0, walk_count = 0;
    IrLoopInfo *loops = NULL;
    for (uint32_t k = 0; k < f->blocks.count; ++k) {
        for (IrInst *i = f->blocks.items[k]->first; i; i = i->next) {
            IndexDistance *d = &calls[count];
            IrValue *args[3];
            if (!distance_args(m, f, i, d, args)) continue;
            if (!loops) loops = ir_loop_build(f, NULL, arena);
            if (loops->has_irreducible_cycles) return false;
            d->from = find_walk(m, loops, args[0], args[2], walks, &walk_count);
            d->to = find_walk(m, loops, args[1], args[2], walks, &walk_count);
            if (!d->from || !d->to || !ir_loop_contains(d->from->loop, i->block) ||
                !ir_loop_contains(d->to->loop, i->block)) continue;
            if (++count == 8) break;
        }
        if (count == 8) break;
    }
    if (!count) return false;
    IrB b = {.m = m, .f = f, .implicit = true};
    for (uint32_t k = 0; k < count; ++k) {
        add_position(&b, calls[k].from);
        add_position(&b, calls[k].to);
    }
    /* Bound code growth to one additional scalar loop per function. */
    for (uint32_t k = 0; k < count; ++k) {
        IndexWalk *from = calls[k].from, *to = calls[k].to;
        if (reuse_extent(b, from, to, calls, count, arena) ||
            reuse_extent(b, to, from, calls, count, arena)) break;
    }
    for (uint32_t k = 0; k < count; ++k) use_positions(&b, &calls[k], arena);
    ir_preds(f);
    return true;
}
