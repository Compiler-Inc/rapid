/* Analyze generator, transform and reducer bodies while the concrete
 * inputs are available. Reuse only immutable computations. Fusion
 * preserves the transform order even when it has side effects. */
#include "ir_sequence.h"
#include "ir_loop.h"
#include "ir_opt.h"

static const IrFunc *direct(const IrValue *v) {
    const IrInst *ref = v->def;
    const IrFunc *fn = ref && ref->op == IR_FUNCTION_REF_OP ? ref->at.func : NULL;
    return fn && !fn->refused && !fn->is_dynamic_replaceable && fn->sig && !fn->sig->async &&
           !fn->sig->caller_iso && !fn->sig->erased_iso && fn->sig->coro == IR_CORO_NONE ? fn : NULL;
}

static const Dcl *library_call(const IrInst *i) {
    if (!i || i->op != IR_APPLY_OP || (i->at.flags & ~IR_F_NOTHROW) || i->at.sig) return NULL;
    const IrFunc *fn = direct(i->operands[0]);
    return fn && fn->decl && fn->decl->image ? fn->decl : NULL;
}

static bool local_slot(const IrValue *v) {
    const IrInst *def = v->def;
    if (def && def->op == IR_TUPLE_ELEMENT_ADDR_OP) def = def->operands[0]->def;
    return def && def->op == IR_ALLOC_STACK_OP;
}

/* No reference loads, captured storage, calls, or writes to inputs. Allow
 * the local overflow tuples and indirect result of scalar arithmetic. */
static bool scalar_function(const IrFunc *f) {
    if (!f || f->generics || !f->blocks.count || f->sig->result_count != 1 ||
        f->sig->results[0].conv != IR_INDIRECT_OUT) return false;
    const IrBlock *entry = f->blocks.items[0];
    unsigned budget = 128;
    for (uint32_t k = 0; k < f->blocks.count; ++k) {
        for (const IrInst *i = f->blocks.items[k]->first; i; i = i->next) {
            if (!budget--) return false;
            if (ir_sequence_scalar_step(i)) continue;
            switch (i->op) {
            case IR_METATYPE_OP: case IR_ENUM_OP:
            case IR_ALLOC_STACK_OP: case IR_DEALLOC_STACK_OP: case IR_TUPLE_ELEMENT_ADDR_OP:
                break;
            case IR_FUNCTION_REF_OP:
                if (i->results[0]->uses) return false;
                break;
            case IR_LOAD_OP: {
                const IrValue *addr = i->operands[0];
                if (!(i->at.flags & IR_F_TRIVIAL) || (!local_slot(addr) &&
                    (addr->def || addr->block != entry || addr->index < ir_sig_first_param(f->sig)))) return false;
                break;
            }
            case IR_STORE_OP:
                if (!(i->at.flags & IR_F_TRIVIAL) ||
                    (i->operands[1] != entry->params.items[0] && !local_slot(i->operands[1]))) return false;
                break;
            default: return false;
            }
        }
    }
    return true;
}

/* A curried operator may capture a metatype. Check both the exact thunk
 * and the resulting function, including any specialized implementation. */
static IrFunc *scalar_curry(const IrInst *i) {
    if (i->operand_count != 2 || i->result_count != 1 || i->at.flags || i->at.sig ||
        !ty_is(i->operands[1]->ty, TY_METATYPE)) return NULL;
    const IrFunc *f = direct(i->operands[0]);
    if (!f || f->generics || f->blocks.count != 1) return NULL;
    const IrBlock *bb = f->blocks.items[0];
    if (bb->params.count != 1 || bb->first->op != IR_FUNCTION_REF_OP || bb->last->op != IR_RETURN_OP ||
        bb->last->operand_count != 1) return NULL;
    const IrInst *bind = bb->first->next;
    if (!bind || bind->op != IR_PARTIAL_APPLY_OP || bind->next != bb->last || bind->operand_count != 2 ||
        bind->operands[1] != bb->params.items[0] || bind->operands[0]->def != bb->first ||
        bb->last->operands[0]->def != bind || !scalar_function(direct(bind->operands[0]))) return NULL;
    return bb->first->at.func;
}

static bool integer_array(OneCx *cx, const Ty *ty) {
    return ty_is(ty, TY_NOMINAL) && ty->as.nominal.arg_count == 1 &&
           dcl_is_known(cx, ty_decl(ty), DCL_K_ARRAY) && dcl_is_known(cx, ty_decl(ty->as.nominal.args[0]), DCL_K_INT);
}

/* The loop carries an initially zero word until the first evaluation. */
static bool word(OneCx *cx, const Ty *ty) {
    const Dcl *d = ty_decl(ty);
    return dcl_is_known(cx, d, DCL_K_INT) || dcl_is_known(cx, d, DCL_K_UINT) ||
           dcl_is_known(cx, d, DCL_K_INT64) || dcl_is_known(cx, d, DCL_K_UINT64);
}

/* Recognize the short-lived snapshot passed to a reduction. No address
 * of the array or reference to the buffer may survive this use. */
static bool reduce_read(OneCx *cx, const IrInst *read) {
    const IrInst *load = ir_array_copy_access(read, 1);
    if (!load) return false;
    unsigned budget = 48;
    for (const IrInst *i = load->next->next; i && budget--; i = i->next) {
        if (i->op != IR_STORE_OP || i->operands[0] != load->results[0] || i->at.flags != IR_F_INIT)
            continue;
        const IrValue *tmp = i->operands[1];
        const IrInst *fold = i->next;
        if (fold && fold->op == IR_FUNCTION_REF_OP) fold = fold->next;
        if (!tmp->def || tmp->def->op != IR_ALLOC_STACK_OP || tmp->def->block != i->block ||
            tmp->uses != 4 || !fold || fold->operand_count != 5 || fold->at.flags != IR_F_NOTHROW ||
            !dcl_is_known(cx, library_call(fold), DCL_K_SEQUENCE_REDUCE) || fold->operands[4] != tmp)
            return false;
        const IrInst *end = fold->next;
        if (end && end->op == IR_LOAD_OP) end = end->next;
        if (end && end->op == IR_DESTROY_VALUE_OP) end = end->next;
        return end && end->op == IR_DESTROY_ADDR_OP && end->operands[0] == tmp && end->next &&
               end->next->op == IR_DEALLOC_STACK_OP && end->next->operands[0] == tmp;
    }
    return false;
}

bool ir_array_private_update(OneCx *cx, const IrInst *read, const IrInst *write,
                             const IrValue *callback, const Ty *element) {
    const IrInst *bind = callback->def;
    if (!word(cx, element) || !bind || bind->op != IR_THIN_TO_THICK_OP ||
        !scalar_function(direct(bind->operands[0]))) return false;
    const IrValue *slot = read->operands[0];
    if (!slot->def || slot->def->op != IR_ALLOC_STACK_OP || slot->def->operand_count) return false;
    const IrFunc *f = read->block->func;
    for (uint32_t k = 0; k < f->blocks.count; ++k) {
        for (IrInst *i = f->blocks.items[k]->first; i; i = i->next) {
            if (i == read || i == write) continue;
            for (uint32_t n = 0; n < i->operand_count; ++n) {
                if (i->operands[n] != slot) continue;
                if (i->op == IR_DESTROY_ADDR_OP || i->op == IR_DEALLOC_STACK_OP ||
                    (i->op == IR_STORE_OP && n == 1 && i->at.flags == IR_F_INIT) ||
                    ir_array_count_read(cx, i) || reduce_read(cx, i)) continue;
                return false;
            }
        }
    }
    return true;
}

/* Do not assume that arbitrary text storage can be read without effects.
 * Require the literal initializer witness and the standard byte getter. */
static bool literal_bytes(OneCx *cx, const IrInst *get) {
    const Dcl *accessor = library_call(get);
    bool sliced;
    if (!accessor || accessor->kind != DCL_ACCESSOR || accessor->acc != DCL_GET ||
        get->operand_count != 2 || get->result_count != 1 || get->at.subs ||
        !ir_text_byte_view(cx, get->results[0]->ty, &sliced) || sliced) return false;
    const IrValue *text = get->operands[1];
    const Dcl *owner = ty_decl(text->ty);
    const IrInst *make = text->def;
    const Dcl *ctor = library_call(make);
    if (text->is_addr || !dcl_is_known(cx, owner, DCL_K_STRING) || accessor->image != owner->image ||
        dcl_nominal(cx, accessor) != owner || !ctor || ctor->kind != DCL_INIT ||
        ctor->image != owner->image || dcl_nominal(cx, ctor) != owner ||
        make->operand_count != 5 || !make->operands[1]->def ||
        make->operands[1]->def->op != IR_STRING_LITERAL_OP) return false;
    const Dcl *proto = dcl_known(cx, DCL_K_BUILTIN_STRING);
    const Conf *conf = NULL;
    const DclReq *reqs;
    uint32_t count;
    if (!proto || ty_conforms(cx, text->ty, proto, NULL, &conf) != TY_YES ||
        !conf || !conf->stated || conf->stated->retroactive ||
        !dcl_requirements(cx, proto, &reqs, &count)) return false;
    for (uint32_t k = 0; k < count; ++k) {
        DclWitness w;
        if (reqs[k].kind == DCL_REQ_FUNC && reqs[k].decl->kind == DCL_INIT &&
            dcl_witness(cx, conf->stated, reqs[k].decl, &w) && w.decl == ctor) return true;
    }
    return false;
}

/* Type erasure alone says nothing about effects. Require an array passed
 * directly to the library initializer. Likewise, a generated sequence is
 * repeatable only if its actual successor depends solely on its argument. */
static bool snapshot(OneCx *cx, const IrValue *v) {
    if (v->is_addr) return false;
    if (integer_array(cx, v->ty)) return true;
    const IrInst *def = v->def;
    if (dcl_is_known(cx, ty_decl(v->ty), DCL_K_ANY_COLLECTION)) {
        const Dcl *ctor = library_call(def);
        return ctor && ctor->kind == DCL_INIT && def->operand_count == 3 &&
               dcl_is_known(cx, dcl_nominal(cx, ctor), DCL_K_ANY_COLLECTION) &&
               dcl_module_of(ctor) == dcl_module_of(ty_decl(v->ty)) && integer_array(cx, def->operands[1]->ty);
    }
    if (!def || def->op != IR_LOAD_OP || !(def->at.flags & IR_F_TAKE)) return false;
    const IrInst *make = def->prev;
    if (!dcl_is_known(cx, library_call(make), DCL_K_SEQUENCE_FIRST_NEXT) || make->operand_count != 4 ||
        make->operands[1] != def->operands[0] || !dcl_is_known(cx, ty_decl(make->operands[2]->ty), DCL_K_INT))
        return false;
    const IrInst *next = make->operands[3]->def;
    return next && next->op == IR_THIN_TO_THICK_OP && scalar_function(direct(next->operands[0]));
}

static bool fold_setup(OneCx *cx, const IrInst *i) {
    switch (i->op) {
    case IR_INTEGER_LITERAL_OP: case IR_METATYPE_OP: case IR_FUNCTION_REF_OP:
    case IR_CONVERT_FUNCTION_OP: case IR_CONVERT_ESCAPE_OP:
    case IR_COPY_VALUE_OP: case IR_DESTROY_VALUE_OP: case IR_DESTROY_ADDR_OP:
    case IR_DEALLOC_STACK_OP: case IR_END_BORROW_OP:
        return true;
    case IR_STRUCT_OP:
        return word(cx, i->results[0]->ty);
    case IR_ALLOC_STACK_OP:
        return !i->operand_count;
    case IR_LOAD_OP:
        return (i->at.flags & (IR_F_TAKE | IR_F_TRIVIAL)) && local_slot(i->operands[0]);
    case IR_STORE_OP:
        return (i->at.flags & (IR_F_INIT | IR_F_TRIVIAL)) && local_slot(i->operands[1]);
    case IR_STORE_BORROW_OP:
        return i->operands[0]->own == IR_GUARANTEED && local_slot(i->operands[1]);
    case IR_THIN_TO_THICK_OP:
        return scalar_function(direct(i->operands[0]));
    case IR_APPLY_OP: {
        if (scalar_curry(i)) return true;
        const Dcl *d = library_call(i);
        if (!d) return false;
        if (d->kind == DCL_ACCESSOR)
            return (d->acc == DCL_GET && dcl_is_known(cx, d->parent, DCL_K_SEQUENCE_LAZY)) ||
                   literal_bytes(cx, i);
        if (dcl_is_known(cx, d, DCL_K_COLLECTION_MAP)) {
            bool sliced;
            return i->operand_count == 4 && i->at.flags == IR_F_NOTHROW &&
                   (integer_array(cx, i->operands[3]->ty) ||
                    (ir_text_byte_view(cx, i->operands[3]->ty, &sliced) && !sliced));
        }
        return dcl_is_known(cx, d, DCL_K_LAZY_SEQUENCE_MAP) ||
               dcl_is_known(cx, d, DCL_K_SEQUENCE_MAP) || dcl_is_known(cx, d, DCL_K_ANY_COLLECTION_MAP);
    }
    default: return false;
    }
}

/* A caller may read an accumulator between constructing a view and
 * consuming it. Only a static, independent stack read may span that gap.
 * Keep it on the common path on every iteration. */
static IrInst *stack_read(IrInst *end) {
    IrInst *load = end->prev, *read = load ? load->prev : NULL;
    if (!read || read->op != IR_BEGIN_ACCESS_OP || read->at.number != IR_ACCESS_READ ||
        read->at.flags & IR_F_DYNAMIC || !local_slot(read->operands[0]) ||
        read->results[0]->uses != 2 || load->op != IR_LOAD_OP || !(load->at.flags & IR_F_TRIVIAL) ||
        load->operands[0]->def != read || end->operands[0]->def != read) return NULL;
    return read;
}

static void sink_read(IrInst *read, IrInst *end) {
    IrInst *last = read->next->next;
    read->prev->next = last->next;
    last->next->prev = read->prev;
    read->prev = end->prev;
    end->prev->next = read;
    last->next = end;
    end->prev = last;
}

static IrInst *last_release(IrInst *end, const IrValue *v) {
    if (v->own != IR_OWNED) return NULL;
    unsigned budget = 48;
    for (IrInst *i = end; i && budget--; i = i->next)
        if (i->op == IR_DESTROY_VALUE_OP && i->operands[0] == v) return i;
    return NULL;
}

/* Reject escaping temporaries and dependencies on any interleaved
 * stack read. A repeated fold accepts invariant snapshots, while a
 * fused fold only accepts the mapped value as an external input. */
static bool closed_setup(OneCx *cx, IrInst *first, IrInst *end, IrInst *result, IrInst *read,
                         const IrLoop *loop, const IrValue *array) {
    IrInst *release = NULL;
    for (IrInst *i = first; i != end; i = i->next) {
        if (i == read) {
            i = read->next->next;
            continue;
        }
        for (uint32_t j = 0; j < i->operand_count; ++j) {
            const IrValue *v = i->operands[j];
            if (v == array && j == 0 && (i->op == IR_COPY_VALUE_OP || i->op == IR_STORE_OP)) continue;
            if (loop && i->op == IR_APPLY_OP && j == 1 && ir_loop_is_invariant_val(loop, v) &&
                literal_bytes(cx, i)) continue;
            if (loop && (((i->op == IR_COPY_VALUE_OP || i->op == IR_STORE_BORROW_OP) && !j) ||
                 (i->op == IR_APPLY_OP && j == 3 && dcl_is_known(cx, library_call(i), DCL_K_ANY_COLLECTION_MAP))) &&
                ir_loop_is_invariant_val(loop, v) && snapshot(cx, v)) continue;
            IrInst *p = first;
            while (p != i && p != v->def) p = p->next;
            if (p == i || p == result || (read && p == read->next)) return false;
        }
        if (i == result) continue;
        for (uint32_t j = 0; j < i->result_count; ++j) {
            IrValue *v = i->results[j];
            uint32_t uses = 0;
            for (IrInst *p = i->next; p != end; p = p->next) {
                if (p == read && read->operands[0] == v) return false;
                for (uint32_t n = 0; n < p->operand_count; ++n) uses += p->operands[n] == v;
            }
            if (uses == v->uses) continue;
            if (!loop || release || uses + 1 != v->uses || !(release = last_release(end, v))) return false;
        }
    }
    if (release) {
        ir_insert_before(end, IR_DESTROY_VALUE_OP, release->operands, 1, NULL, NULL, 0);
        ir_remove(release);
    }
    return true;
}

bool ir_sequence_reduce_region(OneCx *cx, const IrLoop *loop, IrInst *call, IrInst **start, IrInst **after) {
    IrInst *result = call->next;
    if (!library_call(call) || !result || result->op != IR_LOAD_OP || !(result->at.flags & IR_F_TRIVIAL) ||
        result->operands[0] != call->operands[1] || !result->results[0]->uses ||
        !word(cx, result->results[0]->ty)) return false;
    IrInst *first = call, *end = result->next, *read = NULL;
    unsigned budget = 96;
    while (end && (end->op == IR_DESTROY_ADDR_OP || end->op == IR_DEALLOC_STACK_OP ||
                   end->op == IR_DESTROY_VALUE_OP)) {
        if (!budget--) return false;
        end = end->next;
    }
    if (!end) return false;
    while (first->prev) {
        if (!budget--) return false;
        if (!read && first->prev->op == IR_END_ACCESS_OP && (read = stack_read(first->prev))) {
            first = read;
        } else if (fold_setup(cx, first->prev)) first = first->prev;
        else break;
    }
    if (read && first == read) {
        first = read->next->next->next;
        read = NULL;
    }
    if (!closed_setup(cx, first, end, result, read, loop, NULL)) return false;
    if (read) {
        sink_read(read, end);
        end = read;
    }
    *start = first;
    *after = end;
    return true;
}

/* A nonthrowing reducer is not necessarily safe to interleave with a
 * transform. Require a single block of scalar operations without even
 * an overflow trap, and a static metatype as its only binding. */
static IrFunc *combine_function(const IrInst *bind, const Ty *word) {
    IrFunc *fn = bind && bind->op == IR_APPLY_OP ? scalar_curry(bind) : NULL;
    if (!fn || !bind->operands[1]->def || bind->operands[1]->def->op != IR_METATYPE_OP ||
        bind->operands[1]->def->operand_count) return NULL;
    const IrSig *sig = fn->sig;
    if (fn->blocks.count != 1 || fn->blocks.items[0]->last->op != IR_RETURN_OP ||
        sig->param_count != 3 || sig->generics || sig->error ||
        (sig->rep != IR_REP_THIN && sig->rep != IR_REP_METHOD) ||
        sig->params[0].ty != word || sig->params[1].ty != word || sig->results[0].ty != word ||
        sig->params[0].conv != IR_INDIRECT_IN_GUARANTEED || sig->params[1].conv != IR_INDIRECT_IN_GUARANTEED ||
        sig->params[2].ty != bind->operands[1]->ty || sig->params[2].conv != IR_IN_TRIVIAL)
        return NULL;
    for (const IrInst *i = fn->blocks.items[0]->first; i; i = i->next)
        if (i->op == IR_COND_FAIL_OP) return NULL;
    return fn;
}

static bool unary(const IrInst *i, IrOp op, const IrValue *v) {
    return i && i->op == op && i->operand_count == 1 && i->operands[0] == v;
}

/* The mapped buffer has no observer other than a single reduction.
 * The transform can still read or change arbitrary state: preserve its
 * snapshot, visit order, and any subsequent independent stack read. */
bool ir_sequence_map_reduction(OneCx *cx, IrInst *map, const Ty *element, IrMapReduction *p) {
    IrValue *array = map->results[0], *source = map->operands[3], *error = map->operands[1];
    IrInst *drop = map->next;
    bool borrowed = source->def && source->def->op == IR_STORE_BORROW_OP;
    IrValue *slot = borrowed ? source->def->operands[1] : source;
    if (!word(cx, element) || (array->uses != 1 && array->uses != 2) ||
        !unary(drop, borrowed ? IR_END_BORROW_OP : IR_DESTROY_ADDR_OP, source) ||
        !unary(drop->next, IR_DEALLOC_STACK_OP, slot) ||
        !unary(drop->next->next, IR_DEALLOC_STACK_OP, error)) return false;
    IrInst *start = drop->next->next->next, *read = NULL, *fold = NULL, *curry = NULL;
    unsigned budget = 48;
    for (IrInst *i = start; i && budget--; i = i->next) {
        if (dcl_is_known(cx, library_call(i), DCL_K_SEQUENCE_REDUCE)) {
            fold = i;
            break;
        }
        switch (i->op) {
        case IR_BEGIN_ACCESS_OP:
            if (read || !i->next || !i->next->next || i->next->next->op != IR_END_ACCESS_OP ||
                stack_read(i->next->next) != i) return false;
            read = i;
            i = i->next->next;
            break;
        case IR_METATYPE_OP: case IR_INTEGER_LITERAL_OP: case IR_FUNCTION_REF_OP:
        case IR_CONVERT_ESCAPE_OP: case IR_CONVERT_FUNCTION_OP: break;
        case IR_STRUCT_OP:
            if (i->results[0]->ty != element) return false;
            break;
        case IR_ALLOC_STACK_OP:
            if (i->operand_count) return false;
            break;
        case IR_COPY_VALUE_OP:
            if (i->operands[0] != array) return false;
            break;
        case IR_STORE_OP:
            if (!local_slot(i->operands[1])) return false;
            break;
        case IR_APPLY_OP:
            if (curry) return false;
            curry = i;
            break;
        default: return false;
        }
    }
    if (!fold || fold->operand_count != 5 || fold->at.flags != IR_F_NOTHROW || !curry ||
        !(p->combine = combine_function(curry, element))) return false;
    IrValue *out = fold->operands[1], *seed = fold->operands[2], *tmp = fold->operands[4];
    if (out->ty != element || seed->ty != element || tmp->ty != array->ty ||
        out->uses != 3 || seed->uses != 3 || tmp->uses != 4) return false;
    const IrInst *input = ir_sequence_writer(fold, tmp), *init = ir_sequence_writer(fold, seed);
    if (!input || input->op != IR_STORE_OP || input->at.flags != IR_F_INIT ||
        (array->uses == 1 ? input->operands[0] != array : !unary(input->operands[0]->def, IR_COPY_VALUE_OP, array)) ||
        !init || init->op != IR_STORE_OP || init->at.flags != IR_F_TRIVIAL) return false;
    const IrInst *value = init->operands[0]->def, *cast = fold->operands[3]->def;
    if (!value || value->op != IR_STRUCT_OP || value->operand_count != 1 ||
        value->operands[0]->ty != ty_builtin(cx, "Int64") ||
        !ir_opt_integer_literal(value->operands[0], &p->initial, NULL) ||
        !cast || cast->op != IR_CONVERT_ESCAPE_OP ||
        !unary(cast->operands[0]->def, IR_CONVERT_FUNCTION_OP, curry->results[0])) return false;

    IrInst *load = fold->next;
    if (!unary(load, IR_LOAD_OP, out) || load->at.flags != IR_F_TRIVIAL ||
        !unary(load->next, IR_DESTROY_VALUE_OP, cast->operands[0])) return false;
    IrInst *end = load->next->next;
    if (!unary(end, IR_DESTROY_ADDR_OP, tmp) || !unary(end->next, IR_DEALLOC_STACK_OP, tmp) ||
        !unary(end->next->next, IR_DEALLOC_STACK_OP, seed) ||
        !unary(end->next->next->next, IR_DEALLOC_STACK_OP, out)) return false;
    end = end->next->next->next->next;
    if (!closed_setup(cx, start, end, load, read, NULL, array)) return false;
    if (array->uses == 2) {
        IrInst *release = last_release(end, array);
        if (!release) return false;
        if (release == end) end = end->next;
        else {
            ir_insert_before(end, IR_DESTROY_VALUE_OP, &array, 1, NULL, NULL, 0);
            ir_remove(release);
        }
    }
    if (read) {
        sink_read(read, end);
        end = read;
    }
    p->load = load;
    p->end = end;
    return true;
}
