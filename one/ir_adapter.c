/*
 * Inline short compositions of higher-order calls while the individual
 * calls still have their substitutions. Expanding the constructors in the
 * adapter first hides both the original argument and the callback bodies
 * from specialization in the caller.
 */
#include "ir_sequence.h"
#include "ir_opt.h"
#include "ir_opt_inlinable.h"
#include "ir_specialize.h"
#include "tl.h"

static bool enabled(const IrModule *m) {
    return ir_opt_module_mode(m->cx) && m->cx->options->optimize == ONE_LEVEL_SPEED &&
           !m->cx->options->debug_variables;
}

static const IrFunc *direct(const IrInst *i) {
    const IrInst *ref = i->operands[0]->def;
    return ref && ref->op == IR_FUNCTION_REF_OP ? ref->at.func : NULL;
}

/* An empty capture list is not by itself enough. There may still be
 * generic arguments or an isolation parameter in the context. */
static bool thin_callback(IrModule *m, const IrInst *i) {
    if (i->operand_count != 1 || i->at.flags || i->at.subs || !i->at.sig) return false;
    const IrFunc *fn = direct(i);
    if (!fn || !fn->sig || fn->sig->rep != IR_REP_THIN || fn->generics || fn->context ||
        fn->sig->generics || fn->sig->async || fn->sig->coro != IR_CORO_NONE ||
        fn->sig->caller_iso || fn->sig->erased_iso) return false;
    IrSig thick = *fn->sig;
    thick.rep = IR_REP_THICK;
    return ir_sig(m->cx, &thick) == i->at.sig;
}

/* Each step initializes a fresh temporary, except the last, which writes
 * the caller's result. The only use of a callback is as a guaranteed
 * argument. Preserve all address cleanups, including consuming steps. */
bool ir_sequence_adapter(IrModule *m, const IrFunc *f) {
    if (!f || !f->spec_origin || !f->spec_origin->inlinable_ext || !f->decl || !f->decl->image ||
        f->linkage != IR_PRIVATE || f->refused || f->stage != IR_CANONICAL || f->file_bound ||
        f->is_dynamic_replaceable || f->context || f->generics || f->opt_cycle || f->defers.count ||
        f->blocks.count != 1 || f->value_count > 64 || !enabled(m) ||
        dcl_inline_hint(f->decl) == DCL_INLINE_NEVER) return false;
    const IrSig *sig = f->sig;
    if (!sig || sig->async || sig->error || sig->generics || sig->coro != IR_CORO_NONE ||
        sig->param_count != 2 || sig->result_count != 1 || sig->results[0].conv != IR_INDIRECT_OUT ||
        sig->params[0].conv != IR_IN_GUARANTEED || sig->params[1].conv != IR_INDIRECT_IN_GUARANTEED)
        return false;
    const IrBlock *bb = f->blocks.items[0];
    if (bb->params.count != 3 || bb->params.items[1]->uses != 1) return false;
    const IrValue *input = bb->params.items[2];
    uint32_t steps = 0, budget = 32;
    for (const IrInst *i = bb->first; i; i = i->next) {
        if (!budget--) return false;
        switch (i->op) {
        case IR_FUNCTION_REF_OP: case IR_DEALLOC_STACK_OP: case IR_DESTROY_ADDR_OP:
            break;
        case IR_ALLOC_STACK_OP: {
            if (i->operand_count) return false;
            const TlInfo *t = tl_info(m->cx, i->at.ty, NULL);
            if (!t || !t->is.known || !t->fixed || t->is.trivial || t->is.address_only ||
                !t->is.copyable || !t->takable || t->addressable || t->raw_layout || t->size > 128)
                return false;
            break;
        }
        case IR_PARTIAL_APPLY_OP:
            if (!thin_callback(m, i) || i->results[0]->uses != 2) return false;
            break;
        case IR_DESTROY_VALUE_OP:
            if (!i->operands[0]->def || i->operands[0]->def->op != IR_PARTIAL_APPLY_OP) return false;
            break;
        case IR_APPLY_OP: {
            if (i->operand_count != 4 || i->result_count || input == bb->params.items[0] ||
                i->operands[3] != input ||
                i->operands[1] == input || !i->operands[1]->is_addr) return false;
            const IrFunc *fn = direct(i);
            const IrSig *s = fn ? fn->sig : NULL;
            if (!s || s->async || s->error || s->coro != IR_CORO_NONE ||
                s->result_count != 1 || s->results[0].conv != IR_INDIRECT_OUT || s->param_count != 2 ||
                s->params[0].conv != IR_IN_GUARANTEED ||
                (s->params[1].conv != IR_INDIRECT_IN && s->params[1].conv != IR_INDIRECT_IN_GUARANTEED))
                return false;
            const IrValue *cb = i->operands[2];
            if (!steps) {
                if (cb != bb->params.items[1]) return false;
            } else if (!cb->def || cb->def->op != IR_PARTIAL_APPLY_OP) return false;
            input = i->operands[1];
            if (input != bb->params.items[0] && (!input->def || input->def->op != IR_ALLOC_STACK_OP))
                return false;
            ++steps;
            break;
        }
        case IR_RETURN_OP:
            return steps > 1 && !i->operand_count && input == bb->params.items[0];
        default:
            return false;
        }
    }
    return false;
}

static void expand(IrInst *call, const IrBlock *bb) {
    IrValue *map[64] = {0};
    for (uint32_t p = 0; p < 3; ++p) map[bb->params.items[p]->id] = call->operands[p + 1];
    for (const IrInst *i = bb->first; i != bb->last; i = i->next) {
        /* A thin function with a null context has no +1 to balance. */
        if (i->op == IR_DESTROY_VALUE_OP) continue;
        IrOp op = i->op == IR_PARTIAL_APPLY_OP ? IR_THIN_TO_THICK_OP : i->op;
        IrAttrs at = i->at;
        if (op == IR_ALLOC_STACK_OP) at.decl = NULL;
        IrValue *args[4], *dest = NULL;
        for (uint32_t k = 0; k < i->operand_count; ++k) args[k] = map[i->operands[k]->id];
        if (op == IR_APPLY_OP && args[1] != call->operands[1]) {
            dest = args[1];
            args[1] = ir_insert_before(call, IR_ALLOC_STACK_OP, NULL, 0,
                &(IrAttrs){.ty = dest->ty}, NULL, 0)->results[0];
        }
        IrInst *copy = ir_insert_before(call, op, args, i->operand_count, &at, NULL, 0);
        if (i->result_count) map[i->results[0]->id] = copy->results[0];
        if (dest) {
            /* Give the returned value its own SSA definition, just like
             * two separate expressions. Transfer ownership without copying. */
            IrInst *take = ir_insert_before(call, IR_LOAD_OP, &args[1], 1,
                &(IrAttrs){.flags = IR_F_TAKE}, NULL, 0);
            ir_insert_before(call, IR_DEALLOC_STACK_OP, &args[1], 1, NULL, NULL, 0);
            ir_insert_before(call, IR_STORE_OP, (IrValue *[]){take->results[0], dest}, 2,
                &(IrAttrs){.flags = IR_F_INIT}, NULL, 0);
        }
    }
    ir_remove(call);
}

bool ir_sequence_expand(IrModule *m, IrFunc *f) {
    if (!enabled(m) || f->generics || f->spec_origin || f->template_helper || f->inlinable_ext)
        return false;
    uint32_t count = 0;
    for (uint32_t b = 0; b < f->blocks.count; ++b) {
        for (IrInst *i = f->blocks.items[b]->first, *next; i; i = next) {
            next = i->next;
            if (i->op != IR_APPLY_OP || i->operand_count != 4 || i->result_count ||
                i->at.subs || i->at.sig || i->at.flags || !i->operands[2]->def ||
                i->operands[2]->def->op != IR_THIN_TO_THICK_OP) continue;
            const IrFunc *fn = direct(i);
            if (!ir_sequence_adapter(m, fn)) continue;
            expand(i, fn->blocks.items[0]);
            if (++count == 8) return true;
        }
    }
    return count != 0;
}

/* In an imported helper without a source location the force check has
 * only a synthesized line zero. Use the same trap as other checked
 * operations. Keep calls with a real source location or any other work. */
static bool synthetic_trap(IrModule *m, const IrBlock *bb) {
    if (bb->last->op != IR_UNREACHABLE_OP || bb->preds.count != 1 || bb->params.count) return false;
    const IrInst *call = bb->last->prev;
    if (!call || call->op != IR_APPLY_OP || call->operand_count != 6 || call->result_count) return false;
    const IrFunc *fn = direct(call);
    uint64_t line;
    if (!fn || !fn->decl || fn->is_dynamic_replaceable ||
        !dcl_is_known(m->cx, fn->decl, DCL_K_UNEXPECTED_NIL) ||
        !ir_opt_integer_literal(call->operands[4], &line, NULL) || line) return false;
    for (const IrInst *i = bb->first; i != call; i = i->next) {
        if ((i->op != IR_FUNCTION_REF_OP && i->op != IR_INTEGER_LITERAL_OP &&
             i->op != IR_STRING_LITERAL_OP) || i->results[0]->uses != 1) return false;
    }
    return true;
}

/* A concrete callback can still have the address-based case split of
 * its generic template. For a trivial payload, pass it on the case edge
 * instead. Handle both a borrowed test and a take from a private copy. */
bool ir_sequence_scalarize_callback(IrModule *m, IrFunc *f, Arena *arena) {
    if (!f->spec_origin || !f->spec_origin->template_helper || f->file != ONE_NO_FILE ||
        f->generics || f->context || f->scopes.count || f->blocks.count > 16 || !enabled(m))
        return false;
    const IrSig *sig = f->sig;
    if (!sig || sig->rep != IR_REP_THIN || sig->async || sig->error || sig->coro != IR_CORO_NONE ||
        sig->param_count != 1 || sig->params[0].conv != IR_INDIRECT_IN_GUARANTEED ||
        sig->result_count != 1) return false;
    const Ty *type = sig->params[0].ty, *wrapped = ty_wrapped(m->cx, type);
    if (!wrapped || ty_is_void(wrapped)) return false;
    const TlInfo *t = tl_info(m->cx, type, NULL);
    if (!t || !t->is.known || !t->is.trivial || !t->fixed || t->is.address_only ||
        !t->is.copyable || !t->takable || t->addressable || t->raw_layout) return false;
    const TlEnum *layout = tl_enum(m->cx, type, NULL);
    if (!layout || layout->case_count != 2) return false;
    const TlCase *full = &layout->cases[layout->cases[0].payload ? 0 : 1];
    if (full->payload != wrapped) return false;
    IrBlock *entry = f->blocks.items[0];
    IrValue *arg = entry->params.items[entry->params.count - 1];
    if (arg->ty != type || arg->uses != 1) return false;
    ir_preds(f);
    for (uint32_t k = 0; k < f->blocks.count; ++k) {
        IrInst *sw = f->blocks.items[k]->last;
        if (sw->op != IR_SWITCH_ENUM_ADDR_OP || sw->at.case_count != 2 || sw->at.succ_count != 2 ||
            !sw->at.cases[0].decl || !sw->at.cases[1].decl || sw->operands[0]->ty != type) continue;
        uint32_t n = sw->at.cases[0].decl == full->decl ? 0 : 1;
        if (sw->at.cases[n].decl != full->decl) continue;
        IrBlock *some = sw->at.succs[n].block, *none = sw->at.succs[1 - n].block;
        if (some->preds.count != 1 || some->params.count || some == sw->block) continue;
        IrValue *slot = sw->operands[0];
        IrInst *payload = NULL;
        if (slot != arg) {
            IrInst *store = sw->prev, *take = some->first;
            if (sw->block != entry || !slot->def || slot->def->op != IR_ALLOC_STACK_OP ||
                slot->uses != 4 || some->last->op != IR_RETURN_OP ||
                !store || store->op != IR_STORE_OP || store->operands[1] != slot ||
                !store->operands[0]->def || store->operands[0]->def->op != IR_LOAD_OP ||
                store->operands[0]->def->operands[0] != arg || !take || take->op != IR_TAKE_ENUM_DATA_ADDR_OP ||
                take->operands[0] != slot || take->results[0]->uses != 1 || take->at.decl != sw->at.cases[n].decl ||
                !take->next || take->next->op != IR_LOAD_OP || take->next->operands[0] != take->results[0] ||
                take->next->results[0]->ty != wrapped || !some->last->prev ||
                some->last->prev->op != IR_DEALLOC_STACK_OP || some->last->prev->operands[0] != slot ||
                !synthetic_trap(m, none)) continue;
            payload = take->next;
        }
        IrB builder = {.m = m, .f = f, .loc = sw->loc, .scope = sw->scope};
        IrValue *v = irb_param(&builder, some, wrapped, false, IR_NONE);
        if (payload) {
            IrInst *take = payload->prev;
            IrValue **by = ONE_NEW_N(arena, IrValue *, f->value_count);
            by[payload->results[0]->id] = v;
            ir_replace_uses(f, by);
            ir_remove(payload);
            ir_remove(take);
            while (none->last) ir_remove(none->last);
            irb_at(&builder, none);
            irb_cond_fail(&builder, irb_int(&builder, ty_builtin(m->cx, "Int1"), -1),
                          "unexpected nil while unwrapping an optional");
            irb_unreachable(&builder);
        }
        IrInst *load = ir_insert_before(sw, IR_LOAD_OP, &slot, 1,
            &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
        --slot->uses;
        sw->operands[0] = load->results[0];
        ++sw->operands[0]->uses;
        sw->op = IR_SWITCH_ENUM_OP;
        return true;
    }
    return false;
}

/* Inlining a rethrowing algorithm exposes applications of its callback.
 * Recover a predicate formed by binding just the metatype to a nonthrowing
 * requirement. Keep the original conformance and argument order, including
 * for user implementations. Ordinary witness lowering can now see the call. */
typedef struct {
    const IrFunc *origin;
    const IrInst *make;
    const Substs *subs;
    const Conf *conf;
    IrAttrs method;
} Predicate;

static bool match_predicate(IrModule *m, const IrInst *convert, const Ty *result, Predicate *p) {
    if (!convert || convert->op != IR_CONVERT_ESCAPE_OP) return false;
    const IrInst *make = convert->operands[0]->def;
    if (!make || make->op != IR_APPLY_OP || make->operand_count != 2 || make->at.flags ||
        !make->at.subs || make->at.sig || !ty_is(make->operands[1]->ty, TY_METATYPE)) return false;
    const IrInst *ref = make->operands[0]->def;
    const IrFunc *fn = ref && ref->op == IR_FUNCTION_REF_OP ? ref->at.func : NULL;
    if (!fn || fn->refused || fn->is_dynamic_replaceable || !fn->is_thunk ||
        fn->entry != TL_ENTRY_CURRY || fn->blocks.count != 1 || !fn->generics || !fn->sig ||
        fn->sig->generics != make->at.subs->sig || !fn->sig->generics ||
        fn->generics->param_count != 1 || fn->sig->generics->param_count != 1) return false;
    const IrBlock *bb = fn->blocks.items[0];
    const IrInst *wm = bb->first, *bind = wm->next;
    if (bb->params.count != 1 || wm->op != IR_WITNESS_METHOD_OP || wm->at.conf_count != 1 ||
        !wm->at.sig || wm->at.sig->rep != IR_REP_WITNESS || !wm->at.ty || !wm->at.decl || !bind ||
        bind->op != IR_PARTIAL_APPLY_OP || !bind->at.subs || !bind->at.sig || bind->at.flags ||
        bind->operand_count != 2 || bind->operands[0]->def != wm || bind->operands[1] != bb->params.items[0] ||
        bind->next != bb->last || bb->last->op != IR_RETURN_OP || bb->last->operand_count != 1 ||
        bb->last->operands[0]->def != bind) return false;

    OneCx *cx = m->cx;
    if (!dcl_is_known(cx, ty_decl(result), DCL_K_BOOL)) return false;
    const Substs *subs = ty_substs_compose(cx, bind->at.subs, make->at.subs, NULL);
    const Conf *conf = ty_subst_conf(cx, wm->at.confs[0], make->at.subs, NULL);
    const Ty *ty = ty_subst(cx, wm->at.ty, make->at.subs, NULL);
    if (!ty || !conf || conf->kind != CONF_CONCRETE || conf->type != ty || ty_is_dependent(ty) ||
        conf->proto != wm->at.sig->witness_proto ||
        !subs || subs->sig != wm->at.sig->generics) return false;
    const IrSig *sig = ir_sig_subst(cx, wm->at.sig, subs, NULL);
    if (!sig || sig->error || sig->async || sig->coro != IR_CORO_NONE || sig->generics ||
        sig->caller_iso || sig->erased_iso || sig->param_count != 3 || sig->result_count != 1 ||
        sig->results[0].conv != IR_OUT_TRIVIAL || sig->results[0].ty != result ||
        sig->params[2].conv != IR_IN_TRIVIAL || sig->params[2].ty != make->operands[1]->ty) return false;
    for (unsigned n = 0; n < 3; ++n)
        if (sig->params[n].sending || sig->params[n].isolated) return false;
    for (unsigned n = 0; n < 2; ++n)
        if (sig->params[n].conv != IR_INDIRECT_IN_GUARANTEED || sig->params[n].ty != ty)
            return false;
    p->origin = fn;
    p->make = make;
    p->subs = subs;
    p->conf = conf;
    p->method = (IrAttrs){.decl = wm->at.decl, .sig = wm->at.sig, .ty = ty,
                          .confs = &p->conf, .conf_count = 1};
    return true;
}

static IrValue *invoke(IrB *b, const Predicate *p, IrValue *args[3]) {
    IrValue *fn = irb_inst(b, IR_WITNESS_METHOD_OP, NULL, 0, &p->method, NULL, 0)->results[0];
    return irb_apply(b, fn, p->subs, args, 3, 0);
}

static bool uncurry_predicate(IrModule *m, IrInst *call) {
    if (call->op != IR_TRY_APPLY_OP || call->at.flags || call->operand_count != 3 ||
        call->at.subs || call->at.sig || call->at.succ_count != 2) return false;
    IrBlock *normal = call->at.succs[0].block;
    Predicate p;
    if (normal->params.count != 1 ||
        !match_predicate(m, call->operands[0]->def, normal->params.items[0]->ty, &p)) return false;
    for (unsigned n = 1; n <= 2; ++n)
        if (!call->operands[n]->is_addr || call->operands[n]->ty != p.method.ty) return false;

    IrB b = {.m = m, .f = call->block->func, .block = call->block, .scope = call->scope, .loc = call->loc};
    IrValue *args[] = {call->operands[1], call->operands[2], p.make->operands[1]};
    ir_remove(call);
    IrValue *answer = invoke(&b, &p, args);
    irb_br(&b, normal, &answer, 1);
    return true;
}

/* When a larger callee stays out of line, expose a static metatype as
 * part of the callback body. A concrete witness and a constant metatype
 * need no closure context. Retain the exact rethrowing interface. */
static IrFunc *predicate_entry(IrModule *m, const Predicate *p, const Ty *type) {
    IrSpecKey key = {.kind = IR_SPEC_BOUND, .origin = p->origin, .subs = p->make->at.subs,
                     .concrete = type, .conf = p->conf};
    IrFunc *found = ir_spec_lookup(m, &key);
    if (found) return found->refused || found->is_declaration ? NULL : found;
    uint32_t mark = one_mark(m->cx);
    IrSig thin = *type->as.lfunc;
    thin.rep = IR_REP_THIN;
    IrFunc *fn = ir_spec_create(m, &key, ir_sig(m->cx, &thin), 6);
    if (!fn) return NULL;
    IrB b = {.m = m, .f = fn, .implicit = true, .loc = p->origin->loc};
    IrBlock *entry = irb_block(&b);
    irb_at(&b, entry);
    IrValue *args[3];
    for (unsigned i = 0; i < 2; ++i)
        args[i] = irb_param(&b, entry, p->method.ty, true, IR_NONE);
    args[2] = irb_metatype(&b, p->make->operands[1]->ty);
    irb_return(&b, invoke(&b, p, args));
    return ir_spec_finish(m, fn, mark, true);
}

/* Only drop a just-bound closure when its complete lifetime is visible. */
static void discard_binding(IrInst *call, IrValue *arg) {
    IrInst *cast = arg->def, *release = call->next;
    IrValue *bound = cast->operands[0];
    IrFunc *f = call->block->func;
    if (arg->uses || bound->uses != 2 || bound->own != IR_OWNED ||
        bound->def->block != call->block || cast->block != call->block ||
        !release || release->op != IR_DESTROY_VALUE_OP || release->operands[0] != bound) return;
    for (uint32_t k = 0; k < f->scopes.count; ++k) {
        const IrValue *v = f->scopes.items[k]->value;
        if (v == arg || v == bound) return;
    }
    ir_remove(release);
    ir_remove(cast);
    ir_remove(bound->def);
}

static bool bind_predicate(IrModule *m, IrInst *call) {
    if (call->op != IR_APPLY_OP || call->at.flags != IR_F_NOTHROW ||
        call->at.subs || call->at.sig) return false;
    const IrFunc *target = direct(call);
    if (!target || !target->spec_origin || target->linkage != IR_PRIVATE || target->refused ||
        !target->blocks.count || !target->sig || target->sig->generics || target->sig->async ||
        target->sig->coro != IR_CORO_NONE) return false;
    uint32_t first = 1 + ir_sig_first_param(target->sig);
    if (first + target->sig->param_count != call->operand_count) return false;
    for (uint32_t i = first; i < call->operand_count; ++i) {
        IrValue *arg = call->operands[i];
        const IrSlotTy *param = &target->sig->params[i - first];
        if (!arg->def || arg->def->op != IR_CONVERT_ESCAPE_OP || arg->is_addr ||
            param->conv != IR_IN_GUARANTEED || param->sending || param->isolated ||
            !ty_is(arg->ty, TY_LFUNC)) continue;
        const IrSig *s = arg->ty->as.lfunc;
        Predicate p;
        if (!s || s->rep != IR_REP_THICK || !s->noescape || s->generics || s->async ||
            s->erased_iso || s->caller_iso || s->pseudogeneric || s->coro != IR_CORO_NONE ||
            s->param_count != 2 || s->result_count != 1 || s->results[0].conv != IR_OUT_TRIVIAL ||
            ir_sig_first_param(s) || !match_predicate(m, arg->def, s->results[0].ty, &p) ||
            !p.make->operands[1]->def || p.make->operands[1]->def->op != IR_METATYPE_OP ||
            ty_is_dependent(p.make->operands[1]->ty)) continue;
        for (unsigned n = 0; n < 2; ++n)
            if (s->params[n].conv != IR_INDIRECT_IN_GUARANTEED || s->params[n].ty != p.method.ty ||
                s->params[n].isolated || s->params[n].sending) return false;
        IrFunc *fn = predicate_entry(m, &p, arg->ty);
        if (!fn) return false;
        IrValue *ref = ir_insert_before(call, IR_FUNCTION_REF_OP, NULL, 0,
                                        &(IrAttrs){.func = fn}, NULL, 0)->results[0];
        IrValue *thick = ir_insert_before(call, IR_THIN_TO_THICK_OP, &ref, 1,
                                          &(IrAttrs){.sig = s}, NULL, 0)->results[0];
        --arg->uses;
        call->operands[i] = thick;
        ++thick->uses;
        discard_binding(call, arg);
        return true;
    }
    return false;
}

bool ir_uncurry_predicates(IrModule *m, IrFunc *f) {
    if (!ir_opt_module_mode(m->cx) || m->cx->options->optimize != ONE_LEVEL_SPEED ||
        m->cx->options->debug_variables || f->generics || f->inlinable_ext) return false;
    bool changed = false;
    for (uint32_t k = 0; k < f->blocks.count; ++k) {
        for (IrInst *call = f->blocks.items[k]->first; call; call = call->next) {
            if (call->op != IR_TRY_APPLY_OP &&
                (call->op != IR_APPLY_OP || call->at.flags != IR_F_NOTHROW || call->at.subs)) continue;
            uint32_t mark = one_mark(m->cx);
            if (uncurry_predicate(m, call) || bind_predicate(m, call)) changed = true;
            else m->cx->refusals.count = mark;
        }
    }
    if (changed) ir_preds(f);
    return changed;
}

/* Binding a context-free function need not allocate a closure environment.
 * Keep the target and the captured function as direct references in a thin
 * entry. Normal specialization and inlining can optimize the resulting call. */
static IrFunc *bound_entry(IrModule *m, IrFunc *target, IrFunc *callback, const IrSig *thick) {
    IrSpecKey key = {.kind = IR_SPEC_BOUND, .origin = target, .closure = callback};
    IrFunc *found = ir_spec_lookup(m, &key);
    if (found) return found->refused || found->is_declaration ? NULL : found;
    uint32_t mark = one_mark(m->cx);
    IrSig sig = *target->sig;
    --sig.param_count;
    IrFunc *fn = ir_spec_create(m, &key, ir_sig(m->cx, &sig), 8);
    if (!fn) return NULL;
    IrB b = {.m = m, .f = fn, .implicit = true, .loc = target->loc};
    IrBlock *bb = irb_block(&b);
    irb_at(&b, bb);
    const IrBlock *entry = target->blocks.items[0];
    IrValue *args[8];
    uint32_t n = entry->params.count;
    for (uint32_t i = 0; i + 1 < n; ++i) {
        const IrValue *arg = entry->params.items[i];
        args[i] = irb_param(&b, bb, arg->ty, arg->is_addr, arg->own);
    }
    IrValue *thin = irb_func_ref(&b, callback);
    args[n - 1] = irb_inst(&b, IR_THIN_TO_THICK_OP, &thin, 1, &(IrAttrs){.sig = thick}, NULL, 0)->results[0];
    IrValue *result = irb_apply(&b, irb_func_ref(&b, target), NULL, args, n, 0);
    irb_return(&b, result);
    return ir_spec_finish(m, fn, mark, true);
}

static IrFunc *known_function(const IrValue *value) {
    const IrInst *ref = value->def;
    IrFunc *f = ref && ref->op == IR_FUNCTION_REF_OP ? ref->at.func : NULL;
    if (!f || !f->sig || f->sig->rep != IR_REP_THIN || f->sig->generics || f->generics ||
        f->is_declaration || !f->blocks.count || f->stage != IR_CANONICAL || f->refused ||
        f->is_dynamic_replaceable || f->inlinable_ext || f->file_bound || f->context ||
        f->sig->async || f->sig->coro != IR_CORO_NONE || f->sig->caller_iso || f->sig->erased_iso ||
        f->sig->error || f->sig->pseudogeneric || f->template_helper) return NULL;
    return f;
}

IrFunc *ir_plain_callback(IrModule *m, const IrInst *cap) {
    if (!cap || cap->op != IR_THIN_TO_THICK_OP || !thin_callback(m, cap) ||
        cap->at.sig->noescape || cap->results[0]->own != IR_NONE) return NULL;
    return known_function(cap->operands[0]);
}

/* From allocation up to the read, require a single use of this local
 * slot. That excludes any intervening projection, mutation or escape. */
const IrInst *ir_sequence_writer(const IrInst *read, const IrValue *slot) {
    const IrInst *alloc = slot->def;
    if (!slot->is_addr || !alloc || alloc->op != IR_ALLOC_STACK_OP || alloc->operand_count ||
        alloc->block != read->block) return NULL;
    const IrInst *writer = NULL;
    for (const IrInst *i = alloc->next; i; i = i->next) {
        if (i == read) return writer;
        for (uint32_t j = 0; j < i->operand_count; ++j) {
            if (i->operands[j] != slot) continue;
            if (writer) return NULL;
            writer = i;
        }
    }
    return NULL;
}

/* A local lazy view may be copied before the loop. Look through that
 * copy to the library operation that stored the callback. A captured
 * context, including generic metadata, still needs the original field. */
IrFunc *ir_lazy_callback(IrModule *m, const IrInst *use, const IrValue *slot,
                         DclKnown operation, const Ty *callback) {
    const IrInst *make = ir_sequence_writer(use, slot);
    if (make && make->op == IR_STORE_OP && make->at.flags == IR_F_INIT && make->operands[1] == slot) {
        const IrValue *v = make->operands[0];
        while (v->def && (v->def->op == IR_COPY_VALUE_OP || v->def->op == IR_BEGIN_BORROW_OP))
            v = v->def->operands[0];
        const IrInst *load = v->def;
        if (!load || load->op != IR_LOAD_OP || load->at.flags != IR_F_TAKE) return NULL;
        slot = load->operands[0];
        make = ir_sequence_writer(load, slot);
    }
    if (!make || make->op != IR_APPLY_OP || make->at.flags || make->at.sig || !make->at.subs ||
        make->operand_count != 4 || make->result_count || make->operands[1] != slot ||
        make->operands[2]->ty != callback) return NULL;
    const IrFunc *fn = direct(make);
    if (!fn || !fn->decl || !fn->decl->image || fn->spec_origin || fn->is_dynamic_replaceable ||
        !dcl_is_known(m->cx, fn->decl, operation) || !fn->sig || fn->sig->param_count != 2 ||
        fn->sig->params[0].conv != IR_IN_GUARANTEED || fn->sig->result_count != 1 ||
        fn->sig->results[0].conv != IR_INDIRECT_OUT) return NULL;
    return ir_plain_callback(m, make->operands[2]->def);
}

static IrFunc *resolve_binding(IrModule *m, IrInst *i) {
    if (i->op != IR_PARTIAL_APPLY_OP || i->operand_count != 2 || i->at.flags || i->at.subs ||
        !i->at.sig || i->at.sig->rep != IR_REP_THICK || i->at.sig->noescape ||
        i->at.sig->erased_iso || i->at.sig->caller_iso) return NULL;
    const IrInst *cap = i->operands[1]->def;
    IrFunc *target = known_function(i->operands[0]);
    IrFunc *callback = ir_plain_callback(m, cap);
    if (!target || !callback || target->sig->result_count > 1 || target->blocks.count > 16 ||
        !target->sig->param_count || target->sig->param_count != i->at.sig->param_count + 1 ||
        target->blocks.items[0]->params.count > 8 ||
        target->blocks.items[0]->params.count != ir_sig_first_param(target->sig) + target->sig->param_count)
        return NULL;
    IrSig result = *target->sig;
    result.rep = IR_REP_THICK;
    --result.param_count;
    if (ir_sig(m->cx, &result) != i->at.sig) return NULL;
    const IrSlotTy *last = &target->sig->params[target->sig->param_count - 1];
    if (last->conv != IR_IN_GUARANTEED || last->ty != i->operands[1]->ty ||
        last->isolated || last->sending) return NULL;
    return bound_entry(m, target, callback, cap->at.sig);
}

bool ir_bind_callbacks(IrModule *m, IrFunc *f, Arena *arena) {
    if (!enabled(m) || f->generics || f->inlinable_ext || m->specs_closed) return false;
    typedef struct Binding { IrInst *old; IrValue *value; } Binding;
    ONE_VEC(Binding) bindings = {0};
    for (uint32_t k = 0; k < f->blocks.count; ++k) {
        for (IrInst *i = f->blocks.items[k]->first; i; i = i->next) {
            IrFunc *fn = resolve_binding(m, i);
            if (!fn) continue;
            IrValue *thin = ir_insert_before(i, IR_FUNCTION_REF_OP, NULL, 0,
                                             &(IrAttrs){.func = fn}, NULL, 0)->results[0];
            IrValue *thick = ir_insert_before(i, IR_THIN_TO_THICK_OP, &thin, 1,
                                              &(IrAttrs){.sig = i->at.sig}, NULL, 0)->results[0];
            IrValue *owned = ir_insert_before(i, IR_COPY_VALUE_OP, &thick, 1, NULL, NULL, 0)->results[0];
            *ONE_PUSH(arena, &bindings) = (Binding){i, owned};
        }
    }
    if (!bindings.count) return false;
    IrValue **by = ONE_NEW_N(arena, IrValue *, f->value_count);
    for (uint32_t n = 0; n < bindings.count; ++n)
        by[bindings.items[n].old->results[0]->id] = bindings.items[n].value;
    ir_replace_uses(f, by);
    for (uint32_t n = 0; n < bindings.count; ++n) ir_remove(bindings.items[n].old);
    return true;
}

/* A state machine can call a stored function while updating a sibling
 * field. Its private copy keeps the function alive through the call. */
static IrValue *callback_owner(OneCx *cx, IrInst *call, const bool *pinned) {
    if (call->operand_count != 3 || call->result_count || call->at.subs || call->at.sig || call->at.flags)
        return NULL;
    IrValue *fn = call->operands[0], *out = call->operands[1], *state = call->operands[2];
    if (!fn->def || fn->def->op != IR_LOAD_OP || fn->def->at.flags != IR_F_COPY ||
        fn->own != IR_OWNED || fn->uses != 2 || pinned[fn->id] ||
        !out->def || out->def->op != IR_ALLOC_STACK_OP ||
        !state->def || state->def->op != IR_STRUCT_ELEMENT_ADDR_OP ||
        state->uses != 1 || state->def != call->prev || fn->def != state->def->prev ||
        !call->next || call->next->op != IR_DESTROY_VALUE_OP || call->next->operands[0] != fn)
        return NULL;
    IrInst *field = fn->def->operands[0]->def;
    IrValue *owner = state->def->operands[0];
    if (!owner->def || owner->def->op != IR_ALLOC_STACK_OP || owner == out ||
        !field || field->op != IR_STRUCT_ELEMENT_ADDR_OP || field != fn->def->prev ||
        field->operands[0] != owner || field->results[0]->uses != 1 ||
        field->at.decl == state->def->at.decl) return NULL;
    const IrSig *sig = ty_is(fn->ty, TY_LFUNC) ? fn->ty->as.lfunc : NULL;
    if (!sig || sig->rep != IR_REP_THICK || sig->async || sig->error || sig->generics ||
        sig->coro != IR_CORO_NONE || sig->erased_iso || sig->caller_iso || sig->noescape ||
        sig->result_count != 1 || sig->results[0].conv != IR_INDIRECT_OUT ||
        sig->param_count != 1 || sig->params[0].conv != IR_INDIRECT_INOUT) return NULL;
    const TlInfo *layout = tl_info(cx, owner->ty, NULL);
    if (!layout || !layout->is.known || !layout->fixed || layout->raw_layout ||
        layout->addressable || !layout->is.copyable) return NULL;
    return owner;
}

/* Count every use of a candidate slot. The only permissible projections
 * are an immediate single read and the inout field of another checked
 * call. Taking an address or passing the aggregate elsewhere disqualifies
 * the entire slot, even on a different path. */
bool ir_borrow_callbacks(IrFunc *f, Arena *arena, const bool *pinned) {
    if (!enabled(f->module) || f->generics) return false;
    ONE_VEC(IrInst *) calls = {0};
    uint32_t *safe = NULL;
    for (uint32_t k = 0; k < f->blocks.count; ++k) {
        for (IrInst *i = f->blocks.items[k]->first; i; i = i->next) {
            if (i->op != IR_APPLY_OP) continue;
            IrValue *owner = callback_owner(f->module->cx, i, pinned);
            if (!owner) continue;
            if (!safe) safe = ONE_NEW_N(arena, uint32_t, f->value_count);
            ++safe[owner->id]; /* the inout projection */
            *ONE_PUSH(arena, &calls) = i;
        }
    }
    if (!safe) return false;
    for (uint32_t k = 0; k < f->blocks.count; ++k) {
        for (const IrInst *i = f->blocks.items[k]->first; i; i = i->next) {
            if (i->op == IR_DESTROY_ADDR_OP || i->op == IR_DEALLOC_STACK_OP)
                ++safe[i->operands[0]->id];
            else if (i->op == IR_COPY_ADDR_OP && i->at.flags == IR_F_INIT)
                ++safe[i->operands[1]->id];
            else if (i->op == IR_STRUCT_ELEMENT_ADDR_OP && i->results[0]->uses == 1 &&
                     i->next && i->next->op == IR_LOAD_OP && i->next->operands[0] == i->results[0])
                ++safe[i->operands[0]->id];
        }
    }
    bool changed = false;
    for (uint32_t k = 0; k < calls.count; ++k) {
        IrInst *call = calls.items[k];
        const IrValue *owner = call->operands[2]->def->operands[0];
        if (safe[owner->id] != owner->uses) continue;
        IrValue *fn = call->operands[0];
        fn->def->op = IR_LOAD_BORROW_OP;
        fn->def->at.flags = 0;
        fn->own = IR_GUARANTEED;
        call->next->op = IR_END_BORROW_OP;
        changed = true;
    }
    return changed;
}
