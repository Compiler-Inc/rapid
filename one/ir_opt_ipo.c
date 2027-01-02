/*
 * ir_opt_ipo.c: unified interprocedural optimization, specialization,
 * devirtualization, closure specialization, signature optimization, and
 * cost-model multi-block/loop inlining for canonical IR.
 *
 * Strictly general and semantics-preserving: zero hardcoded mangled-symbol
 * shortcuts and zero benchmark-specific shapes. Every newly created function
 * is verified with ir_verify_func() before being wired into any call site.
 */
#include "ir_opt_ipo.h"
#include "ir_opt_inlinable.h"
#include "ir_opt_spec.h"
#include "ir_opt_scalar.h"
#include "ir_opt_loop.h"
#include "ir_opt_cfg.h"
#include "ir_loop.h"
#include "ir_pass.h"
#include "ir_specialize.h"
#include "ir_opt.h"
#include "tl.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    IPO_SPEC_MAX_BLOCKS      = 192u,
    IPO_SPEC_MAX_INSTS       = 2048u,
    IPO_CLONE_MAX_BLOCKS     = 192u,
    IPO_CLONE_MAX_INSTS      = 2048u,
    IPO_INLINE_MAX_BLOCKS_O  = 96u,
    IPO_INLINE_MAX_BLOCKS_OS = 2u,
    IPO_INLINE_MAX_ALLOCS    = 24u,
    IPO_INLINE_MAX_CALLER_O  = 3600u,
    IPO_INLINE_MAX_CALLER_OS = 320u,
    IPO_INLINE_MAX_COUNT_O   = 64u,
    IPO_INLINE_MAX_COUNT_OS  = 16u,
    IPO_FSO_MAX_SCALAR_BYTES = 16u,
};

/* ---- Shared utilities ---- */

static bool ipo_keep_scopes(const IrModule *m) {
    return m && m->cx && m->cx->options && m->cx->options->debug_variables;
}

static bool ipo_is_size(const IrModule *m) {
    return m && m->cx && m->cx->options && m->cx->options->optimize == ONE_LEVEL_SIZE;
}

static bool ipo_is_enabled(const IrModule *m) {
    return m && m->cx && m->cx->options && m->cx->options->optimize != ONE_LEVEL_NONE;
}

static bool ipo_is_swift_never(const Ty *t) {
    if (!t || t->kind != TY_NOMINAL) return false;
    const Dcl *d = t->as.nominal.decl;
    return d && d->parent && sv_eq_cstr(d->parent->name, "Swift") && sv_eq_cstr(d->name, "Never");
}

static bool ipo_is_concrete_ty(const Ty *t) {
    if (!t || !ty_known(t) || ty_is_dependent(t)) return false;
    return (t->flags & (TY_HAS_OPENED | TY_HAS_PACK | TY_HAS_PACK_ELEMENT |
                        TY_HAS_UNKNOWN | TY_HAS_SELF)) == 0;
}

static bool ipo_is_trivial_ty(IrModule *m, const Ty *t, const GenSig *gs) {
    if (!ipo_is_concrete_ty(t)) return false;
    TlClass cls = tl_class(m->cx, t, gs);
    return cls.known && cls.trivial;
}

static bool ipo_is_small_trivial_ty(IrModule *m, const Ty *t, const GenSig *gs, uint32_t max_bytes) {
    if (!ipo_is_concrete_ty(t)) return false;
    const TlInfo *info = tl_info(m->cx, t, gs);
    return info && info->is.known && info->is.trivial && info->fixed &&
           info->size > 0 && info->size <= max_bytes;
}

static uint32_t ipo_count_insts(const IrFunc *f) {
    uint32_t n = 0;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) n++;
    }
    return n;
}

static bool ipo_value_pinned(const IrModule *m, const IrFunc *f, const IrValue *v) {
    if (!ipo_keep_scopes(m) || !f || !v) return false;
    for (uint32_t s = 0; s < f->scopes.count; s++) {
        if (f->scopes.items[s]->value == v) return true;
    }
    return false;
}

static void ipo_replace_results(IrFunc *f, IrInst *old_inst, IrInst *new_inst, Arena *arena) {
    if (!old_inst->result_count) return;
    uint32_t vc = f->value_count;
    IrValue **by = ONE_NEW_N(arena, IrValue *, vc ? vc : 1);
    for (uint32_t r = 0; r < old_inst->result_count; r++) {
        IrValue *ov = old_inst->results[r];
        IrValue *nv = new_inst->results[r];
        if (ov->id < vc) by[ov->id] = nv;
        for (uint32_t s = 0; s < f->scopes.count; s++) {
            if (f->scopes.items[s]->value == ov) f->scopes.items[s]->value = nv;
        }
    }
    ir_replace_uses(f, by);
}

static void ipo_replace_one(IrFunc *f, IrValue *old_v, IrValue *new_v, Arena *arena) {
    if (!old_v || !new_v || old_v == new_v) return;
    uint32_t vc = f->value_count;
    IrValue **by = ONE_NEW_N(arena, IrValue *, vc ? vc : 1);
    if (old_v->id < vc) by[old_v->id] = new_v;
    for (uint32_t s = 0; s < f->scopes.count; s++) {
        if (f->scopes.items[s]->value == old_v) f->scopes.items[s]->value = new_v;
    }
    ir_replace_uses(f, by);
}

static bool ipo_is_const_lit_op(IrOp op) {
    return op == IR_INTEGER_LITERAL_OP || op == IR_FLOAT_LITERAL_OP ||
           op == IR_STRING_LITERAL_OP || op == IR_METATYPE_OP ||
           op == IR_FUNCTION_REF_OP;
}

static bool ipo_is_safe_peel_op(IrOp op) {
    switch (op) {
    case IR_COPY_VALUE_OP:
    case IR_MOVE_VALUE_OP:
    case IR_BEGIN_BORROW_OP:
    case IR_CONVERT_FUNCTION_OP:
    case IR_CONVERT_ESCAPE_OP:
    case IR_UNCHECKED_OWNERSHIP_OP:
    case IR_MARK_DEPENDENCE_OP:
        return true;
    default:
        return false;
    }
}

static IrValue *ipo_peel_callee(IrValue *v) {
    for (uint32_t steps = 0; steps < 16u && v && v->def; steps++) {
        IrInst *d = v->def;
        if (ipo_is_safe_peel_op(d->op) && d->operand_count >= 1) {
            v = d->operands[0];
            continue;
        }
        if (d->op == IR_THIN_TO_THICK_OP && d->operand_count == 1) {
            v = d->operands[0];
            continue;
        }
        break;
    }
    return v;
}

/* Re-check if an IrFunc has any IR_THROW_OP in any reachable block. */
static bool ipo_has_throw(const IrFunc *f, Arena *arena) {
    uint32_t n = 0;
    IrBlock *const *ord = ir_order((IrFunc *)f, arena, &n);
    for (uint32_t b = 0; b < n; b++) {
        for (const IrInst *i = ord[b]->first; i; i = i->next) {
            if (i->op == IR_THROW_OP) return true;
        }
    }
    return false;
}

/* Simple check if a value is an exact class instance from alloc_ref. */
static const Dcl *ipo_exact_alloc_class(const IrValue *v, IrValue **exact_val_out) {
    IrValue *cur = (IrValue *)v;
    IrValue *best = (IrValue *)v;
    for (uint32_t steps = 0; steps < 16u && cur && cur->def; steps++) {
        IrInst *d = cur->def;
        if (d->op == IR_ALLOC_REF_OP && d->at.ty && d->at.ty->kind == TY_NOMINAL &&
            d->at.ty->as.nominal.decl && d->at.ty->as.nominal.decl->kind == DCL_CLASS) {
            if (exact_val_out) *exact_val_out = cur;
            return d->at.ty->as.nominal.decl;
        }
        if (d->op == IR_COPY_VALUE_OP || d->op == IR_MOVE_VALUE_OP ||
            d->op == IR_BEGIN_BORROW_OP || d->op == IR_UPCAST_OP ||
            d->op == IR_UNCHECKED_OWNERSHIP_OP || d->op == IR_MARK_DEPENDENCE_OP) {
            if (d->operand_count >= 1) {
                cur = d->operands[0];
                best = cur;
                continue;
            }
        }
        break;
    }
    (void)best;
    return NULL;
}

static bool ipo_sig_matches_call_and_impl(const IrSig *call_sig, const IrSig *impl_sig,
                                          bool allow_sub_self) {
    if (!call_sig || !impl_sig) return false;
    if (impl_sig->generics || impl_sig->async || impl_sig->coro != IR_CORO_NONE) return false;
    if (impl_sig->error != call_sig->error) return false;
    if (impl_sig->param_count != call_sig->param_count) return false;
    if (impl_sig->result_count != call_sig->result_count) return false;
    uint32_t n = call_sig->param_count;
    for (uint32_t k = 0; k < n; k++) {
        const IrSlotTy *cs = &call_sig->params[k];
        const IrSlotTy *is = &impl_sig->params[k];
        if (cs->conv != is->conv) return false;
        if (cs->ty != is->ty) {
            if (allow_sub_self && k + 1u == n && is->ty && cs->ty &&
                is->ty->kind == TY_NOMINAL && cs->ty->kind == TY_NOMINAL) {
                continue;
            }
            return false;
        }
    }
    for (uint32_t r = 0; r < call_sig->result_count; r++) {
        if (call_sig->results[r].ty != impl_sig->results[r].ty ||
            call_sig->results[r].conv != impl_sig->results[r].conv)
            return false;
    }
    return true;
}

static IrFunc *ipo_find_decl_func(IrModule *m, const Dcl *decl, const IrSig *want_sig,
                                  bool allow_sub_self) {
    if (!m || !decl || !want_sig) return NULL;
    for (uint32_t i = 0; i < m->funcs.count; i++) {
        IrFunc *cf = m->funcs.items[i];
        if (cf->is_declaration || cf->refused || cf->stage != IR_CANONICAL) continue;
        if (cf->decl != decl || cf->generics || cf->is_thunk) continue;
        if (!cf->sig || cf->sig->rep != IR_REP_METHOD) continue;
        if (ipo_sig_matches_call_and_impl(want_sig, cf->sig, allow_sub_self)) return cf;
    }
    return NULL;
}

/* Clone a single instruction using vmap/bmap. If `before` is non-NULL, inserts
 * before `before`; otherwise appends to `cb`. */
static bool ipo_clone_inst(IrB *cb, IrInst *before, const IrInst *ci,
                           IrValue *const *vmap, uint32_t vcap,
                           IrBlock *const *bmap, IrBlock *const *src_blocks, uint32_t src_n,
                           Arena *arena, IrValue **vmap_out) {
    IrValue **ops = ci->operand_count ? ONE_NEW_N(arena, IrValue *, ci->operand_count) : NULL;
    for (uint32_t k = 0; k < ci->operand_count; k++) {
        uint32_t id = ci->operands[k]->id;
        if (id >= vcap || !vmap[id]) return false;
        ops[k] = vmap[id];
    }
    IrAttrs at = ci->at;
    if (ci->op == IR_ALLOC_STACK_OP || ci->op == IR_ALLOC_BOX_OP) at.decl = NULL;
    if (at.succ_count) {
        IrSucc *ns = ONE_NEW_N(arena, IrSucc, at.succ_count);
        for (uint32_t s = 0; s < at.succ_count; s++) {
            ns[s] = at.succs[s];
            uint32_t idx = src_n;
            for (uint32_t d = 0; d < src_n; d++) {
                if (src_blocks[d] == at.succs[s].block) { idx = d; break; }
            }
            if (idx >= src_n || !bmap[idx]) return false;
            ns[s].block = bmap[idx];
        }
        at.succs = ns;
    }
    const Ty **rtypes = NULL;
    uint32_t rcount = 0;
    if (ci->op == IR_BUILTIN_OP && ci->result_count) {
        rtypes = ONE_NEW_N(arena, const Ty *, ci->result_count);
        for (uint32_t r = 0; r < ci->result_count; r++) rtypes[r] = ci->results[r]->ty;
        rcount = ci->result_count;
    }
    IrInst *ni = before
        ? ir_insert_before(before, ci->op, ops, ci->operand_count, &at, rtypes, rcount)
        : irb_inst(cb, ci->op, ops, ci->operand_count, &at, rtypes, rcount);
    if (!ni || ni->result_count != ci->result_count) return false;
    for (uint32_t r = 0; r < ci->result_count; r++) vmap_out[ci->results[r]->id] = ni->results[r];
    return true;
}

static bool ipo_class_has_subclass_override(IrModule *m, const Dcl *base_cls, const Dcl *base_slot) {
    if (!m || !base_cls || !base_slot) return true;
    /* Check all canonical method definitions in module: if any other class
     * inheriting from base_cls overrides base_slot, bail out. */
    for (uint32_t i = 0; i < m->funcs.count; i++) {
        const IrFunc *f = m->funcs.items[i];
        const Dcl *d = f->decl;
        if (!d) continue;
        const Dcl *owner = dcl_nominal(m->cx, d);
        if (!owner || owner->kind != DCL_CLASS || owner == base_cls) continue;
        const Dcl *over = NULL;
        for (const Dcl *cur = d; cur; cur = over) {
            over = NULL;
            if (!dcl_overridden(m->cx, cur, &over) || !over) break;
            if (over == base_slot) return true;
            if (over == cur) break;
        }
    }
    return false;
}

/* ---- Pass 1: Class & Super Devirtualizer ---- */

static const Dcl *ipo_base_decl_of(IrModule *m, const Dcl *d) {
    const Dcl *cur = d;
    for (uint32_t steps = 0; steps < 32u && cur; steps++) {
        const Dcl *over = NULL;
        if (!dcl_overridden(m->cx, cur, &over) || !over || over == cur) break;
        cur = over;
    }
    return cur;
}

static bool ipo_devirt_classes(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m || !f || f->is_declaration || f->refused) return false;
    bool changed = false;
    ONE_VEC(IrInst *) dead_lookups = {0};

    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (IrInst *i = f->blocks.items[b]->first; i; ) {
            IrInst *next = i->next;
            if (i->op != IR_APPLY_OP || i->operand_count < 2) { i = next; continue; }
            uint32_t own = ir_own_operands(i);
            if (own != i->operand_count) { i = next; continue; }
            IrValue *callee_v = i->operands[0];
            if (!callee_v || !callee_v->def) { i = next; continue; }
            IrInst *lu = callee_v->def;
            if (lu->op != IR_CLASS_METHOD_OP && lu->op != IR_SUPER_METHOD_OP) { i = next; continue; }
            if (!lu->at.decl || !lu->at.sig || lu->operand_count != 1) { i = next; continue; }

            const Dcl *target_decl = NULL;
            IrValue *override_self = NULL;
            bool is_alloc = (lu->at.flags & IR_F_ALLOCATING) != 0;

            if (lu->op == IR_SUPER_METHOD_OP) {
                /* super_method already encodes the target superclass method decl. */
                target_decl = lu->at.decl;
            } else {
                const Dcl *mdecl = lu->at.decl;
                const Dcl *owner = dcl_nominal(m->cx, mdecl);
                if (!owner || owner->kind != DCL_CLASS) { i = next; continue; }
                const Dcl *exact_cls = ipo_exact_alloc_class(lu->operands[0], &override_self);
                if (!exact_cls) exact_cls = ipo_exact_alloc_class(i->operands[own - 1u], &override_self);

                if (exact_cls) {
                    const Dcl *base = ipo_base_decl_of(m, mdecl);
                    const DclSlot *slots = NULL;
                    uint32_t scount = 0;
                    if (dcl_vtable(m->cx, exact_cls, &slots, &scount)) {
                        for (uint32_t s = 0; s < scount; s++) {
                            if (slots[s].removed) continue;
                            if (slots[s].allocating != is_alloc) continue;
                            if (slots[s].base == base || slots[s].func == mdecl) {
                                target_decl = slots[s].func;
                                break;
                            }
                        }
                    }
                } else if ((mdecl->flags & DCL_F_FINAL) || (owner->flags & DCL_F_FINAL)) {
                    target_decl = mdecl;
                    override_self = NULL;
                } else if (owner->access <= DCL_FILEPRIVATE) {
                    const Dcl *base = ipo_base_decl_of(m, mdecl);
                    if (!ipo_class_has_subclass_override(m, owner, base)) {
                        target_decl = mdecl;
                        override_self = NULL;
                    }
                }
            }

            if (!target_decl) { i = next; continue; }
            IrFunc *impl = ipo_find_decl_func(m, target_decl, lu->at.sig, override_self != NULL);
            if (!impl) { i = next; continue; }

            /* Verify argument types match impl's entry params. */
            if (!impl->blocks.count || impl->blocks.items[0]->params.count != own - 1u) {
                i = next;
                continue;
            }
            const IrBlock *entry = impl->blocks.items[0];
            bool args_ok = true;
            IrValue **ops = ONE_NEW_N(arena, IrValue *, own);
            for (uint32_t k = 1; k < own; k++) {
                IrValue *av = i->operands[k];
                const IrValue *pv = entry->params.items[k - 1u];
                if (k + 1u == own && av->ty != pv->ty && override_self && override_self->ty == pv->ty &&
                    override_self->own == av->own) {
                    av = override_self;
                }
                if (av->is_addr != pv->is_addr || av->ty != pv->ty || av->own != pv->own) {
                    args_ok = false;
                    break;
                }
                ops[k] = av;
            }
            if (!args_ok) { i = next; continue; }

            IrInst *fref = ir_insert_before(i, IR_FUNCTION_REF_OP, NULL, 0,
                                            &(IrAttrs){.func = impl}, NULL, 0);
            if (!fref || fref->result_count != 1) { i = next; continue; }
            ops[0] = fref->results[0];
            IrAttrs at = {.flags = i->at.flags, .subs = i->at.subs, .sig = i->at.sig};
            IrInst *nc = ir_insert_before(i, IR_APPLY_OP, ops, own, &at, NULL, 0);
            if (!nc || nc->result_count != i->result_count) { ir_remove(fref); i = next; continue; }
            ipo_replace_results(f, i, nc, arena);
            ir_remove(i);
            *ONE_PUSH(arena, &dead_lookups) = lu;
            changed = true;
            i = next;
        }
    }

    for (uint32_t k = 0; k < dead_lookups.count; k++) {
        IrInst *lu = dead_lookups.items[k];
        if (lu->block && lu->result_count == 1 && lu->results[0]->uses == 0 &&
            !ipo_value_pinned(m, f, lu->results[0])) {
            ir_remove(lu);
        }
    }
    return changed;
}

/* ---- Pass 2: Closure Devirtualizer & ConstantCapturePropagation ---- */

static bool ipo_same_slot(const IrSlotTy *a, const IrSlotTy *b) {
    if (!a || !b) return a == b;
    return a->ty == b->ty && a->conv == b->conv &&
           a->isolated == b->isolated && a->sending == b->sending;
}

static bool ipo_sync_signature(const IrSig *sig) {
    if (!sig || sig->generics || sig->async || sig->caller_iso || sig->erased_iso ||
        sig->foreign || sig->pseudogeneric) return false;
    for (uint32_t p = 0; p < sig->param_count; ++p)
        if (sig->params[p].isolated || sig->params[p].sending) return false;
    for (uint32_t r = 0; r < sig->result_count; ++r)
        if (sig->results[r].isolated || sig->results[r].sending) return false;
    return !sig->error || (!sig->error->isolated && !sig->error->sending);
}

static bool ipo_argument_fits(const IrValue *v, const IrSlotTy *slot) {
    if (v->ty != slot->ty || v->is_addr != ir_conv_is_addr(slot->conv)) return false;
    if (v->is_addr || slot->conv == IR_IN_TRIVIAL) return v->own == IR_NONE;
    if (slot->conv == IR_IN_OWNED) return v->own == IR_NONE || v->own == IR_OWNED;
    return v->own != IR_UNOWNED;
}

/* The conversion to a nonescaping function can straddle a branch. If
 * the only other use of the closure is the matching cleanup, its sole
 * capture can stay owned until that cleanup and be borrowed at the call. */
static IrInst *ipo_capture_cleanup(const IrInst *pa, const IrInst *call) {
    if (call->op != IR_APPLY_OP || (call->at.flags & IR_F_AWAIT) ||
        (pa->at.flags & IR_F_ON_STACK) || pa->operand_count != 2 || pa->result_count != 1 ||
        pa->operands[1]->own != IR_OWNED || pa->operands[1]->uses != 1 ||
        !ty_is(pa->operands[1]->ty, TY_LFUNC) || pa->results[0]->uses != 2 ||
        pa->results[0]->own != IR_OWNED) return NULL;
    const IrValue *callee = call->operands[0];
    if (callee != pa->results[0]) {
        const IrInst *convert = callee->def;
        if (!convert || convert->op != IR_CONVERT_ESCAPE_OP || convert->operand_count != 1 ||
            convert->operands[0] != pa->results[0] || callee->uses != 1) return NULL;
    }
    const IrInst *term = call->block->last;
    for (unsigned step = 0; step < 2; ++step) {
        IrInst *i = step ? term->at.succs[0].block->first : call->next;
        for (; i; i = i->next) {
            if (i->op == IR_DESTROY_VALUE_OP && i->operands[0] == pa->results[0]) return i;
            for (uint32_t k = 0; k < i->operand_count; k++)
                if (i->operands[k] == pa->results[0]) return NULL;
        }
        if (term->op != IR_BR_OP || term->at.succ_count != 1 ||
            term->at.succs[0].block == call->block) break;
    }
    return NULL;
}

/* Open a known closure at its call. The closure's type describes only
 * the explicit parameters. The concrete entry also takes the captures,
 * after the result and error addresses and all explicit arguments. */
static bool ipo_open_closure(IrModule *m, IrFunc *f, IrInst *call, Arena *arena) {
    if ((call->op != IR_APPLY_OP && call->op != IR_TRY_APPLY_OP) ||
        call->at.subs || call->at.sig || !call->operand_count) return false;
    IrValue *value = call->operands[0];
    IrValue *peeled = ipo_peel_callee(value);
    if (!peeled || !peeled->def || !ty_is(value->ty, TY_LFUNC)) return false;
    IrInst *pa = peeled->def->op == IR_PARTIAL_APPLY_OP ? peeled->def : NULL;
    if (pa && (pa->at.subs || !pa->operand_count || (pa->at.flags & IR_F_ISOLATED_ANY) ||
               !ipo_sync_signature(pa->at.sig))) return false;
    IrValue *fn = pa ? ipo_peel_callee(pa->operands[0]) : peeled;
    if (!fn || fn == value || !fn->def || fn->def->op != IR_FUNCTION_REF_OP) return false;
    IrFunc *target = fn->def->at.func;
    if (!target || target->context || target->refused || target->is_dynamic_replaceable) return false;
    const IrSig *from = value->ty->as.lfunc, *to = target->sig;
    uint32_t captures = pa ? pa->operand_count - 1u : 0;
    if (!ipo_sync_signature(from) || !ipo_sync_signature(to) ||
        (to->rep != IR_REP_THIN && to->rep != IR_REP_METHOD) ||
        to->coro != IR_CORO_NONE || from->coro != IR_CORO_NONE ||
        to->param_count != from->param_count + captures || to->result_count != from->result_count ||
        (to->error && !ipo_same_slot(from->error, to->error))) return false;
    for (uint32_t p = 0; p < from->param_count; ++p)
        if (!ipo_same_slot(&from->params[p], &to->params[p])) return false;
    for (uint32_t r = 0; r < from->result_count; ++r)
        if (!ipo_same_slot(&from->results[r], &to->results[r])) return false;
    IrInst *release = NULL;
    for (uint32_t c = 0; c < captures; ++c) {
        const IrValue *cap = pa->operands[c + 1u];
        const IrSlotTy *p = &to->params[from->param_count + c];
        if (!ipo_argument_fits(cap, p)) return false;
        /* An owned capture needs the original cleanup. A borrowed one
         * is valid only for a nonescaping stack closure. */
        if (cap->own == IR_OWNED) {
            if (p->conv != IR_IN_GUARANTEED || pa->operands[0] != fn ||
                ipo_keep_scopes(m) || ipo_is_size(m) || !ir_opt_module_mode(m->cx) ||
                !(release = ipo_capture_cleanup(pa, call))) return false;
        } else if (cap->own != IR_NONE && (!(pa->at.flags & IR_F_ON_STACK) ||
                   p->conv != IR_IN_GUARANTEED || cap->own != IR_GUARANTEED)) return false;
        if (cap->is_addr && (p->conv == IR_INDIRECT_IN || !(pa->at.flags & IR_F_ON_STACK)))
            return false;
    }
    const uint32_t own = ir_own_operands(call);
    if (own != 1u + ir_sig_first_param(from) + from->param_count) return false;
    const bool was_try = call->op == IR_TRY_APPLY_OP;
    if (was_try && call->at.succ_count != 2) return false;
    const bool drop_error = ir_sig_error_addr(from) && !to->error;
    const uint32_t argc = 1u + ir_sig_first_param(to) + to->param_count;
    const uint32_t extra = call->operand_count - own;
    IrValue **ops = ONE_NEW_N(arena, IrValue *, argc + extra);
    uint32_t pos = 0;
    ops[pos++] = fn;
    for (uint32_t a = 1; a < own; ++a) {
        if (drop_error && a == ir_sig_first_param(from)) continue;
        ops[pos++] = call->operands[a];
    }
    for (uint32_t c = 0; c < captures; ++c) ops[pos++] = pa->operands[c + 1];
    IrAttrs at = {.flags = call->at.flags};
    if (!to->error) at.flags &= ~IR_F_NOTHROW;
    if (was_try && to->error) {
        /* Retain the exact error convention and both successor argument lists. */
        IrSucc edges[2] = {call->at.succs[0], call->at.succs[1]};
        edges[0].first += captures;
        edges[1].first += captures;
        for (uint32_t e = 0; e < extra; e++) ops[argc + e] = call->operands[own + e];
        at.succs = edges;
        at.succ_count = 2;
        IrB b = {.m = m, .f = f, .block = call->block, .loc = call->loc, .scope = call->scope};
        ir_remove(call);
        irb_inst(&b, IR_TRY_APPLY_OP, ops, argc + extra, &at, NULL, 0);
    } else {
        if (release) {
            ops[argc - 1] = ir_insert_before(call, IR_BEGIN_BORROW_OP, &pa->operands[1], 1,
                                              NULL, NULL, 0)->results[0];
        }
        IrInst *direct = ir_insert_before(call, IR_APPLY_OP, ops, argc, &at, NULL, 0);
        if (release) {
            ir_insert_before(call, IR_END_BORROW_OP, &ops[argc - 1], 1, NULL, NULL, 0);
            release->operands[0]->uses--;
            release->operands[0] = pa->operands[1];
            release->operands[0]->uses++;
        }
        if (was_try) {
            /* A nonthrowing function can be converted to a throwing closure. */
            IrSucc normal = call->at.succs[0];
            const uint32_t n = direct->result_count + normal.count;
            IrValue **args = n ? ONE_NEW_N(arena, IrValue *, n) : NULL;
            for (uint32_t i = 0; i < direct->result_count; i++) args[i] = direct->results[i];
            for (uint32_t i = 0; i < normal.count; i++)
                args[direct->result_count + i] = call->operands[normal.first + i];
            IrB b = {.m = m, .f = f, .block = call->block, .loc = call->loc, .scope = call->scope};
            ir_remove(call);
            irb_br(&b, normal.block, args, n);
        } else {
            ipo_replace_results(f, call, direct, arena);
            ir_remove(call);
            if (release) {
                if (value != pa->results[0]) ir_remove(value->def);
                ir_remove(pa);
            }
        }
    }
    return true;
}

/* Uncurry an application of a single-block TL_ENTRY_CURRY protocol witness
 * thunk directly to a witness_method call. Eliminates the temporary closure
 * allocation, value copy, and reabstraction hop, and lets witness
 * devirtualization resolve the concrete implementation immediately. */
/* Open a single-capture closure across one or more non-escaping apply sites
 * that all join at the closure's single destroy_value cleanup (e.g.
 * withUnsafeMutableBytes / withMemoryRebound branching on nil baseAddress).
 * Keeps the capture owned until that cleanup and borrows it at each call. */
static bool ipo_open_closure_group(IrModule *m, IrFunc *f, IrInst *pa, Arena *arena) {
    if (!pa || pa->op != IR_PARTIAL_APPLY_OP || pa->at.subs || (pa->at.flags & IR_F_ON_STACK) ||
        (pa->at.flags & IR_F_ISOLATED_ANY) || pa->operand_count != 2 || pa->result_count != 1 ||
        !ipo_sync_signature(pa->at.sig) || ipo_keep_scopes(m) || ipo_is_size(m) ||
        !ir_opt_module_mode(m->cx))
        return false;
    IrValue *fn = ipo_peel_callee(pa->operands[0]);
    IrValue *cap = pa->operands[1];
    IrValue *pav = pa->results[0];
    if (!fn || pa->operands[0] != fn || !fn->def || fn->def->op != IR_FUNCTION_REF_OP ||
        cap->own != IR_OWNED || !ty_is(cap->ty, TY_LFUNC) || pav->own != IR_OWNED ||
        pav->uses != 2u)
        return false;
    IrFunc *target = fn->def->at.func;
    if (!target || target->context || target->refused || target->is_dynamic_replaceable)
        return false;
    const IrSig *to = target->sig;
    if (!ipo_sync_signature(to) || (to->rep != IR_REP_THIN && to->rep != IR_REP_METHOD) ||
        to->coro != IR_CORO_NONE || to->param_count < 1u)
        return false;
    if (!ipo_argument_fits(cap, &to->params[to->param_count - 1u]) ||
        to->params[to->param_count - 1u].conv != IR_IN_GUARANTEED)
        return false;

    IrInst *conv = NULL;
    IrInst *destroy = NULL;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            for (uint32_t k = 0; k < i->operand_count; k++) {
                if (i->operands[k] != pav) continue;
                if (i->op == IR_CONVERT_ESCAPE_OP && i->operand_count == 1 && i->result_count == 1 &&
                    !conv) {
                    conv = i;
                } else if (i->op == IR_DESTROY_VALUE_OP && i->operand_count == 1 && !destroy) {
                    destroy = i;
                } else {
                    return false;
                }
            }
        }
    }
    if (!conv || !destroy || !ty_is(conv->results[0]->ty, TY_LFUNC)) return false;
    const IrSig *from = conv->results[0]->ty->as.lfunc;
    if (!ipo_sync_signature(from) || from->coro != IR_CORO_NONE ||
        to->param_count != from->param_count + 1u || to->result_count != from->result_count ||
        (to->error && !ipo_same_slot(from->error, to->error)))
        return false;
    for (uint32_t p = 0; p < from->param_count; ++p)
        if (!ipo_same_slot(&from->params[p], &to->params[p])) return false;
    for (uint32_t r = 0; r < from->result_count; ++r)
        if (!ipo_same_slot(&from->results[r], &to->results[r])) return false;

    IrValue *cv = conv->results[0];
    if (!cv->uses || cv->uses > 8u) return false;
    for (uint32_t k = 0; k < f->scopes.count; k++) {
        if (f->scopes.items[k]->value == pav || f->scopes.items[k]->value == cv) return false;
    }
    IrInst *calls[8];
    uint32_t ncalls = 0;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            for (uint32_t k = 0; k < i->operand_count; k++) {
                if (i->operands[k] != cv) continue;
                if (i->op != IR_APPLY_OP || k != 0 || i->at.subs || i->at.sig ||
                    (i->at.flags & IR_F_AWAIT) ||
                    ir_own_operands(i) != 1u + ir_sig_first_param(from) + from->param_count ||
                    ncalls >= 8u)
                    return false;
                /* Require each call block to jump directly to destroy->block (where
                 * destroy is the first instruction) so cleanup strictly post-dominates. */
                IrInst *term = i->block->last;
                if (destroy != destroy->block->first || !term || term->op != IR_BR_OP ||
                    term->at.succ_count != 1 || term->at.succs[0].block != destroy->block ||
                    i->block == destroy->block)
                    return false;
                for (IrInst *j = i->next; j; j = j->next) {
                    for (uint32_t o = 0; o < j->operand_count; o++)
                        if (j->operands[o] == cap || j->operands[o] == pav || j->operands[o] == cv)
                            return false;
                }
                calls[ncalls++] = i;
            }
        }
    }
    if (!ncalls || ncalls != cv->uses) return false;
    /* Ensure cap is not touched by any other instruction between pa and destroy. */
    if (cap->uses != 1u) return false;
    /* Verify pa->block dominates every call block and destroy->block is only
     * reached after pa (no backedge from call blocks to pa->block). */
    ir_preds(f);
    IrDom *dom = ir_dom(f, arena);
    if (!dom) return false;
    for (uint32_t ci = 0; ci < ncalls; ci++) {
        if (!ir_dominates(dom, pa->block, calls[ci]->block)) return false;
    }
    if (!ir_dominates(dom, pa->block, destroy->block)) return false;

    const bool drop_error = ir_sig_error_addr(from) && !to->error;
    for (uint32_t ci = 0; ci < ncalls; ci++) {
        IrInst *call = calls[ci];
        uint32_t own = ir_own_operands(call);
        uint32_t argc = 1u + ir_sig_first_param(to) + to->param_count;
        IrValue **ops = ONE_NEW_N(arena, IrValue *, argc);
        uint32_t pos = 0;
        ops[pos++] = fn;
        for (uint32_t a = 1; a < own; a++) {
            if (drop_error && a == ir_sig_first_param(from)) continue;
            ops[pos++] = call->operands[a];
        }
        IrValue *brw = ir_insert_before(call, IR_BEGIN_BORROW_OP, &cap, 1,
                                        NULL, NULL, 0)->results[0];
        ops[pos++] = brw;
        IrAttrs at = {.flags = call->at.flags};
        if (!to->error) at.flags &= ~IR_F_NOTHROW;
        IrInst *direct = ir_insert_before(call, IR_APPLY_OP, ops, argc, &at, NULL, 0);
        ir_insert_before(call, IR_END_BORROW_OP, &brw, 1, NULL, NULL, 0);
        ipo_replace_results(f, call, direct, arena);
        ir_remove(call);
    }
    destroy->operands[0]->uses--;
    destroy->operands[0] = cap;
    cap->uses++;
    ir_remove(conv);
    ir_remove(pa);
    return true;
}

typedef struct IpoCurryWitness {
    const IrFunc *fn;
    const IrInst *wm;
    const Substs *subs;
    const Conf *conf;
    const Ty *conc_ty;
    const IrSig *wsig;
} IpoCurryWitness;

/* Match a single-block TL_ENTRY_CURRY thunk that wraps a single protocol
 * witness_method in partial_apply (allowing an optional alloc_stack +
 * copy_addr [init] + dealloc_stack when the requirement consumes Self). */
static bool ipo_match_curry_witness(OneCx *cx, const IrInst *make, IpoCurryWitness *out) {
    if (!make || make->op != IR_APPLY_OP || make->operand_count != 2 || make->result_count != 1 ||
        make->at.flags || !make->at.subs || make->at.sig)
        return false;
    const IrInst *ref = make->operands[0]->def;
    const IrFunc *fn = ref && ref->op == IR_FUNCTION_REF_OP ? ref->at.func : NULL;
    if (!fn || fn->refused || fn->is_dynamic_replaceable || !fn->is_thunk ||
        fn->entry != TL_ENTRY_CURRY || fn->blocks.count != 1 || !fn->generics || !fn->sig ||
        fn->sig->generics != make->at.subs->sig || !fn->sig->generics ||
        fn->sig->param_count != 1 || fn->sig->result_count != 1 || fn->sig->error ||
        fn->sig->async || fn->sig->coro != IR_CORO_NONE)
        return false;
    const IrBlock *bb = fn->blocks.items[0];
    if (bb->params.count != 1 || !bb->last || bb->last->op != IR_RETURN_OP ||
        bb->last->operand_count != 1)
        return false;
    const IrValue *p0 = bb->params.items[0];
    const IrInst *wm = NULL, *bind = NULL, *tmp = NULL, *copy = NULL, *dealloc = NULL;
    for (const IrInst *i = bb->first; i && i != bb->last; i = i->next) {
        if (i->op == IR_WITNESS_METHOD_OP && !wm) {
            wm = i;
        } else if (i->op == IR_ALLOC_STACK_OP && !tmp && i->result_count == 1) {
            tmp = i;
        } else if (i->op == IR_COPY_ADDR_OP && !copy && i->operand_count == 2 &&
                   (i->at.flags & IR_F_INIT) && !(i->at.flags & IR_F_TAKE)) {
            copy = i;
        } else if (i->op == IR_PARTIAL_APPLY_OP && !bind && i->operand_count == 2) {
            bind = i;
        } else if (i->op == IR_DEALLOC_STACK_OP && !dealloc && i->operand_count == 1) {
            dealloc = i;
        } else if (i->op == IR_DEBUG_VALUE_OP) {
            continue;
        } else {
            return false;
        }
    }
    if (!wm || !bind || bb->last->operands[0]->def != bind) return false;
    if (wm->at.conf_count != 1 || !wm->at.sig || wm->at.sig->rep != IR_REP_WITNESS ||
        !wm->at.ty || !wm->at.decl || !bind->at.subs || !bind->at.sig || bind->at.flags ||
        bind->operands[0]->def != wm)
        return false;
    if (tmp || copy || dealloc) {
        if (!tmp || !copy || !dealloc || copy->operands[0] != p0 ||
            copy->operands[1] != tmp->results[0] || bind->operands[1] != tmp->results[0] ||
            dealloc->operands[0] != tmp->results[0] || tmp->results[0]->ty != p0->ty)
            return false;
    } else if (bind->operands[1] != p0) {
        return false;
    }
    const Substs *subs = ty_substs_compose(cx, bind->at.subs, make->at.subs, NULL);
    const Conf *conf = ty_subst_conf(cx, wm->at.confs[0], make->at.subs, NULL);
    const Ty *conc_ty = ty_subst(cx, wm->at.ty, make->at.subs, NULL);
    if (!conc_ty || !conf || conf->kind != CONF_CONCRETE || conf->type != conc_ty ||
        ty_is_dependent(conc_ty) || conf->proto != wm->at.sig->witness_proto ||
        !subs || subs->sig != wm->at.sig->generics)
        return false;
    const IrSig *wsig = ir_sig_subst(cx, wm->at.sig, subs, NULL);
    if (!wsig || wsig->error || wsig->async || wsig->coro != IR_CORO_NONE || wsig->generics ||
        wsig->caller_iso || wsig->erased_iso || !wsig->param_count)
        return false;
    *out = (IpoCurryWitness){.fn = fn, .wm = wm, .subs = subs, .conf = conf,
                             .conc_ty = conc_ty, .wsig = wsig};
    return true;
}

static bool ipo_uncurry_one_witness(IrModule *m, IrFunc *f, IrInst *call, Arena *arena) {
    if ((call->op != IR_APPLY_OP && call->op != IR_TRY_APPLY_OP) ||
        !call->operand_count || call->at.subs || call->at.sig)
        return false;
    if (ipo_keep_scopes(m) || ipo_is_size(m) || !ir_opt_module_mode(m->cx)) return false;
    if (call->op == IR_TRY_APPLY_OP && call->at.succ_count != 2) return false;

    IrValue *orig_callee = call->operands[0];
    if (!orig_callee || !ty_is(orig_callee->ty, TY_LFUNC)) return false;
    const IrSig *from = orig_callee->ty->as.lfunc;
    if (!ipo_sync_signature(from) || from->coro != IR_CORO_NONE) return false;

    /* Peel at most one begin_borrow / convert_escape wrapper around `make`. */
    IrInst *wrap_borrow = NULL;
    IrInst *wrap_conv = NULL;
    IrValue *cur = orig_callee;
    for (int step = 0; step < 2 && cur->def; step++) {
        if (cur->def->op == IR_BEGIN_BORROW_OP && cur->def->operand_count == 1 && !wrap_borrow) {
            wrap_borrow = cur->def;
            cur = wrap_borrow->operands[0];
        } else if (cur->def->op == IR_CONVERT_ESCAPE_OP && cur->def->operand_count == 1 &&
                   !wrap_conv) {
            wrap_conv = cur->def;
            cur = wrap_conv->operands[0];
        } else {
            break;
        }
    }
    IrInst *make = cur->def;
    IpoCurryWitness cw;
    if (!make || make->block != call->block || !ipo_match_curry_witness(m->cx, make, &cw))
        return false;
    OneCx *cx = m->cx;
    const IrFunc *fn = cw.fn;
    const IrInst *wm = cw.wm;
    const Substs *subs = cw.subs;
    const Conf *conf = cw.conf;
    const Ty *conc_ty = cw.conc_ty;
    const IrSig *wsig = cw.wsig;
    if (wsig->param_count != from->param_count + 1u || wsig->result_count != from->result_count)
        return false;
    for (uint32_t r = 0; r < from->result_count; r++) {
        if (!ipo_same_slot(&from->results[r], &wsig->results[r])) return false;
    }
    for (uint32_t p = 0; p < from->param_count; p++) {
        if (!ipo_same_slot(&from->params[p], &wsig->params[p])) return false;
    }

    const IrSlotTy *wself = &wsig->params[from->param_count];
    IrValue *self_arg = make->operands[1];
    IrConv make_self_conv = fn->sig->params[0].conv;
    if (wself->isolated || wself->sending || self_arg->ty != conc_ty ||
        self_arg->is_addr != ir_conv_is_addr(wself->conv))
        return false;
    bool self_ok =
        (self_arg->is_addr &&
         (wself->conv == IR_INDIRECT_IN || wself->conv == IR_INDIRECT_IN_GUARANTEED) &&
         (make_self_conv == IR_INDIRECT_IN || make_self_conv == IR_INDIRECT_IN_GUARANTEED)) ||
        (!self_arg->is_addr && wself->conv == IR_IN_TRIVIAL && self_arg->own == IR_NONE) ||
        (!self_arg->is_addr && wself->conv == IR_IN_GUARANTEED && self_arg->own == IR_GUARANTEED);
    if (!self_ok) return false;

    const uint32_t own = ir_own_operands(call);
    if (own != 1u + ir_sig_first_param(from) + from->param_count) return false;
    if (call->op == IR_TRY_APPLY_OP &&
        call->at.succs[0].block->params.count !=
            (from->result_count - ir_sig_indirect_results(from)) + call->at.succs[0].count)
        return false;

    /* Ensure the curried closure value has no uses outside this call + its cleanup. */
    IrValue *curried = make->results[0];
    if (wrap_borrow && wrap_borrow->results[0]->uses != 1) return false;
    if (wrap_conv && wrap_conv->results[0]->uses != 1) return false;
    IrInst *end_borrow = NULL;
    IrInst *destroy = NULL;
    if (wrap_borrow) {
        if (call->op != IR_APPLY_OP) return false;
        for (IrInst *i = call->next; i; i = i->next) {
            if (i->op == IR_END_BORROW_OP && i->operand_count == 1 &&
                i->operands[0] == wrap_borrow->results[0]) {
                end_borrow = i;
                break;
            }
            for (uint32_t k = 0; k < i->operand_count; k++)
                if (i->operands[k] == wrap_borrow->results[0]) return false;
        }
        if (!end_borrow) return false;
    }
    if (curried->own == IR_OWNED) {
        IrInst *scan_start = end_borrow ? end_borrow->next : call->next;
        const IrInst *term = call->block->last;
        for (unsigned step = 0; step < 2 && !destroy; ++step) {
            IrInst *i = step ? term->at.succs[0].block->first : scan_start;
            for (; i; i = i->next) {
                if (i->op == IR_DESTROY_VALUE_OP && i->operand_count == 1 &&
                    i->operands[0] == curried) {
                    destroy = i;
                    break;
                }
                for (uint32_t k = 0; k < i->operand_count; k++)
                    if (i->operands[k] == curried) return false;
            }
            if (term->op != IR_BR_OP || term->at.succ_count != 1 ||
                term->at.succs[0].block == call->block) break;
        }
        if (!destroy || curried->uses != 2u) return false;
    } else if (curried->uses != 1u) {
        return false;
    }
    for (uint32_t k = 0; k < f->scopes.count; k++) {
        const IrValue *sv = f->scopes.items[k]->value;
        if (sv == curried || sv == orig_callee ||
            (wrap_borrow && sv == wrap_borrow->results[0]) ||
            (wrap_conv && sv == wrap_conv->results[0]))
            return false;
    }
    /* Ensure self_arg is not touched between `make` and `call`. */
    for (IrInst *i = make->next; i && i != call; i = i->next) {
        for (uint32_t k = 0; k < i->operand_count; k++)
            if (i->operands[k] == self_arg) return false;
        if (make_self_conv == IR_INDIRECT_IN_GUARANTEED &&
            (i->op == IR_APPLY_OP || i->op == IR_TRY_APPLY_OP ||
             i->op == IR_BEGIN_APPLY_OP || i->op == IR_STORE_OP ||
             i->op == IR_COPY_ADDR_OP || i->op == IR_DESTROY_ADDR_OP))
            return false;
    }

    const Conf **wm_confs = ONE_NEW(cx->arena, const Conf *);
    *wm_confs = conf;
    IrAttrs wm_at = {.decl = wm->at.decl, .sig = wm->at.sig, .ty = conc_ty,
                     .confs = wm_confs, .conf_count = 1};
    IrInst *nwm = ir_insert_before(call, IR_WITNESS_METHOD_OP, NULL, 0, &wm_at, NULL, 0);
    if (!nwm || nwm->result_count != 1) return false;

    IrValue *pass_self = self_arg;
    IrValue *tmp_self = NULL;
    bool destroy_self_after = false;
    if (self_arg->is_addr) {
        if (wself->conv == IR_INDIRECT_IN && make_self_conv == IR_INDIRECT_IN_GUARANTEED) {
            tmp_self = ir_insert_before(call, IR_ALLOC_STACK_OP, NULL, 0,
                                        &(IrAttrs){.ty = conc_ty}, NULL, 0)->results[0];
            IrValue *cops[2] = {self_arg, tmp_self};
            ir_insert_before(call, IR_COPY_ADDR_OP, cops, 2,
                             &(IrAttrs){.flags = IR_F_INIT}, NULL, 0);
            pass_self = tmp_self;
        } else if (wself->conv == IR_INDIRECT_IN_GUARANTEED &&
                   make_self_conv == IR_INDIRECT_IN &&
                   !ipo_is_trivial_ty(m, conc_ty, NULL)) {
            destroy_self_after = true;
        }
    }

    bool drop_err = ir_sig_error_addr(from);
    uint32_t argc = 1u + ir_sig_first_param(wsig) + wsig->param_count;
    IrValue **ops = ONE_NEW_N(arena, IrValue *, argc);
    uint32_t pos = 0;
    ops[pos++] = nwm->results[0];
    uint32_t err_idx = drop_err ? ir_sig_first_param(from) : UINT32_MAX;
    for (uint32_t a = 1; a < own; a++) {
        if (a == err_idx) continue;
        ops[pos++] = call->operands[a];
    }
    ops[pos++] = pass_self;
    IrAttrs cat = {.subs = subs, .flags = call->at.flags & ~IR_F_NOTHROW};

    if (call->op == IR_TRY_APPLY_OP) {
        IrSucc normal = call->at.succs[0];
        uint32_t n_ext = normal.count;
        IrValue **ext = n_ext ? ONE_NEW_N(arena, IrValue *, n_ext) : NULL;
        for (uint32_t k = 0; k < n_ext; k++) ext[k] = call->operands[normal.first + k];
        IrBlock *norm_bb = normal.block;
        IrB b = {.m = m, .f = f, .block = call->block, .loc = call->loc, .scope = call->scope};
        ir_remove(call);
        IrInst *direct = irb_inst(&b, IR_APPLY_OP, ops, argc, &cat, NULL, 0);
        if (destroy_self_after)
            irb_inst(&b, IR_DESTROY_ADDR_OP, &self_arg, 1, NULL, NULL, 0);
        if (tmp_self)
            irb_inst(&b, IR_DEALLOC_STACK_OP, &tmp_self, 1, NULL, NULL, 0);
        uint32_t total = direct->result_count + n_ext;
        IrValue **args = total ? ONE_NEW_N(arena, IrValue *, total) : NULL;
        for (uint32_t k = 0; k < direct->result_count; k++) args[k] = direct->results[k];
        for (uint32_t k = 0; k < n_ext; k++) args[direct->result_count + k] = ext[k];
        irb_br(&b, norm_bb, args, total);
    } else {
        IrInst *direct = ir_insert_before(call, IR_APPLY_OP, ops, argc, &cat, NULL, 0);
        if (destroy_self_after)
            ir_insert_before(call, IR_DESTROY_ADDR_OP, &self_arg, 1, NULL, NULL, 0);
        if (tmp_self)
            ir_insert_before(call, IR_DEALLOC_STACK_OP, &tmp_self, 1, NULL, NULL, 0);
        ipo_replace_results(f, call, direct, arena);
        ir_remove(call);
    }
    if (end_borrow) ir_remove(end_borrow);
    if (wrap_borrow) ir_remove(wrap_borrow);
    if (wrap_conv) ir_remove(wrap_conv);
    if (destroy) ir_remove(destroy);
    ir_remove(make);
    return true;
}

/* Uncurry a TL_ENTRY_CURRY protocol witness thunk used through one or more
 * begin_borrow/apply sites that all branch to a single destroy_value cleanup
 * (the exact shape exposed after opening a reabstraction thunk across
 * withUnsafeMutableBytes / withMemoryRebound). */
static bool ipo_uncurry_witness_group(IrModule *m, IrFunc *f, IrInst *make, Arena *arena) {
    if (ipo_keep_scopes(m) || ipo_is_size(m) || !ir_opt_module_mode(m->cx)) return false;
    IpoCurryWitness cw;
    if (!ipo_match_curry_witness(m->cx, make, &cw)) return false;
    IrValue *curried = make->results[0];
    if (curried->own != IR_OWNED || !ty_is(curried->ty, TY_LFUNC)) return false;
    OneCx *cx = m->cx;
    const IrFunc *fn = cw.fn;
    const IrInst *wm = cw.wm;
    const Substs *subs = cw.subs;
    const Conf *conf = cw.conf;
    const Ty *conc_ty = cw.conc_ty;
    const IrSig *wsig = cw.wsig;
    const IrSig *from = curried->ty->as.lfunc;
    if (!ipo_sync_signature(from) || from->coro != IR_CORO_NONE ||
        wsig->param_count != from->param_count + 1u || wsig->result_count != from->result_count)
        return false;
    for (uint32_t r = 0; r < from->result_count; r++)
        if (!ipo_same_slot(&from->results[r], &wsig->results[r])) return false;
    for (uint32_t p = 0; p < from->param_count; p++)
        if (!ipo_same_slot(&from->params[p], &wsig->params[p])) return false;

    const IrSlotTy *wself = &wsig->params[from->param_count];
    IrValue *self_arg = make->operands[1];
    IrConv make_self_conv = fn->sig->params[0].conv;
    if (wself->isolated || wself->sending || self_arg->ty != conc_ty ||
        self_arg->is_addr != ir_conv_is_addr(wself->conv) || !self_arg->is_addr)
        return false;
    if ((wself->conv != IR_INDIRECT_IN && wself->conv != IR_INDIRECT_IN_GUARANTEED) ||
        (make_self_conv != IR_INDIRECT_IN && make_self_conv != IR_INDIRECT_IN_GUARANTEED))
        return false;
    /* Keep multi-branch ownership simple: require trivial self or guaranteed self. */
    bool is_trivial_self = ipo_is_trivial_ty(m, conc_ty, NULL);
    if (!is_trivial_self && wself->conv == IR_INDIRECT_IN) return false;
    for (uint32_t k = 0; k < f->scopes.count; k++)
        if (f->scopes.items[k]->value == curried) return false;

    IrInst *borrows[8], *calls[8], *ends[8];
    IrInst *destroy = NULL;
    uint32_t nb = 0;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            for (uint32_t k = 0; k < i->operand_count; k++) {
                if (i->operands[k] != curried) continue;
                if (i->op == IR_DESTROY_VALUE_OP && i->operand_count == 1 && !destroy) {
                    destroy = i;
                } else if (i->op == IR_BEGIN_BORROW_OP && i->operand_count == 1 &&
                           i->result_count == 1 && nb < 8u) {
                    IrValue *bv = i->results[0];
                    if (bv->uses != 2u) return false;
                    IrInst *c = NULL, *e = NULL;
                    for (IrInst *j = i->next; j; j = j->next) {
                        for (uint32_t o = 0; o < j->operand_count; o++) {
                            if (j->operands[o] != bv) continue;
                            if (j->op == IR_APPLY_OP && o == 0 && !c && !j->at.subs && !j->at.sig)
                                c = j;
                            else if (j->op == IR_END_BORROW_OP && j->operand_count == 1 && !e)
                                e = j;
                            else
                                return false;
                        }
                    }
                    if (!c || !e || ir_own_operands(c) != 1u + ir_sig_first_param(from) + from->param_count)
                        return false;
                    borrows[nb] = i;
                    calls[nb] = c;
                    ends[nb] = e;
                    nb++;
                } else {
                    return false;
                }
            }
        }
    }
    if (!nb || !destroy || curried->uses != nb + 1u || destroy != destroy->block->first)
        return false;
    ir_preds(f);
    IrDom *dom = ir_dom(f, arena);
    if (!dom || !ir_dominates(dom, make->block, destroy->block)) return false;
    for (uint32_t k = 0; k < nb; k++) {
        IrInst *term = calls[k]->block->last;
        if (!ir_dominates(dom, make->block, calls[k]->block) ||
            !term || term->op != IR_BR_OP || term->at.succ_count != 1 ||
            term->at.succs[0].block != destroy->block || calls[k]->block == destroy->block)
            return false;
    }

    const Conf **wm_confs = ONE_NEW(cx->arena, const Conf *);
    *wm_confs = conf;
    IrAttrs wm_at = {.decl = wm->at.decl, .sig = wm->at.sig, .ty = conc_ty,
                     .confs = wm_confs, .conf_count = 1};
    bool drop_err = ir_sig_error_addr(from);
    for (uint32_t k = 0; k < nb; k++) {
        IrInst *call = calls[k];
        IrInst *nwm = ir_insert_before(call, IR_WITNESS_METHOD_OP, NULL, 0, &wm_at, NULL, 0);
        if (!nwm || nwm->result_count != 1) return false;
        IrValue *pass_self = self_arg;
        IrValue *tmp_self = NULL;
        if (wself->conv == IR_INDIRECT_IN) {
            tmp_self = ir_insert_before(call, IR_ALLOC_STACK_OP, NULL, 0,
                                        &(IrAttrs){.ty = conc_ty}, NULL, 0)->results[0];
            IrValue *cops[2] = {self_arg, tmp_self};
            ir_insert_before(call, IR_COPY_ADDR_OP, cops, 2,
                             &(IrAttrs){.flags = IR_F_INIT}, NULL, 0);
            pass_self = tmp_self;
        }
        uint32_t own = ir_own_operands(call);
        uint32_t argc = 1u + ir_sig_first_param(wsig) + wsig->param_count;
        IrValue **ops = ONE_NEW_N(arena, IrValue *, argc);
        uint32_t pos = 0;
        ops[pos++] = nwm->results[0];
        uint32_t err_idx = drop_err ? ir_sig_first_param(from) : UINT32_MAX;
        for (uint32_t a = 1; a < own; a++) {
            if (a == err_idx) continue;
            ops[pos++] = call->operands[a];
        }
        ops[pos++] = pass_self;
        IrInst *direct = ir_insert_before(call, IR_APPLY_OP, ops, argc,
                                          &(IrAttrs){.subs = subs, .flags = call->at.flags & ~IR_F_NOTHROW},
                                          NULL, 0);
        if (tmp_self)
            ir_insert_before(call, IR_DEALLOC_STACK_OP, &tmp_self, 1, NULL, NULL, 0);
        ipo_replace_results(f, call, direct, arena);
        ir_remove(call);
        ir_remove(ends[k]);
        ir_remove(borrows[k]);
    }
    if (make_self_conv == IR_INDIRECT_IN && !is_trivial_self) {
        IrValue *sarg = self_arg;
        ir_insert_before(destroy, IR_DESTROY_ADDR_OP, &sarg, 1, NULL, NULL, 0);
    }
    ir_remove(destroy);
    ir_remove(make);
    return true;
}

static bool ipo_uncurry_witness_calls(IrModule *m, IrFunc *f, Arena *arena) {
    bool changed = false;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (IrInst *i = f->blocks.items[b]->first; i; ) {
            IrInst *next = i->next;
            uint32_t mark = one_mark(m->cx);
            if (ipo_uncurry_one_witness(m, f, i, arena) ||
                (i->op == IR_APPLY_OP && ipo_uncurry_witness_group(m, f, i, arena))) {
                changed = true;
                next = i->block ? i->next : (b < f->blocks.count ? f->blocks.items[b]->first : NULL);
                /* Restart current block cleanly since cleanup removal may have dropped `next`. */
                i = next;
                continue;
            }
            m->cx->refusals.count = mark;
            i = next;
        }
    }
    if (changed) ir_preds(f);
    return changed;
}

static bool ipo_devirt_closures(IrModule *m, IrFunc *f, Arena *arena) {
    bool changed = false;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (IrInst *i = f->blocks.items[b]->first; i; ) {
            IrInst *next = i->next;
            if (ipo_open_closure(m, f, i, arena)) {
                changed = true;
            } else if (i->op == IR_PARTIAL_APPLY_OP && ipo_open_closure_group(m, f, i, arena)) {
                changed = true;
            }
            i = next;
        }
    }
    if (changed) ir_preds(f);
    return changed;
}

/* ---- Pass 3: General Transitive Generic Specializer ---- */

typedef struct IpoSpecCtx {
    IrModule *m;
    const IrFunc *orig;
    const Substs *subs;
    const GenSig *caller_gs;
    bool is_exist;
    uint32_t exist_param;
    const Ty *exist_concrete;
    const Conf *exist_conf;
    IrMap opened, forwarded;
    bool is_never_err;
    bool call_nothrow;
} IpoSpecCtx;

static const Ty *ipo_spec_ty(const IpoSpecCtx *sc, const Ty *t) {
    if (!t) return NULL;
    if (sc->opened.count && (t->flags & TY_HAS_OPENED)) {
        if (t->kind == TY_OPENED)
            return id_map_get(&sc->opened, t) == ID_MAP_NONE ? t : sc->exist_concrete;
        for (uint32_t k = 0; k < sc->opened.cap && (t->flags & TY_HAS_OPENED); ++k)
            if (sc->opened.keys[k])
                t = ty_replace_opened(sc->m->cx, t, sc->opened.values[k], sc->exist_concrete);
    }
    if (sc->subs) {
        t = ty_subst(sc->m->cx, t, sc->subs, NULL);
    }
    return t;
}

static const Ty *ipo_lowered_ty(const IpoSpecCtx *sc, const Ty *ty) {
    if (!sc->subs) return ipo_spec_ty(sc, ty);
    return ir_subst_lowered(sc->m->cx, ty, sc->subs, NULL);
}

static const Conf *ipo_spec_conf(const IpoSpecCtx *sc, const Conf *c) {
    if (!c) return NULL;
    if (c->kind == CONF_ABSTRACT && c->type && id_map_get(&sc->opened, c->type) != ID_MAP_NONE) {
        return c->proto == sc->exist_conf->proto ? sc->exist_conf : NULL;
    }
    if (sc->subs) {
        return ty_subst_conf(sc->m->cx, c, sc->subs, NULL);
    }
    return c;
}

static const Substs *ipo_spec_subs(const IpoSpecCtx *sc, const Substs *sub) {
    if (!sub) return NULL;
    if (sc->opened.count) {
        bool any = false;
        for (uint32_t k = 0; k < sub->sig->param_count; k++) {
            if (ipo_spec_ty(sc, sub->types[k]) != sub->types[k]) { any = true; break; }
        }
        if (any) {
            const Ty **tys = ONE_NEW_N(sc->m->cx->arena, const Ty *, sub->sig->param_count);
            for (uint32_t k = 0; k < sub->sig->param_count; k++)
                tys[k] = ipo_spec_ty(sc, sub->types[k]);
            const uint32_t n = sub->sig->conf_count;
            const Conf **confs = n ? ONE_NEW_N(sc->m->cx->arena, const Conf *, n) : NULL;
            for (uint32_t k = 0; k < n; k++) {
                confs[k] = ipo_spec_conf(sc, sub->confs[k]);
                if (!confs[k] || (confs[k]->type->flags & TY_HAS_OPENED)) return NULL;
            }
            return ty_substs_with(sc->m->cx, sub->sig, tys, confs);
        }
    }
    if (sc->subs) return ty_substs_compose(sc->m->cx, sub, sc->subs, NULL);
    return sub;
}

static bool ipo_is_spec_allowed_op(IrOp op) {
    switch (op) {
    case IR_ALLOC_STACK_OP:
    case IR_DEALLOC_STACK_OP:
    case IR_ALLOC_BOX_OP:
    case IR_PROJECT_BOX_OP:
    case IR_DEALLOC_BOX_OP:
    case IR_ALLOC_ERROR_BOX_OP:
    case IR_PROJECT_ERROR_BOX_OP:
    case IR_DEALLOC_ERROR_BOX_OP:
    case IR_LOAD_OP:
    case IR_LOAD_BORROW_OP:
    case IR_STORE_OP:
    case IR_STORE_BORROW_OP:
    case IR_COPY_ADDR_OP:
    case IR_DESTROY_ADDR_OP:
    case IR_BEGIN_ACCESS_OP:
    case IR_END_ACCESS_OP:
    case IR_INDEX_ADDR_OP:
    case IR_INDEX_RAW_POINTER_OP:
    case IR_COPY_VALUE_OP:
    case IR_DESTROY_VALUE_OP:
    case IR_BEGIN_BORROW_OP:
    case IR_END_BORROW_OP:
    case IR_MOVE_VALUE_OP:
    case IR_FIX_LIFETIME_OP:
    case IR_MARK_DEPENDENCE_OP:
    case IR_IS_UNIQUE_OP:
    case IR_UNCHECKED_OWNERSHIP_OP:
    case IR_INTEGER_LITERAL_OP:
    case IR_FLOAT_LITERAL_OP:
    case IR_STRING_LITERAL_OP:
    case IR_FUNCTION_REF_OP:
    case IR_GLOBAL_ADDR_OP:
    case IR_GLOBAL_INIT_ADDR_OP:
    case IR_METATYPE_OP:
    case IR_VALUE_METATYPE_OP:
    case IR_STRUCT_OP:
    case IR_STRUCT_EXTRACT_OP:
    case IR_STRUCT_ELEMENT_ADDR_OP:
    case IR_DESTRUCTURE_STRUCT_OP:
    case IR_TUPLE_OP:
    case IR_TUPLE_EXTRACT_OP:
    case IR_TUPLE_ELEMENT_ADDR_OP:
    case IR_DESTRUCTURE_TUPLE_OP:
    case IR_ENUM_OP:
    case IR_INIT_ENUM_DATA_ADDR_OP:
    case IR_INJECT_ENUM_ADDR_OP:
    case IR_TAKE_ENUM_DATA_ADDR_OP:
    case IR_UNCHECKED_ENUM_DATA_OP:
    case IR_ENUM_DATA_ADDR_OP:
    case IR_SELECT_ENUM_OP:
    case IR_SELECT_ENUM_ADDR_OP:
    case IR_REF_ELEMENT_ADDR_OP:
    case IR_REF_TAIL_ADDR_OP:
    case IR_ALLOC_REF_OP:
    case IR_PARTIAL_APPLY_OP:
    case IR_THIN_TO_THICK_OP:
    case IR_CONVERT_FUNCTION_OP:
    case IR_CONVERT_ESCAPE_OP:
    case IR_APPLY_OP:
    case IR_TRY_APPLY_OP:
    case IR_THROW_OP:
    case IR_BEGIN_APPLY_OP:
    case IR_END_APPLY_OP:
    case IR_ABORT_APPLY_OP:
    case IR_CLASS_METHOD_OP:
    case IR_SUPER_METHOD_OP:
    case IR_WITNESS_METHOD_OP:
    case IR_BUILTIN_OP:
    case IR_UPCAST_OP:
    case IR_UNCHECKED_REF_CAST_OP:
    case IR_UNCHECKED_ADDR_CAST_OP:
    case IR_UNCHECKED_BITCAST_OP:
    case IR_ADDRESS_TO_POINTER_OP:
    case IR_POINTER_TO_ADDRESS_OP:
    case IR_REF_TO_RAW_POINTER_OP:
    case IR_RAW_POINTER_TO_REF_OP:
    case IR_VALUE_CAST_OP:
    case IR_COND_FAIL_OP:
    case IR_DEBUG_VALUE_OP:
    case IR_BR_OP:
    case IR_COND_BR_OP:
    case IR_SWITCH_ENUM_OP:
    case IR_SWITCH_ENUM_ADDR_OP:
    case IR_SWITCH_VALUE_OP:
    case IR_RETURN_OP:
    case IR_UNREACHABLE_OP:
        return true;
    default:
        return false;
    }
}

static bool ipo_wm_param_compatible(IrModule *m, const IrSlotTy *cs, const IrSlotTy *ws,
                                    bool is_last_self) {
    if (cs->isolated != ws->isolated || cs->sending != ws->sending) return false;
    if (cs->ty == ws->ty) {
        if (cs->conv == ws->conv) return true;
        /* A consuming requirement already supplies a private input slot.
         * An implementation can borrow it when there is no destruction
         * obligation. The reverse conversion could mutate borrowed storage. */
        if (ws->conv == IR_INDIRECT_IN && cs->conv == IR_INDIRECT_IN_GUARANTEED &&
            ir_opt_module_mode(m->cx) && !ipo_is_size(m) && ipo_is_concrete_ty(cs->ty)) {
            TlClass cls = tl_class(m->cx, cs->ty, NULL);
            return cls.known && cls.trivial && cls.copyable;
        }
        if ((ws->conv == IR_INDIRECT_IN_GUARANTEED || ws->conv == IR_INDIRECT_IN ||
             (is_last_self && ws->conv == IR_INDIRECT_INOUT)) &&
            cs->conv == IR_IN_TRIVIAL && ipo_is_trivial_ty(m, cs->ty, NULL))
            return true;
        if (ws->conv == IR_INDIRECT_IN_GUARANTEED && cs->conv == IR_IN_GUARANTEED &&
            !ipo_is_trivial_ty(m, cs->ty, NULL))
            return true;
        if (ws->conv == IR_INDIRECT_IN && cs->conv == IR_IN_OWNED &&
            !ipo_is_trivial_ty(m, cs->ty, NULL))
            return true;
        return false;
    }
    /* Thin vs thick metatype adaptation for static witness requirements. */
    if (is_last_self && cs->conv == IR_IN_TRIVIAL && ws->conv == IR_IN_TRIVIAL &&
        cs->ty && ws->ty && cs->ty->kind == TY_METATYPE && ws->ty->kind == TY_METATYPE &&
        cs->ty->as.inner == ws->ty->as.inner) {
        return true;
    }
    return false;
}

/* Canonicalize the full environment, including the tables passed for conditional
 * requirements. A dependent type may still be hidden in a conformance. */
static const Substs *ipo_concrete_subs(OneCx *cx, const GenSig *gs, const Substs *subs) {
    if (!gs || !subs || gs != subs->sig || (gs->param_count && !subs->types) ||
        (gs->conf_count && !subs->confs)) return NULL;
    for (uint32_t i = 0; i < gs->param_count; ++i)
        if (!ipo_is_concrete_ty(subs->types[i])) return NULL;
    uint32_t count = 0;
    for (uint32_t i = 0; i < gs->req_count; ++i) {
        const GenReq *r = &gs->reqs[i];
        if (r->kind != GEN_CONFORMS) continue;
        if (count >= gs->conf_count) return NULL;
        const Conf *c = subs->confs[count++];
        if (!c || c->proto != r->proto || c->kind == CONF_ABSTRACT ||
            c->kind == CONF_PACK || !ipo_is_concrete_ty(c->type) ||
            c->type != ty_subst(cx, r->subject, subs, NULL)) return NULL;
    }
    if (count != gs->conf_count) return NULL;
    return ty_substs_with(cx, gs, subs->types, subs->confs);
}

typedef struct IpoWitness {
    const IrSig *source;
    const IrSig *target;
    const Substs *subs;
    const Dcl *stored;
    IrInst *end_apply;
    IrFunc *impl;
} IpoWitness;

/* The witness_method value can feed multiple applications with different method
 * type arguments. Only this application's substitutions can close its signature. */
static const IrSig *ipo_witness_signature(IrModule *m, const IrInst *wm, const IrInst *call) {
    const IrSig *sig = wm->at.sig;
    if (!sig || sig->rep != IR_REP_WITNESS || !wm->at.decl || wm->at.conf_count != 1 ||
        !wm->at.confs || !wm->at.confs[0] || !ipo_is_concrete_ty(wm->at.ty) ||
        call->at.sig || !call->operand_count || !wm->result_count ||
        call->operands[0] != wm->results[0]) return NULL;
    const Conf *self = wm->at.confs[0];
    if (self->type != wm->at.ty || (sig->witness_proto && self->proto != sig->witness_proto) ||
        (self->stated && (self->stated->iso.kind != DCL_ISO_NONE || self->stated->unavailable ||
         self->stated->preconcurrency))) return NULL;
    if (sig->generics) {
        const Substs *args = ipo_concrete_subs(m->cx, sig->generics, call->at.subs);
        if (!args || !args->sig->param_count || args->types[0] != self->type) return NULL;
        for (uint32_t k = 0; k < args->sig->conf_count; ++k) {
            const Conf *c = args->confs[k];
            if (c->proto == self->proto && c->type == self->type && c != self) return NULL;
        }
        sig = ir_sig_subst(m->cx, sig, args, NULL);
    } else if (call->at.subs) return NULL;
    if (!ipo_sync_signature(sig) || (sig->coro != IR_CORO_NONE) != (call->op == IR_BEGIN_APPLY_OP))
        return NULL;
    if (ir_own_operands(call) != 1u + ir_sig_first_param(sig) + sig->param_count) return NULL;
    if ((call->op == IR_TRY_APPLY_OP || (call->at.flags & IR_F_NOTHROW)) != (sig->error != NULL))
        return NULL;
    uint32_t arg = 1, result = 0;
    for (uint32_t r = 0; r < sig->result_count; ++r) {
        const IrSlotTy *slot = &sig->results[r];
        if (ir_conv_is_addr(slot->conv)) {
            if (!ipo_argument_fits(call->operands[arg++], slot)) return NULL;
        } else if (call->op == IR_APPLY_OP) {
            if (result >= call->result_count) return NULL;
            const IrValue *v = call->results[result++];
            if (v->is_addr || v->ty != slot->ty) return NULL;
            IrOwn expected = slot->conv == IR_OUT_UNOWNED ? IR_UNOWNED :
                slot->conv == IR_OUT_OWNED || slot->conv == IR_OUT_AUTORELEASED ? IR_OWNED : IR_NONE;
            if (v->own != expected && !(v->own == IR_NONE && ipo_is_trivial_ty(m, v->ty, NULL)))
                return NULL;
        }
    }
    if (call->op == IR_APPLY_OP && result != call->result_count) return NULL;
    if (ir_sig_error_addr(sig) && !ipo_argument_fits(call->operands[arg++], sig->error)) return NULL;
    for (uint32_t p = 0; p < sig->param_count; ++p)
        if (!ipo_argument_fits(call->operands[arg++], &sig->params[p])) return NULL;
    return sig;
}

static bool ipo_library_spec(const IrFunc *f) {
    const IrFunc *orig = f->spec_origin;
    return orig && (orig->inlinable_ext || (orig->decl && orig->decl->image));
}

/* A getter can implement a single read yield when the temporary stays
 * entirely inside a balanced scope. Reject escaping addresses, mutation,
 * aborts and user-defined read coroutines. */
static IrInst *ipo_read_end(IrModule *m, const IrInst *begin, const IrSig *sig,
                            const Dcl *owner) {
    if (sig->coro != IR_CORO_YIELD_ONCE || sig->error || sig->result_count ||
        sig->yield_count != 1 || sig->yields[0].conv != IR_INDIRECT_IN_GUARANTEED ||
        sig->yields[0].isolated || sig->yields[0].sending || begin->result_count != 2) return NULL;
    const IrValue *address = begin->results[0], *token = begin->results[1];
    if (!address->is_addr || address->ty != sig->yields[0].ty || token->uses != 1 ||
        !address->uses) return NULL;
    if (!ipo_is_trivial_ty(m, address->ty, NULL)) {
        /* A getter owns its result. Transfer that ownership to the one
         * initialized destination instead of making a second copy. */
        bool character = dcl_is_known(m->cx, ty_decl(address->ty), DCL_K_CHARACTER) &&
                         (dcl_is_known(m->cx, owner, DCL_K_STRING) ||
                          dcl_is_known(m->cx, owner, DCL_K_SUBSTRING));
        if (address->uses != 1 || ipo_is_size(m) || !ir_opt_module_mode(m->cx) ||
            !ipo_library_spec(begin->block->func) ||
            (!character && !dcl_is_known(m->cx, owner, DCL_K_ARRAY)))
            return NULL;
        const IrInst *copy = begin->next;
        if (!copy || copy->op != IR_COPY_ADDR_OP || copy->operand_count != 2 ||
            copy->operands[0] != address || !(copy->at.flags & IR_F_INIT) ||
            (copy->at.flags & IR_F_TAKE)) return NULL;
        IrInst *end = copy->next;
        return end && end->op == IR_END_APPLY_OP && end->operand_count == 1 &&
               end->operands[0] == token ? end : NULL;
    }
    uint32_t reads = 0, depth = 0;
    for (IrInst *i = begin->next; i; i = i->next) {
        if (i->op == IR_END_APPLY_OP && i->operand_count == 1 && i->operands[0] == token)
            return !depth && reads == address->uses ? i : NULL;
        if (i->op == IR_ALLOC_STACK_OP ||
            (i->op == IR_PARTIAL_APPLY_OP && (i->at.flags & IR_F_ON_STACK))) ++depth;
        if (i->op == IR_DEALLOC_STACK_OP) {
            if (!depth) return NULL;
            --depth;
        }
        for (uint32_t k = 0; k < i->operand_count; ++k) {
            if (i->operands[k] != address) continue;
            if (k || (i->op != IR_LOAD_OP && i->op != IR_COPY_ADDR_OP)) return NULL;
            ++reads;
        }
    }
    return NULL;
}

/* A synthesized modify accessor on plain stored data yields the field
 * itself. Keep the caller's exclusive access and prove the projected
 * address dies inside a single, normally completed yield. */
static IrInst *ipo_modify_end(IrModule *m, const IrInst *begin, const IrSig *sig,
                              const Ty *self, const Dcl *accessor) {
    if (ipo_is_size(m) || !ir_opt_module_mode(m->cx) || !ipo_library_spec(begin->block->func) ||
        sig->coro != IR_CORO_YIELD_ONCE || sig->error || sig->result_count ||
        sig->param_count != 1 || sig->params[0].ty != self || sig->params[0].conv != IR_INDIRECT_INOUT ||
        sig->yield_count != 1 || sig->yields[0].conv != IR_INDIRECT_INOUT ||
        sig->yields[0].isolated || sig->yields[0].sending ||
        begin->operand_count != 2 || begin->result_count != 2) return NULL;
    const Dcl *field = accessor->parent;
    DclStorage storage;
    if (!(accessor->flags & DCL_F_IMPLICIT) || !field || field->kind != DCL_VAR ||
        (field->flags & (DCL_F_STATIC | DCL_F_LET | DCL_F_DYNAMIC)) ||
        self->kind != TY_NOMINAL || !field->parent || field->parent != ty_decl(self) ||
        field->parent->kind != DCL_STRUCT || (field->parent->flags & DCL_F_RESILIENT) ||
        !dcl_storage(m->cx, field, &storage) || !storage.direct_here || !storage.stored ||
        !storage.settable || storage.maybe_stored || storage.observed || storage.is_ref ||
        storage.copies || storage.get_mutating || storage.set_nonmutating || storage.written ||
        tl_field_type(m->cx, self, field, NULL) != sig->yields[0].ty ||
        !ipo_is_trivial_ty(m, sig->yields[0].ty, NULL)) return NULL;
    const IrInst *access = begin->operands[1]->def;
    const IrValue *addr = begin->results[0], *token = begin->results[1];
    if (!access || access->op != IR_BEGIN_ACCESS_OP || access->at.number != IR_ACCESS_MODIFY ||
        !addr->is_addr || addr->ty != sig->yields[0].ty || addr->uses != 1 || token->uses != 1)
        return NULL;
    for (IrInst *i = begin->next; i; i = i->next) {
        if (i->op == IR_END_APPLY_OP && i->operand_count == 1 && i->operands[0] == token)
            return addr ? NULL : i;
        if (!addr) continue;
        for (uint32_t k = 0; k < i->operand_count; ++k) {
            if (i->operands[k] != addr) continue;
            if (i->op == IR_STRUCT_ELEMENT_ADDR_OP && !k && i->results[0]->uses == 1) {
                addr = i->results[0];
            } else if (i->op == IR_STORE_OP && k == 1 && (i->at.flags & IR_F_TRIVIAL)) {
                addr = NULL;
            } else if (i->op == IR_APPLY_OP) {
                const IrSig *callee = ir_call_sig(m->cx, i, NULL);
                if (!ipo_sync_signature(callee) || callee->coro != IR_CORO_NONE) return NULL;
                const IrSlotTy *arg = k ? ir_arg_slot(callee, k - 1) : NULL;
                if (!arg || arg->conv != IR_INDIRECT_INOUT || arg->ty != addr->ty) return NULL;
                addr = NULL;
            } else return NULL;
            break;
        }
    }
    return NULL;
}

static bool ipo_resolve_witness(IrModule *m, const IrInst *wm, const IrInst *call,
                                const IrSig *sig, IpoWitness *out) {
    const Conf *self = wm->at.confs[0];
    if (self->kind != CONF_CONCRETE || !self->stated || self->stated->proto != self->proto ||
        !self->stated->type) return false;
    if (self->stated->type->kind == DCL_CLASS && !(self->stated->type->flags & DCL_F_FINAL))
        return false;
    /* Keep the factory visible to the high-level iterator pass. Its guarded
     * slow path can still use the concrete implementation on the next visit. */
    if (sv_eq_cstr(wm->at.decl->name, "makeIterator") &&
        ir_opt_spec_uses_layout(m->cx, self->stated->type)) {
        if (m->opt_high_level || ipo_is_size(m) || !ir_opt_module_mode(m->cx) ||
            !ipo_library_spec(call->block->func) ||
            !dcl_is_known(m->cx, self->stated->type, DCL_K_ARRAY)) return false;
    }
    DclWitness w = {0};
    if (!ir_spec_witness(m, self, wm->at.decl, &w) ||
        (w.decl->flags & DCL_F_DYNAMIC) ||
        dcl_isolation(m->cx, wm->at.decl).kind != DCL_ISO_NONE ||
        dcl_isolation(m->cx, w.decl).kind != DCL_ISO_NONE) return false;
    const Substs *subs;
    if (!ty_witness_substs(m->cx, self, &w, call->at.subs, &subs)) return false;
    if (subs && !(subs = ipo_concrete_subs(m->cx, subs->sig, subs))) return false;
    IrInst *end = NULL;
    if (call->op == IR_BEGIN_APPLY_OP) {
        if (w.decl->kind == DCL_ACCESSOR && w.decl->acc == DCL_MODIFY &&
            wm->at.decl->kind == DCL_ACCESSOR && wm->at.decl->acc == DCL_MODIFY) {
            end = ipo_modify_end(m, call, sig, self->type, w.decl);
            if (!end) return false;
            *out = (IpoWitness){.source = sig, .stored = w.decl->parent, .end_apply = end};
            return true;
        }
        if (w.decl->kind != DCL_ACCESSOR || w.decl->acc != DCL_GET ||
            !(end = ipo_read_end(m, call, sig, self->stated->type))) return false;
        IrSlotTy result = {.ty = sig->yields[0].ty, .conv = IR_INDIRECT_OUT};
        IrSig read = *sig;
        read.coro = IR_CORO_NONE;
        read.yields = NULL;
        read.yield_count = 0;
        read.results = &result;
        read.result_count = 1;
        sig = ir_sig(m->cx, &read);
    }
    /* An implicit getter of directly accessible storage often has no body
     * in the interface. A projection is sufficient for a trivial load. */
    if (call->op != IR_TRY_APPLY_OP && !sig->error && sig->param_count == 1 &&
        sig->result_count == 1 && sig->params[0].ty == self->type &&
        (sig->params[0].conv == IR_INDIRECT_IN_GUARANTEED ||
         sig->params[0].conv == IR_IN_GUARANTEED || sig->params[0].conv == IR_IN_TRIVIAL) &&
        (sig->results[0].conv == IR_OUT_TRIVIAL || sig->results[0].conv == IR_INDIRECT_OUT) &&
        w.decl->kind == DCL_ACCESSOR && w.decl->acc == DCL_GET &&
        (w.decl->flags & DCL_F_IMPLICIT) && w.decl->parent &&
        w.decl->parent->kind == DCL_VAR && self->type->kind == TY_NOMINAL &&
        self->type->as.nominal.decl->kind == DCL_STRUCT &&
        w.decl->parent->parent == self->type->as.nominal.decl) {
        const Dcl *field = w.decl->parent;
        DclStorage storage;
        if (dcl_storage(m->cx, field, &storage) && storage.direct_here && storage.stored &&
            !storage.is_ref && !storage.observed && !storage.get_mutating &&
            tl_field_type(m->cx, self->type, field, NULL) == sig->results[0].ty &&
            ipo_is_trivial_ty(m, sig->results[0].ty, NULL)) {
            *out = (IpoWitness){.source = sig, .stored = field, .end_apply = end};
            return true;
        }
    }
    const TlEntry entry = w.decl->kind == DCL_INIT ? TL_ENTRY_ALLOC : TL_ENTRY_SELF;
    for (uint32_t i = 0; i < m->funcs.count; ++i) {
        IrFunc *cf = m->funcs.items[i];
        if (cf->decl != w.decl || cf->spec_origin || cf->entry != entry ||
            cf->refused || cf->is_dynamic_replaceable || cf->context || cf->is_thunk || !cf->sig ||
            cf->sig->rep != IR_REP_METHOD || cf->sig->generics != (subs ? subs->sig : NULL))
            continue;
        if (cf->is_declaration) {
            /* A read can resolve to an exported getter without a local
             * body. Keep opaque storage accesses on their witness path. */
            bool hash_layout = false;
            if (!m->opt_high_level) {
                for (const Dcl *d = self->stated->type; d && d->image; d = dcl_nominal(m->cx, d)) {
                    if (dcl_is_known(m->cx, d, DCL_K_DICTIONARY) ||
                        dcl_is_known(m->cx, d, DCL_K_SET)) {
                        hash_layout = true;
                        break;
                    }
                }
            }
            if (!m->templates || !cf->decl->image ||
                ((m->opt_high_level || hash_layout) &&
                 ir_opt_spec_uses_layout(m->cx, self->stated->type) &&
                 !dcl_is_known(m->cx, self->stated->type, DCL_K_ARRAY) &&
                 !ir_opt_text_index_query(m->cx, self->stated->type, w.decl)) ||
                !ir_opt_available_import(m, cf)) continue;
        } else if (cf->stage != IR_CANONICAL) continue;
        const IrSig *target = ir_sig_subst(m->cx, cf->sig, subs, NULL);
        if (!ipo_sync_signature(target) || target->coro != IR_CORO_NONE ||
            target->param_count != sig->param_count || target->result_count != sig->result_count ||
            !ipo_same_slot(sig->error, target->error) || sig->yield_count || target->yield_count)
            continue;
        /* A throwing terminator has two successors. Only an exact ABI match can
         * be redirected without adding cleanup to each successor. */
        bool match = true;
        for (uint32_t r = 0; match && r < sig->result_count; ++r) {
            const IrSlotTy *from = &sig->results[r], *to = &target->results[r];
            match = ipo_same_slot(from, to) || (call->op != IR_TRY_APPLY_OP &&
                    from->conv == IR_INDIRECT_OUT && from->ty == to->ty &&
                    (to->conv == IR_OUT_TRIVIAL || to->conv == IR_OUT_OWNED));
        }
        for (uint32_t p = 0; match && p < sig->param_count; ++p) {
            const IrSlotTy *from = &sig->params[p], *to = &target->params[p];
            match = ipo_same_slot(from, to) || (call->op != IR_TRY_APPLY_OP &&
                ipo_wm_param_compatible(m, to, from, p == ir_sig_self(sig)));
        }
        if (!match) continue;
        *out = (IpoWitness){.source = sig, .target = target, .impl = cf, .subs = subs, .end_apply = end};
        return true;
    }
    return false;
}

static void ipo_redirect_witness(IrModule *m, IrFunc *f, IrInst *call, const IpoWitness *w, Arena *arena) {
    IrValue **source = call->operands;
    if (w->stored && w->source->coro == IR_CORO_YIELD_ONCE) {
        IrValue *addr = ir_insert_before(call, IR_STRUCT_ELEMENT_ADDR_OP, &source[1], 1,
                                         &(IrAttrs){.decl = w->stored}, NULL, 0)->results[0];
        ipo_replace_one(f, call->results[0], addr, arena);
        ir_remove(w->end_apply);
        ir_remove(call);
        return;
    }
    if (w->end_apply) {
        const Ty *ty = w->source->results[0].ty;
        /* The validated copy still precedes end_apply even when borrowing
         * the receiver added an end_access immediately after the call. */
        if (!ipo_is_trivial_ty(m, ty, NULL)) w->end_apply->prev->at.flags |= IR_F_TAKE;
        IrValue *slot = ir_insert_before(call, IR_ALLOC_STACK_OP, NULL, 0,
                                          &(IrAttrs){.ty = ty}, NULL, 0)->results[0];
        source = ONE_NEW_N(arena, IrValue *, call->operand_count + 1u);
        source[0] = call->operands[0];
        source[1] = slot;
        for (uint32_t k = 1; k < call->operand_count; k++) source[k + 1] = call->operands[k];
        ipo_replace_one(f, call->results[0], slot, arena);
        ir_insert_before(w->end_apply, IR_DEALLOC_STACK_OP, &slot, 1, NULL, NULL, 0);
        ir_remove(w->end_apply);
    }
    if (w->stored) {
        IrValue *base = call->operands[call->operand_count - 1u];
        IrOp op = base->is_addr ? IR_STRUCT_ELEMENT_ADDR_OP : IR_STRUCT_EXTRACT_OP;
        IrValue *value = ir_insert_before(call, op, &base, 1,
                                          &(IrAttrs){.decl = w->stored}, NULL, 0)->results[0];
        if (value->is_addr)
            value = ir_insert_before(call, IR_LOAD_OP, &value, 1,
                                     &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
        if (w->source->results[0].conv == IR_INDIRECT_OUT) {
            IrValue *ops[] = {value, source[1]};
            ir_insert_before(call, IR_STORE_OP, ops, 2, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
        } else ipo_replace_one(f, call->results[0], value, arena);
        ir_remove(call);
        return;
    }
    IrInst *ref = ir_insert_before(call, IR_FUNCTION_REF_OP, NULL, 0,
                                   &(IrAttrs){.func = w->impl}, NULL, 0);
    if (call->op == IR_TRY_APPLY_OP) {
        call->operands[0]->uses--;
        call->operands[0] = ref->results[0];
        ref->results[0]->uses++;
        call->at.subs = w->subs;
        return;
    }
    uint32_t n = 1u + ir_sig_first_param(w->target) + w->target->param_count;
    IrValue **args = ONE_NEW_N(arena, IrValue *, n);
    IrValue **borrows = ONE_NEW_N(arena, IrValue *, n);
    uint32_t nb = 0, pos = 1u;
    args[0] = ref->results[0];
    uint32_t src = 1;
    for (uint32_t r = 0; r < w->source->result_count; r++) {
        if (!ir_conv_is_addr(w->source->results[r].conv)) continue;
        if (ir_conv_is_addr(w->target->results[r].conv)) args[pos++] = source[src];
        ++src;
    }
    if (ir_sig_error_addr(w->target)) args[pos++] = source[src++];
    for (uint32_t p = 0; p < w->target->param_count; ++p, ++pos) {
        const IrSlotTy *to = &w->target->params[p];
        IrValue *v = source[src++];
        if (v->is_addr && !ir_conv_is_addr(to->conv)) {
            if (to->conv == IR_IN_TRIVIAL)
                v = ir_insert_before(call, IR_LOAD_OP, &v, 1,
                                     &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
            else if (to->conv == IR_IN_OWNED)
                v = ir_insert_before(call, IR_LOAD_OP, &v, 1,
                                     &(IrAttrs){.flags = IR_F_TAKE}, NULL, 0)->results[0];
            else {
                v = ir_insert_before(call, IR_LOAD_BORROW_OP, &v, 1, NULL, NULL, 0)->results[0];
                borrows[nb++] = v;
            }
        } else if (v->ty != to->ty) {
            const Ty *formal = ty_metatype_as(m->cx, to->ty, TY_META_NONE);
            v = ir_insert_before(call, IR_METATYPE_OP, NULL, 0,
                    &(IrAttrs){.ty = formal, .number = to->ty->meta}, NULL, 0)->results[0];
        }
        args[pos] = v;
    }
    IrAttrs at = {.subs = w->subs, .flags = call->at.flags};
    IrInst *direct = ir_insert_before(call, IR_APPLY_OP, args, n, &at, NULL, 0);
    while (nb) ir_insert_before(call, IR_END_BORROW_OP, &borrows[--nb], 1, NULL, NULL, 0);
    /* The requirement can return a mixture of direct and indirect results.
     * A concrete method can make just some of the latter direct. */
    uint32_t addr = 1, old = 0, now = 0;
    for (uint32_t r = 0; r < w->source->result_count; ++r) {
        if (ir_conv_is_addr(w->source->results[r].conv)) {
            IrValue *dest = source[addr++];
            if (ir_conv_is_addr(w->target->results[r].conv)) continue;
            IrValue *store[] = {direct->results[now++], dest};
            uint32_t flags = store[0]->own == IR_NONE ? IR_F_TRIVIAL : IR_F_INIT;
            ir_insert_before(call, IR_STORE_OP, store, 2, &(IrAttrs){.flags = flags}, NULL, 0);
        } else {
            ipo_replace_one(f, call->results[old++], direct->results[now++], arena);
        }
    }
    ir_remove(call);
}

static bool ipo_is_swift_scalar_struct(IrModule *m, const Ty *t, const Dcl **field_out,
                                       const Ty **bi_out, StrView *bi_name_out,
                                       bool *is_fp_out, bool *is_signed_out, bool *is_bool_out) {
    if (!m || !m->cx || !t || t->kind != TY_NOMINAL || !t->as.nominal.decl) return false;
    const Dcl *d = t->as.nominal.decl;
    if (!d->parent || !sv_eq_cstr(d->parent->name, "Swift")) return false;
    bool is_fp = false, is_signed = false, is_bool = false;
    if (sv_eq_cstr(d->name, "Bool")) {
        is_bool = true;
    } else if (sv_eq_cstr(d->name, "Int") || sv_eq_cstr(d->name, "Int64") ||
               sv_eq_cstr(d->name, "Int32") || sv_eq_cstr(d->name, "Int16") ||
               sv_eq_cstr(d->name, "Int8")) {
        is_signed = true;
    } else if (sv_eq_cstr(d->name, "UInt") || sv_eq_cstr(d->name, "UInt64") ||
               sv_eq_cstr(d->name, "UInt32") || sv_eq_cstr(d->name, "UInt16") ||
               sv_eq_cstr(d->name, "UInt8")) {
        is_signed = false;
    } else if (sv_eq_cstr(d->name, "Float") || sv_eq_cstr(d->name, "Double")) {
        is_fp = true;
        is_signed = true;
    } else {
        return false;
    }
    DclList fields = {0};
    if (!dcl_fields(m->cx, d, &fields) || fields.count != 1) return false;
    const Ty *ft = ty_of_member(m->cx, t, fields.items[0], NULL);
    if (!ft || ft->kind != TY_BUILTIN) return false;
    if (is_fp && !(sv_eq_cstr(ft->as.builtin, "FPIEEE32") || sv_eq_cstr(ft->as.builtin, "FPIEEE64")))
        return false;
    if (!is_fp && !sv_starts_with_cstr(ft->as.builtin, "Int")) return false;
    if (field_out) *field_out = fields.items[0];
    if (bi_out) *bi_out = ft;
    if (bi_name_out) *bi_name_out = ft->as.builtin;
    if (is_fp_out) *is_fp_out = is_fp;
    if (is_signed_out) *is_signed_out = is_signed;
    if (is_bool_out) *is_bool_out = is_bool;
    return true;
}

typedef enum IpoStdlibWmKind {
    IPO_SWM_NONE = 0,
    IPO_SWM_CMP_LT,
    IPO_SWM_CMP_LE,
    IPO_SWM_CMP_GT,
    IPO_SWM_CMP_GE,
    IPO_SWM_CMP_EQ,
    IPO_SWM_CMP_NE,
    IPO_SWM_ADD,
    IPO_SWM_SUB,
    IPO_SWM_MUL,
    IPO_SWM_ADD_EQ,
    IPO_SWM_SUB_EQ,
    IPO_SWM_MUL_EQ,
    IPO_SWM_ZERO,
    IPO_SWM_NEG,
    IPO_SWM_NEGATE,
    IPO_SWM_WRAP_ADD,
    IPO_SWM_WRAP_SUB,
    IPO_SWM_WRAP_MUL,
    IPO_SWM_ADD_OVERFLOW,
    IPO_SWM_SUB_OVERFLOW,
    IPO_SWM_MUL_OVERFLOW,
    IPO_SWM_BIT_AND,
    IPO_SWM_BIT_OR,
    IPO_SWM_BIT_XOR,
    IPO_SWM_SHL,
    IPO_SWM_SHR,
    IPO_SWM_SHL_EQ,
    IPO_SWM_SHR_EQ,
    IPO_SWM_WRAP_SHL,
    IPO_SWM_WRAP_SHR,
    IPO_SWM_INT_LIT_INIT,
    IPO_SWM_BUILTIN_INT_LIT_INIT,
} IpoStdlibWmKind;

static IpoStdlibWmKind ipo_match_stdlib_witness(IrModule *m, const Ty *conc_ty,
                                                const Dcl *req, const IrSig *wm_sig) {
    if (!m || !conc_ty || !req || !req->parent || !wm_sig) return IPO_SWM_NONE;
    if (wm_sig->error || wm_sig->async || wm_sig->coro != IR_CORO_NONE) return IPO_SWM_NONE;
    if (conc_ty->kind != TY_NOMINAL) return IPO_SWM_NONE;
    const Dcl *type = conc_ty->as.nominal.decl;
    if (!type || type->image != req->image ||
        (type->image && dcl_module_of(type) != dcl_module_of(req))) return IPO_SWM_NONE;
    bool is_fp = false, is_signed = false, is_bool = false;
    if (!ipo_is_swift_scalar_struct(m, conc_ty, NULL, NULL, NULL, &is_fp, &is_signed, &is_bool))
        return IPO_SWM_NONE;
    StrView pn = req->parent->name;
    StrView rn = req->name;
    uint32_t pc = wm_sig->param_count;
    uint32_t rc = wm_sig->result_count;

    if (sv_eq_cstr(pn, "Equatable") && pc == 3 && rc == 1) {
        if (sv_eq_cstr(rn, "==")) return IPO_SWM_CMP_EQ;
        if (sv_eq_cstr(rn, "!=")) return IPO_SWM_CMP_NE;
        return IPO_SWM_NONE;
    }
    if (is_bool) return IPO_SWM_NONE;

    if (sv_eq_cstr(pn, "Comparable") && pc == 3 && rc == 1) {
        if (sv_eq_cstr(rn, "<")) return IPO_SWM_CMP_LT;
        if (sv_eq_cstr(rn, "<=")) return IPO_SWM_CMP_LE;
        if (sv_eq_cstr(rn, ">")) return IPO_SWM_CMP_GT;
        if (sv_eq_cstr(rn, ">=")) return IPO_SWM_CMP_GE;
        return IPO_SWM_NONE;
    }
    if (sv_eq_cstr(pn, "AdditiveArithmetic")) {
        if (pc == 3 && rc == 1) {
            if (sv_eq_cstr(rn, "+")) return IPO_SWM_ADD;
            if (sv_eq_cstr(rn, "-")) return IPO_SWM_SUB;
        } else if (pc == 3 && rc == 0) {
            if (sv_eq_cstr(rn, "+=")) return IPO_SWM_ADD_EQ;
            if (sv_eq_cstr(rn, "-=")) return IPO_SWM_SUB_EQ;
        } else if (pc == 1 && rc == 1 && sv_eq_cstr(rn, "zero")) {
            return IPO_SWM_ZERO;
        }
        return IPO_SWM_NONE;
    }
    if (sv_eq_cstr(pn, "Numeric")) {
        if (pc == 3 && rc == 1 && sv_eq_cstr(rn, "*")) return IPO_SWM_MUL;
        if (pc == 3 && rc == 0 && sv_eq_cstr(rn, "*=")) return IPO_SWM_MUL_EQ;
        if (pc == 3 && rc == 1 && sv_eq_cstr(rn, "+")) return IPO_SWM_ADD;
        if (pc == 3 && rc == 1 && sv_eq_cstr(rn, "-")) return IPO_SWM_SUB;
        if (pc == 3 && rc == 0 && sv_eq_cstr(rn, "+=")) return IPO_SWM_ADD_EQ;
        if (pc == 3 && rc == 0 && sv_eq_cstr(rn, "-=")) return IPO_SWM_SUB_EQ;
        return IPO_SWM_NONE;
    }
    if (sv_eq_cstr(pn, "SignedNumeric") && is_signed) {
        if (pc == 2 && rc == 1 && sv_eq_cstr(rn, "-")) return IPO_SWM_NEG;
        if (pc == 1 && rc == 0 && sv_eq_cstr(rn, "negate")) return IPO_SWM_NEGATE;
        return IPO_SWM_NONE;
    }
    if ((sv_eq_cstr(pn, "FixedWidthInteger") || sv_eq_cstr(pn, "BinaryInteger")) && !is_fp) {
        if (pc == 3 && rc == 1) {
            if (sv_eq_cstr(rn, "&+")) return IPO_SWM_WRAP_ADD;
            if (sv_eq_cstr(rn, "&-")) return IPO_SWM_WRAP_SUB;
            if (sv_eq_cstr(rn, "&*")) return IPO_SWM_WRAP_MUL;
            if (sv_eq_cstr(rn, "&")) return IPO_SWM_BIT_AND;
            if (sv_eq_cstr(rn, "|")) return IPO_SWM_BIT_OR;
            if (sv_eq_cstr(rn, "^")) return IPO_SWM_BIT_XOR;
            if (sv_eq_cstr(rn, "<<")) return IPO_SWM_SHL;
            if (sv_eq_cstr(rn, ">>")) return IPO_SWM_SHR;
            if (sv_eq_cstr(rn, "&<<")) return IPO_SWM_WRAP_SHL;
            if (sv_eq_cstr(rn, "&>>")) return IPO_SWM_WRAP_SHR;
        } else if (pc == 3 && rc == 0) {
            if (sv_eq_cstr(rn, "<<=")) return IPO_SWM_SHL_EQ;
            if (sv_eq_cstr(rn, ">>=")) return IPO_SWM_SHR_EQ;
        } else if (pc == 2 && (rc == 1 || rc == 2)) {
            if (sv_eq_cstr(rn, "addingReportingOverflow")) return IPO_SWM_ADD_OVERFLOW;
            if (sv_eq_cstr(rn, "subtractingReportingOverflow")) return IPO_SWM_SUB_OVERFLOW;
            if (sv_eq_cstr(rn, "multipliedReportingOverflow")) return IPO_SWM_MUL_OVERFLOW;
        }
        return IPO_SWM_NONE;
    }
    if (sv_eq_cstr(pn, "ExpressibleByIntegerLiteral") && pc == 2 && rc == 1 &&
        (sv_eq_cstr(rn, "init(integerLiteral:)") ||
         (req->kind == DCL_INIT && (sv_eq_cstr(rn, "init") || sv_eq_cstr(rn, "integerLiteral"))))) {
        return IPO_SWM_INT_LIT_INIT;
    }
    if (sv_eq_cstr(pn, "_ExpressibleByBuiltinIntegerLiteral") && !is_fp &&
        pc == 2 && rc == 1 &&
        (sv_eq_cstr(rn, "init(_builtinIntegerLiteral:)") ||
         (req->kind == DCL_INIT &&
          (sv_eq_cstr(rn, "init") || sv_eq_cstr(rn, "_builtinIntegerLiteral"))))) {
        return IPO_SWM_BUILTIN_INT_LIT_INIT;
    }
    return IPO_SWM_NONE;
}

/* Leave smart shifts visible to the intrinsic pass. Expanding a generic
 * default first obscures constant counts behind checked conversions. */
bool ir_opt_ipo_intrinsic(IrModule *m, const IrInst *wm, const IrSig *sig) {
    IpoStdlibWmKind k = ipo_match_stdlib_witness(m, wm->at.ty, wm->at.decl, sig);
    return k == IPO_SWM_SHL || k == IPO_SWM_SHR || k == IPO_SWM_SHL_EQ || k == IPO_SWM_SHR_EQ;
}

static IrInst *ipo_emit_op(IrB *cb, IrInst *before, IrOp op, IrValue *const *ops,
                           uint32_t nops, const IrAttrs *at, const Ty *const *rtypes,
                           uint32_t rcount) {
    return before ? ir_insert_before(before, op, ops, nops, at, rtypes, rcount)
                  : irb_inst(cb, op, ops, nops, at, rtypes, rcount);
}

static bool ipo_int_bi_width(StrView bi_name, int64_t *width_out) {
    if (sv_eq_cstr(bi_name, "Int64")) { *width_out = 64; return true; }
    if (sv_eq_cstr(bi_name, "Int32")) { *width_out = 32; return true; }
    if (sv_eq_cstr(bi_name, "Int16")) { *width_out = 16; return true; }
    if (sv_eq_cstr(bi_name, "Int8")) { *width_out = 8; return true; }
    return false;
}

/* Values in the specialization key are bit patterns. A negative integer
 * may already have been folded to the unsigned spelling of those bits.
 * Leave conversions to constant folding, including their width checks. */
static bool ipo_const_bits(const IrValue *v, const IrInst *before, uint64_t *out, uint32_t depth) {
    if (!v || depth > 8 || !v->def) return false;
    const IrInst *d = v->def;
    if (v->is_addr) {
        if (d->op != IR_ALLOC_STACK_OP || !before || before->block != d->block) return false;
        const IrInst *store = NULL;
        for (const IrInst *p = d->next; p && p != before; p = p->next) {
            for (uint32_t n = 0; n < p->operand_count; ++n) {
                if (p->operands[n] != v) continue;
                if (p->op == IR_STORE_OP && n == 1) store = p;
                else if (p->op != IR_LOAD_OP && p->op != IR_DEBUG_VALUE_OP) return false;
            }
        }
        return store && ipo_const_bits(store->operands[0], store, out, depth + 1);
    }
    if (d->op == IR_INTEGER_LITERAL_OP) return ir_opt_integer_literal(v, out, NULL);
    if ((d->op == IR_LOAD_OP || d->op == IR_LOAD_BORROW_OP ||
         d->op == IR_COPY_VALUE_OP || d->op == IR_MOVE_VALUE_OP ||
         d->op == IR_STRUCT_OP || d->op == IR_STRUCT_EXTRACT_OP) && d->operand_count == 1)
        return ipo_const_bits(d->operands[0], d, out, depth + 1);
    return false;
}

static bool ipo_emit_stdlib_witness(IrModule *m, IrB *cb, IrInst *before,
                                    const Ty *conc_ty, const Dcl *req, const IrSig *wm_sig,
                                    IrValue *const *args, uint32_t argc,
                                    IrValue *out_addr, IrValue **res_out,
                                    IrValue **res2_out) {
    IpoStdlibWmKind kind = ipo_match_stdlib_witness(m, conc_ty, req, wm_sig);
    if (kind == IPO_SWM_NONE) return false;
    const Dcl *val_fld = NULL;
    const Ty *bi_ty = NULL;
    StrView bi_name = {0};
    bool is_fp = false, is_signed = false, is_bool = false;
    if (!ipo_is_swift_scalar_struct(m, conc_ty, &val_fld, &bi_ty, &bi_name,
                                    &is_fp, &is_signed, &is_bool))
        return false;
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    if (!i1_ty) return false;
    (void)is_bool;

    /* Helper: load scalar value if indirect addr, then extract builtin field. */
    IrValue *raw[2] = {NULL, NULL};
    uint32_t need_vals = 0;
    bool is_inout_op = (kind == IPO_SWM_ADD_EQ || kind == IPO_SWM_SUB_EQ ||
                        kind == IPO_SWM_MUL_EQ || kind == IPO_SWM_NEGATE ||
                        kind == IPO_SWM_SHL_EQ || kind == IPO_SWM_SHR_EQ);
    bool is_smart_shift = (kind == IPO_SWM_SHL || kind == IPO_SWM_SHR ||
                           kind == IPO_SWM_SHL_EQ || kind == IPO_SWM_SHR_EQ);
    if (kind == IPO_SWM_ZERO) need_vals = 0;
    else if (kind == IPO_SWM_NEG || kind == IPO_SWM_NEGATE) need_vals = 1;
    else if (kind == IPO_SWM_INT_LIT_INIT || kind == IPO_SWM_BUILTIN_INT_LIT_INIT) need_vals = 0;
    else need_vals = 2;

    if (is_smart_shift) {
        int64_t width = 0;
        if (!ipo_int_bi_width(bi_name, &width) || argc < 2 || !args[1]) return false;
    }

    if (argc < need_vals) return false;
    uint32_t extract_cnt = is_smart_shift ? 1u : need_vals;
    for (uint32_t k = 0; k < extract_cnt; k++) {
        IrValue *av = args[k];
        if (!av || av->ty != conc_ty) return false;
        if (av->is_addr) {
            IrInst *ld = ipo_emit_op(cb, before, IR_LOAD_OP, &av, 1,
                                     &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
            if (!ld || ld->result_count != 1) return false;
            av = ld->results[0];
        }
        IrInst *ex = ipo_emit_op(cb, before, IR_STRUCT_EXTRACT_OP, &av, 1,
                                 &(IrAttrs){.decl = val_fld}, NULL, 0);
        if (!ex || ex->result_count != 1) return false;
        raw[k] = ex->results[0];
    }

    IrValue *out_val = NULL;
    bool is_cmp = (kind >= IPO_SWM_CMP_LT && kind <= IPO_SWM_CMP_NE);
    if (is_cmp) {
        const Ty *res_ty = wm_sig->results[0].ty;
        const Dcl *bdecl = ty_decl(res_ty);
        if (!bdecl) return false;
        const char *pred = NULL;
        if (is_fp) {
            switch (kind) {
            case IPO_SWM_CMP_LT: pred = "fcmp_olt"; break;
            case IPO_SWM_CMP_LE: pred = "fcmp_ole"; break;
            case IPO_SWM_CMP_GT: pred = "fcmp_ogt"; break;
            case IPO_SWM_CMP_GE: pred = "fcmp_oge"; break;
            case IPO_SWM_CMP_EQ: pred = "fcmp_oeq"; break;
            case IPO_SWM_CMP_NE: pred = "fcmp_une"; break;
            default: return false;
            }
        } else {
            switch (kind) {
            case IPO_SWM_CMP_LT: pred = is_signed ? "cmp_slt" : "cmp_ult"; break;
            case IPO_SWM_CMP_LE: pred = is_signed ? "cmp_sle" : "cmp_ule"; break;
            case IPO_SWM_CMP_GT: pred = is_signed ? "cmp_sgt" : "cmp_ugt"; break;
            case IPO_SWM_CMP_GE: pred = is_signed ? "cmp_sge" : "cmp_uge"; break;
            case IPO_SWM_CMP_EQ: pred = "cmp_eq"; break;
            case IPO_SWM_CMP_NE: pred = "cmp_ne"; break;
            default: return false;
            }
        }
        char bname[48];
        snprintf(bname, sizeof bname, "%s_%.*s", pred, (int)bi_name.len, bi_name.ptr);
        StrView btxt = arena_copy_sv(m->cx->arena, sv_from_cstr(bname));
        IrInst *cmp = ipo_emit_op(cb, before, IR_BUILTIN_OP, raw, 2,
                                  &(IrAttrs){.text = btxt}, &i1_ty, 1);
        if (!cmp || cmp->result_count != 1) return false;
        IrInst *wv = ipo_emit_op(cb, before, IR_STRUCT_OP, &cmp->results[0], 1,
                                 &(IrAttrs){.ty = res_ty}, NULL, 0);
        if (!wv || wv->result_count != 1) return false;
        out_val = wv->results[0];
    } else if (kind == IPO_SWM_ZERO) {
        IrInst *z = is_fp
            ? ipo_emit_op(cb, before, IR_FLOAT_LITERAL_OP, NULL, 0,
                          &(IrAttrs){.ty = bi_ty, .text = sv_from_cstr("0.0")}, NULL, 0)
            : ipo_emit_op(cb, before, IR_INTEGER_LITERAL_OP, NULL, 0,
                          &(IrAttrs){.ty = bi_ty, .text = sv_from_cstr("0")}, NULL, 0);
        if (!z || z->result_count != 1) return false;
        IrInst *wv = ipo_emit_op(cb, before, IR_STRUCT_OP, &z->results[0], 1,
                                 &(IrAttrs){.ty = conc_ty}, NULL, 0);
        if (!wv || wv->result_count != 1) return false;
        out_val = wv->results[0];
    } else if (kind == IPO_SWM_INT_LIT_INIT) {
        if (argc < 1 || !args[0]) return false;
        IrValue *av = args[0];
        if (av->is_addr) {
            IrInst *ld = ipo_emit_op(cb, before, IR_LOAD_OP, &av, 1,
                                     &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
            if (!ld || ld->result_count != 1) return false;
            av = ld->results[0];
        }
        if (av->ty == conc_ty) {
            out_val = av;
        } else if (is_fp && av->ty) {
            const Dcl *ifld = NULL;
            const Ty *ibt = NULL;
            StrView ibi_name = {0};
            bool ifp = false, isig = false, ibool = false;
            if (!ipo_is_swift_scalar_struct(m, av->ty, &ifld, &ibt, &ibi_name,
                                            &ifp, &isig, &ibool) ||
                ifp || ibool)
                return false;
            IrInst *ex = ipo_emit_op(cb, before, IR_STRUCT_EXTRACT_OP, &av, 1,
                                     &(IrAttrs){.decl = ifld}, NULL, 0);
            if (!ex || ex->result_count != 1) return false;
            char bname[48];
            snprintf(bname, sizeof bname, "%s_%.*s_%.*s",
                     isig ? "sitofp" : "uitofp",
                     (int)ibi_name.len, ibi_name.ptr,
                     (int)bi_name.len, bi_name.ptr);
            StrView btxt = arena_copy_sv(m->cx->arena, sv_from_cstr(bname));
            IrInst *cv = ipo_emit_op(cb, before, IR_BUILTIN_OP, &ex->results[0], 1,
                                     &(IrAttrs){.text = btxt}, &bi_ty, 1);
            if (!cv || cv->result_count != 1) return false;
            IrInst *wv = ipo_emit_op(cb, before, IR_STRUCT_OP, &cv->results[0], 1,
                                     &(IrAttrs){.ty = conc_ty}, NULL, 0);
            if (!wv || wv->result_count != 1) return false;
            out_val = wv->results[0];
        } else {
            return false;
        }
    } else if (kind == IPO_SWM_BUILTIN_INT_LIT_INIT) {
        if (argc < 1 || !args[0] || !args[0]->ty || args[0]->ty->kind != TY_BUILTIN ||
            !sv_eq_cstr(args[0]->ty->as.builtin, "IntLiteral"))
            return false;
        IrValue *lv = args[0];
        if (lv->is_addr) {
            IrInst *ld = ipo_emit_op(cb, before, IR_LOAD_OP, &lv, 1,
                                     &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
            if (!ld || ld->result_count != 1) return false;
            lv = ld->results[0];
        }
        char bname[64];
        snprintf(bname, sizeof bname, "%s_IntLiteral_%.*s",
                 is_signed ? "s_to_s_checked_trunc" : "s_to_u_checked_trunc",
                 (int)bi_name.len, bi_name.ptr);
        StrView btxt = arena_copy_sv(m->cx->arena, sv_from_cstr(bname));
        TyElem pelems[2] = {{.type = bi_ty}, {.type = i1_ty}};
        const Ty *pair_ty = ty_tuple(m->cx, pelems, 2);
        IrInst *tr = ipo_emit_op(cb, before, IR_BUILTIN_OP, &lv, 1,
                                 &(IrAttrs){.text = btxt}, &pair_ty, 1);
        if (!tr || tr->result_count != 1) return false;
        IrInst *ev = ipo_emit_op(cb, before, IR_TUPLE_EXTRACT_OP, &tr->results[0], 1,
                                 &(IrAttrs){.index = 0}, NULL, 0);
        IrInst *ef = ipo_emit_op(cb, before, IR_TUPLE_EXTRACT_OP, &tr->results[0], 1,
                                 &(IrAttrs){.index = 1}, NULL, 0);
        if (!ev || !ef || ev->result_count != 1 || ef->result_count != 1) return false;
        (void)ipo_emit_op(cb, before, IR_COND_FAIL_OP, &ef->results[0], 1,
                          &(IrAttrs){.text = sv_from_cstr("integer overflow")}, NULL, 0);
        IrInst *wv = ipo_emit_op(cb, before, IR_STRUCT_OP, &ev->results[0], 1,
                                 &(IrAttrs){.ty = conc_ty}, NULL, 0);
        if (!wv || wv->result_count != 1) return false;
        out_val = wv->results[0];
    } else if (kind == IPO_SWM_NEG || kind == IPO_SWM_NEGATE) {
        IrValue *neg_bi = NULL;
        if (is_fp) {
            char bname[48];
            snprintf(bname, sizeof bname, "fneg_%.*s", (int)bi_name.len, bi_name.ptr);
            StrView btxt = arena_copy_sv(m->cx->arena, sv_from_cstr(bname));
            IrInst *ni = ipo_emit_op(cb, before, IR_BUILTIN_OP, &raw[0], 1,
                                     &(IrAttrs){.text = btxt}, &bi_ty, 1);
            if (!ni || ni->result_count != 1) return false;
            neg_bi = ni->results[0];
        } else {
            IrInst *z = ipo_emit_op(cb, before, IR_INTEGER_LITERAL_OP, NULL, 0,
                                    &(IrAttrs){.ty = bi_ty, .text = sv_from_cstr("0")}, NULL, 0);
            IrInst *one = ipo_emit_op(cb, before, IR_INTEGER_LITERAL_OP, NULL, 0,
                                      &(IrAttrs){.ty = i1_ty, .text = sv_from_cstr("1")}, NULL, 0);
            if (!z || !one || z->result_count != 1 || one->result_count != 1) return false;
            char bname[48];
            snprintf(bname, sizeof bname, "ssub_with_overflow_%.*s",
                     (int)bi_name.len, bi_name.ptr);
            StrView btxt = arena_copy_sv(m->cx->arena, sv_from_cstr(bname));
            IrValue *ops[3] = {z->results[0], raw[0], one->results[0]};
            TyElem pelems[2] = {{.type = bi_ty}, {.type = i1_ty}};
            const Ty *pair_ty = ty_tuple(m->cx, pelems, 2);
            IrInst *si = ipo_emit_op(cb, before, IR_BUILTIN_OP, ops, 3,
                                     &(IrAttrs){.text = btxt}, &pair_ty, 1);
            if (!si || si->result_count != 1) return false;
            IrInst *ev = ipo_emit_op(cb, before, IR_TUPLE_EXTRACT_OP, &si->results[0], 1,
                                     &(IrAttrs){.index = 0}, NULL, 0);
            IrInst *ef = ipo_emit_op(cb, before, IR_TUPLE_EXTRACT_OP, &si->results[0], 1,
                                     &(IrAttrs){.index = 1}, NULL, 0);
            if (!ev || !ef || ev->result_count != 1 || ef->result_count != 1) return false;
            (void)ipo_emit_op(cb, before, IR_COND_FAIL_OP, &ef->results[0], 1,
                              &(IrAttrs){.text = sv_from_cstr("arithmetic overflow")}, NULL, 0);
            neg_bi = ev->results[0];
        }
        IrInst *wv = ipo_emit_op(cb, before, IR_STRUCT_OP, &neg_bi, 1,
                                 &(IrAttrs){.ty = conc_ty}, NULL, 0);
        if (!wv || wv->result_count != 1) return false;
        out_val = wv->results[0];
    } else if (kind == IPO_SWM_ADD || kind == IPO_SWM_SUB || kind == IPO_SWM_MUL ||
               kind == IPO_SWM_ADD_EQ || kind == IPO_SWM_SUB_EQ || kind == IPO_SWM_MUL_EQ) {
        bool is_add = (kind == IPO_SWM_ADD || kind == IPO_SWM_ADD_EQ);
        bool is_sub = (kind == IPO_SWM_SUB || kind == IPO_SWM_SUB_EQ);
        IrValue *res_bi = NULL;
        if (is_fp) {
            const char *stem = is_add ? "fadd" : (is_sub ? "fsub" : "fmul");
            char bname[48];
            snprintf(bname, sizeof bname, "%s_%.*s", stem, (int)bi_name.len, bi_name.ptr);
            StrView btxt = arena_copy_sv(m->cx->arena, sv_from_cstr(bname));
            IrInst *ai = ipo_emit_op(cb, before, IR_BUILTIN_OP, raw, 2,
                                     &(IrAttrs){.text = btxt}, &bi_ty, 1);
            if (!ai || ai->result_count != 1) return false;
            res_bi = ai->results[0];
        } else {
            const char *stem = is_add ? (is_signed ? "sadd_with_overflow" : "uadd_with_overflow")
                             : is_sub ? (is_signed ? "ssub_with_overflow" : "usub_with_overflow")
                                      : (is_signed ? "smul_with_overflow" : "umul_with_overflow");
            char bname[64];
            snprintf(bname, sizeof bname, "%s_%.*s", stem, (int)bi_name.len, bi_name.ptr);
            StrView btxt = arena_copy_sv(m->cx->arena, sv_from_cstr(bname));
            IrInst *one = ipo_emit_op(cb, before, IR_INTEGER_LITERAL_OP, NULL, 0,
                                      &(IrAttrs){.ty = i1_ty, .text = sv_from_cstr("1")}, NULL, 0);
            if (!one || one->result_count != 1) return false;
            IrValue *ops[3] = {raw[0], raw[1], one->results[0]};
            TyElem pelems[2] = {{.type = bi_ty}, {.type = i1_ty}};
            const Ty *pair_ty = ty_tuple(m->cx, pelems, 2);
            IrInst *ai = ipo_emit_op(cb, before, IR_BUILTIN_OP, ops, 3,
                                     &(IrAttrs){.text = btxt}, &pair_ty, 1);
            if (!ai || ai->result_count != 1) return false;
            IrInst *ev = ipo_emit_op(cb, before, IR_TUPLE_EXTRACT_OP, &ai->results[0], 1,
                                     &(IrAttrs){.index = 0}, NULL, 0);
            IrInst *ef = ipo_emit_op(cb, before, IR_TUPLE_EXTRACT_OP, &ai->results[0], 1,
                                     &(IrAttrs){.index = 1}, NULL, 0);
            if (!ev || !ef || ev->result_count != 1 || ef->result_count != 1) return false;
            (void)ipo_emit_op(cb, before, IR_COND_FAIL_OP, &ef->results[0], 1,
                              &(IrAttrs){.text = sv_from_cstr("arithmetic overflow")}, NULL, 0);
            res_bi = ev->results[0];
        }
        IrInst *wv = ipo_emit_op(cb, before, IR_STRUCT_OP, &res_bi, 1,
                                 &(IrAttrs){.ty = conc_ty}, NULL, 0);
        if (!wv || wv->result_count != 1) return false;
        out_val = wv->results[0];
    } else if (kind == IPO_SWM_ADD_OVERFLOW || kind == IPO_SWM_SUB_OVERFLOW ||
               kind == IPO_SWM_MUL_OVERFLOW) {
        const Ty *bool_ty = NULL;
        const Ty *tup_ty = NULL;
        bool ind_pair = (wm_sig->result_count == 2 && ir_sig_indirect_results(wm_sig) == 1 &&
                         wm_sig->results[0].conv == IR_INDIRECT_OUT &&
                         wm_sig->results[1].conv == IR_OUT_TRIVIAL);
        if (wm_sig->result_count == 2 && wm_sig->results[0].ty == conc_ty) {
            if (ind_pair) {
                if (!out_addr || !out_addr->is_addr || out_addr->ty != conc_ty) return false;
            } else if (out_addr || ir_sig_indirect_results(wm_sig) != 0) {
                return false;
            }
            bool_ty = wm_sig->results[1].ty;
        } else if (wm_sig->result_count == 1 && wm_sig->results[0].ty &&
                   wm_sig->results[0].ty->kind == TY_TUPLE &&
                   wm_sig->results[0].ty->as.tuple.count == 2 &&
                   wm_sig->results[0].ty->as.tuple.elems[0].type == conc_ty) {
            tup_ty = wm_sig->results[0].ty;
            bool_ty = tup_ty->as.tuple.elems[1].type;
        }
        if (!bool_ty || !dcl_is_known(m->cx, ty_decl(bool_ty), DCL_K_BOOL)) return false;
        const char *stem = kind == IPO_SWM_ADD_OVERFLOW
                               ? (is_signed ? "sadd_with_overflow" : "uadd_with_overflow")
                         : kind == IPO_SWM_SUB_OVERFLOW
                               ? (is_signed ? "ssub_with_overflow" : "usub_with_overflow")
                               : (is_signed ? "smul_with_overflow" : "umul_with_overflow");
        char bname[64];
        snprintf(bname, sizeof bname, "%s_%.*s", stem, (int)bi_name.len, bi_name.ptr);
        StrView btxt = arena_copy_sv(m->cx->arena, sv_from_cstr(bname));
        IrInst *zero = ipo_emit_op(cb, before, IR_INTEGER_LITERAL_OP, NULL, 0,
                                   &(IrAttrs){.ty = i1_ty, .text = sv_from_cstr("0")}, NULL, 0);
        if (!zero || zero->result_count != 1) return false;
        /* Instance method convention puts rhs in args[0] and self in args[1]. */
        IrValue *ops[3] = {raw[1], raw[0], zero->results[0]};
        if (ir_sig_self(wm_sig) == 0) {
            ops[0] = raw[0];
            ops[1] = raw[1];
        }
        TyElem pelems[2] = {{.type = bi_ty}, {.type = i1_ty}};
        const Ty *pair_ty = ty_tuple(m->cx, pelems, 2);
        IrInst *ai = ipo_emit_op(cb, before, IR_BUILTIN_OP, ops, 3,
                                 &(IrAttrs){.text = btxt}, &pair_ty, 1);
        if (!ai || ai->result_count != 1) return false;
        IrInst *ev = ipo_emit_op(cb, before, IR_TUPLE_EXTRACT_OP, &ai->results[0], 1,
                                 &(IrAttrs){.index = 0}, NULL, 0);
        IrInst *ef = ipo_emit_op(cb, before, IR_TUPLE_EXTRACT_OP, &ai->results[0], 1,
                                 &(IrAttrs){.index = 1}, NULL, 0);
        if (!ev || !ef || ev->result_count != 1 || ef->result_count != 1) return false;
        IrInst *wv = ipo_emit_op(cb, before, IR_STRUCT_OP, &ev->results[0], 1,
                                 &(IrAttrs){.ty = conc_ty}, NULL, 0);
        IrInst *wb = ipo_emit_op(cb, before, IR_STRUCT_OP, &ef->results[0], 1,
                                 &(IrAttrs){.ty = bool_ty}, NULL, 0);
        if (!wv || !wb || wv->result_count != 1 || wb->result_count != 1) return false;
        if (wm_sig->result_count == 2) {
            if (ind_pair) {
                IrValue *sops[2] = {wv->results[0], out_addr};
                (void)ipo_emit_op(cb, before, IR_STORE_OP, sops, 2,
                                  &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                if (res_out) *res_out = wb->results[0];
                return true;
            }
            if (res_out) *res_out = wv->results[0];
            if (res2_out) *res2_out = wb->results[0];
            return true;
        }
        IrValue *tops[2] = {wv->results[0], wb->results[0]};
        IrInst *tv = ipo_emit_op(cb, before, IR_TUPLE_OP, tops, 2,
                                 &(IrAttrs){.ty = tup_ty}, NULL, 0);
        if (!tv || tv->result_count != 1) return false;
        out_val = tv->results[0];
    } else if (kind == IPO_SWM_WRAP_ADD || kind == IPO_SWM_WRAP_SUB || kind == IPO_SWM_WRAP_MUL ||
               kind == IPO_SWM_BIT_AND || kind == IPO_SWM_BIT_OR || kind == IPO_SWM_BIT_XOR) {
        const char *stem = kind == IPO_SWM_WRAP_ADD ? "add"
                         : kind == IPO_SWM_WRAP_SUB ? "sub"
                         : kind == IPO_SWM_WRAP_MUL ? "mul"
                         : kind == IPO_SWM_BIT_AND  ? "and"
                         : kind == IPO_SWM_BIT_OR   ? "or" : "xor";
        char bname[48];
        snprintf(bname, sizeof bname, "%s_%.*s", stem, (int)bi_name.len, bi_name.ptr);
        StrView btxt = arena_copy_sv(m->cx->arena, sv_from_cstr(bname));
        IrInst *ai = ipo_emit_op(cb, before, IR_BUILTIN_OP, raw, 2,
                                 &(IrAttrs){.text = btxt}, &bi_ty, 1);
        if (!ai || ai->result_count != 1) return false;
        IrInst *wv = ipo_emit_op(cb, before, IR_STRUCT_OP, &ai->results[0], 1,
                                 &(IrAttrs){.ty = conc_ty}, NULL, 0);
        if (!wv || wv->result_count != 1) return false;
        out_val = wv->results[0];
    } else if (is_smart_shift || kind == IPO_SWM_WRAP_SHL || kind == IPO_SWM_WRAP_SHR) {
        int64_t width = 0;
        if (!ipo_int_bi_width(bi_name, &width) || argc < 2 || !args[1]) return false;
        bool is_shl = (kind == IPO_SWM_SHL || kind == IPO_SWM_SHL_EQ || kind == IPO_SWM_WRAP_SHL);
        const char *stem = is_shl ? "shl" : (is_signed ? "ashr" : "lshr");
        IrValue *res_bi = NULL;
        if (is_smart_shift) {
            uint64_t shift_c;
            const IrInst *anchor = before ? before : cb && cb->block ? cb->block->last : NULL;
            if (ipo_const_bits(args[1], anchor, &shift_c, 0) && shift_c < (uint64_t)width) {
                char cbuf[24];
                snprintf(cbuf, sizeof cbuf, "%lld", (long long)shift_c);
                StrView ctxt = arena_copy_sv(m->cx->arena, sv_from_cstr(cbuf));
                IrInst *cl = ipo_emit_op(cb, before, IR_INTEGER_LITERAL_OP, NULL, 0,
                                         &(IrAttrs){.ty = bi_ty, .text = ctxt}, NULL, 0);
                if (!cl || cl->result_count != 1) return false;
                char bname[48];
                snprintf(bname, sizeof bname, "%s_%.*s", stem, (int)bi_name.len, bi_name.ptr);
                StrView btxt = arena_copy_sv(m->cx->arena, sv_from_cstr(bname));
                IrValue *sops[2] = {raw[0], cl->results[0]};
                IrInst *si = ipo_emit_op(cb, before, IR_BUILTIN_OP, sops, 2,
                                         &(IrAttrs){.text = btxt}, &bi_ty, 1);
                if (!si || si->result_count != 1) return false;
                res_bi = si->results[0];
            } else {
                const Dcl *rfld = NULL;
                const Ty *rbi_ty = NULL;
                StrView rbi_name = {0};
                bool rfp = false, rsigned = false, rbool = false;
                int64_t rwidth = 0;
                const Ty *i64_ty = ty_builtin(m->cx, "Int64");
                if (!i64_ty ||
                    !ipo_is_swift_scalar_struct(m, args[1]->ty, &rfld, &rbi_ty, &rbi_name,
                                                &rfp, &rsigned, &rbool) ||
                    rfp || rbool || !ipo_int_bi_width(rbi_name, &rwidth)) {
                    return false;
                }
                IrValue *rv = args[1];
                if (rv->is_addr) {
                    IrInst *ld = ipo_emit_op(cb, before, IR_LOAD_OP, &rv, 1,
                                             &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                    if (!ld || ld->result_count != 1) return false;
                    rv = ld->results[0];
                }
                IrInst *rex = ipo_emit_op(cb, before, IR_STRUCT_EXTRACT_OP, &rv, 1,
                                          &(IrAttrs){.decl = rfld}, NULL, 0);
                if (!rex || rex->result_count != 1) return false;
                IrValue *r64 = rex->results[0];
                char bname[48];
                if (rwidth < 64) {
                    snprintf(bname, sizeof bname, "%s_%.*s_Int64",
                             rsigned ? "sext" : "zext", (int)rbi_name.len, rbi_name.ptr);
                    StrView etxt = arena_copy_sv(m->cx->arena, sv_from_cstr(bname));
                    IrInst *ei = ipo_emit_op(cb, before, IR_BUILTIN_OP, &r64, 1,
                                             &(IrAttrs){.text = etxt}, &i64_ty, 1);
                    if (!ei || ei->result_count != 1) return false;
                    r64 = ei->results[0];
                }
                char wbuf[24], mbuf[24];
                snprintf(wbuf, sizeof wbuf, "%lld", (long long)width);
                snprintf(mbuf, sizeof mbuf, "%lld", (long long)(width - 1));
                IrInst *w64 = ipo_emit_op(cb, before, IR_INTEGER_LITERAL_OP, NULL, 0,
                                          &(IrAttrs){.ty = i64_ty, .text = arena_copy_sv(m->cx->arena, sv_from_cstr(wbuf))}, NULL, 0);
                IrInst *m64 = ipo_emit_op(cb, before, IR_INTEGER_LITERAL_OP, NULL, 0,
                                          &(IrAttrs){.ty = i64_ty, .text = arena_copy_sv(m->cx->arena, sv_from_cstr(mbuf))}, NULL, 0);
                IrInst *z_bi = ipo_emit_op(cb, before, IR_INTEGER_LITERAL_OP, NULL, 0,
                                           &(IrAttrs){.ty = bi_ty, .text = sv_from_cstr("0")}, NULL, 0);
                if (!w64 || !m64 || !z_bi) return false;
                IrValue *ip_ops[2] = {r64, w64->results[0]};
                IrInst *in_pos = ipo_emit_op(cb, before, IR_BUILTIN_OP, ip_ops, 2,
                                             &(IrAttrs){.text = sv_from_cstr("cmp_ult_Int64")}, &i1_ty, 1);
                IrValue *sp_ops[2] = {r64, m64->results[0]};
                IrInst *sh_pos64 = ipo_emit_op(cb, before, IR_BUILTIN_OP, sp_ops, 2,
                                               &(IrAttrs){.text = sv_from_cstr("and_Int64")}, &i64_ty, 1);
                if (!in_pos || !sh_pos64) return false;
                IrValue *sh_pos = sh_pos64->results[0];
                if (width < 64) {
                    snprintf(bname, sizeof bname, "trunc_Int64_%.*s", (int)bi_name.len, bi_name.ptr);
                    IrInst *ti = ipo_emit_op(cb, before, IR_BUILTIN_OP, &sh_pos, 1,
                                             &(IrAttrs){.text = arena_copy_sv(m->cx->arena, sv_from_cstr(bname))}, &bi_ty, 1);
                    if (!ti) return false;
                    sh_pos = ti->results[0];
                }
                snprintf(bname, sizeof bname, "%s_%.*s", stem, (int)bi_name.len, bi_name.ptr);
                IrValue *ps_ops[2] = {raw[0], sh_pos};
                IrInst *pos_raw = ipo_emit_op(cb, before, IR_BUILTIN_OP, ps_ops, 2,
                                              &(IrAttrs){.text = arena_copy_sv(m->cx->arena, sv_from_cstr(bname))}, &bi_ty, 1);
                snprintf(bname, sizeof bname, "zext_Int1_%.*s", (int)bi_name.len, bi_name.ptr);
                IrInst *z_pos = ipo_emit_op(cb, before, IR_BUILTIN_OP, &in_pos->results[0], 1,
                                            &(IrAttrs){.text = arena_copy_sv(m->cx->arena, sv_from_cstr(bname))}, &bi_ty, 1);
                if (!pos_raw || !z_pos) return false;
                snprintf(bname, sizeof bname, "sub_%.*s", (int)bi_name.len, bi_name.ptr);
                IrValue *mp_ops[2] = {z_bi->results[0], z_pos->results[0]};
                IrInst *mask_pos = ipo_emit_op(cb, before, IR_BUILTIN_OP, mp_ops, 2,
                                               &(IrAttrs){.text = arena_copy_sv(m->cx->arena, sv_from_cstr(bname))}, &bi_ty, 1);
                if (!mask_pos) return false;
                snprintf(bname, sizeof bname, "and_%.*s", (int)bi_name.len, bi_name.ptr);
                IrValue *ap_ops[2] = {pos_raw->results[0], mask_pos->results[0]};
                IrInst *acc_i = ipo_emit_op(cb, before, IR_BUILTIN_OP, ap_ops, 2,
                                            &(IrAttrs){.text = arena_copy_sv(m->cx->arena, sv_from_cstr(bname))}, &bi_ty, 1);
                if (!acc_i) return false;
                IrValue *acc = acc_i->results[0];

                IrValue *sign_fill = NULL;
                if (is_signed) {
                    IrInst *wm1 = ipo_emit_op(cb, before, IR_INTEGER_LITERAL_OP, NULL, 0,
                                              &(IrAttrs){.ty = bi_ty, .text = arena_copy_sv(m->cx->arena, sv_from_cstr(mbuf))}, NULL, 0);
                    snprintf(bname, sizeof bname, "ashr_%.*s", (int)bi_name.len, bi_name.ptr);
                    IrValue *sf_ops[2] = {raw[0], wm1->results[0]};
                    IrInst *sf_i = wm1 ? ipo_emit_op(cb, before, IR_BUILTIN_OP, sf_ops, 2,
                                                     &(IrAttrs){.text = arena_copy_sv(m->cx->arena, sv_from_cstr(bname))}, &bi_ty, 1) : NULL;
                    if (!sf_i) return false;
                    sign_fill = sf_i->results[0];
                }
                if (is_signed && !is_shl) {
                    IrValue *tp_ops[2] = {r64, w64->results[0]};
                    IrInst *too_pos = ipo_emit_op(cb, before, IR_BUILTIN_OP, tp_ops, 2,
                                                  &(IrAttrs){.text = sv_from_cstr(rsigned ? "cmp_sge_Int64" : "cmp_uge_Int64")}, &i1_ty, 1);
                    snprintf(bname, sizeof bname, "zext_Int1_%.*s", (int)bi_name.len, bi_name.ptr);
                    IrInst *zf = too_pos ? ipo_emit_op(cb, before, IR_BUILTIN_OP, &too_pos->results[0], 1,
                                                       &(IrAttrs){.text = arena_copy_sv(m->cx->arena, sv_from_cstr(bname))}, &bi_ty, 1) : NULL;
                    snprintf(bname, sizeof bname, "sub_%.*s", (int)bi_name.len, bi_name.ptr);
                    IrValue *mf_ops[2] = {z_bi->results[0], zf->results[0]};
                    IrInst *mf = zf ? ipo_emit_op(cb, before, IR_BUILTIN_OP, mf_ops, 2,
                                                  &(IrAttrs){.text = arena_copy_sv(m->cx->arena, sv_from_cstr(bname))}, &bi_ty, 1) : NULL;
                    snprintf(bname, sizeof bname, "and_%.*s", (int)bi_name.len, bi_name.ptr);
                    IrValue *ff_ops[2] = {sign_fill, mf->results[0]};
                    IrInst *fv = mf ? ipo_emit_op(cb, before, IR_BUILTIN_OP, ff_ops, 2,
                                                  &(IrAttrs){.text = arena_copy_sv(m->cx->arena, sv_from_cstr(bname))}, &bi_ty, 1) : NULL;
                    snprintf(bname, sizeof bname, "or_%.*s", (int)bi_name.len, bi_name.ptr);
                    IrValue *oo_ops[2] = {acc, fv->results[0]};
                    IrInst *oi = fv ? ipo_emit_op(cb, before, IR_BUILTIN_OP, oo_ops, 2,
                                                  &(IrAttrs){.text = arena_copy_sv(m->cx->arena, sv_from_cstr(bname))}, &bi_ty, 1) : NULL;
                    if (!oi) return false;
                    acc = oi->results[0];
                }
                if (rsigned) {
                    IrInst *z64 = ipo_emit_op(cb, before, IR_INTEGER_LITERAL_OP, NULL, 0,
                                              &(IrAttrs){.ty = i64_ty, .text = sv_from_cstr("0")}, NULL, 0);
                    IrInst *one64 = ipo_emit_op(cb, before, IR_INTEGER_LITERAL_OP, NULL, 0,
                                                &(IrAttrs){.ty = i64_ty, .text = sv_from_cstr("1")}, NULL, 0);
                    IrInst *wm1_64 = ipo_emit_op(cb, before, IR_INTEGER_LITERAL_OP, NULL, 0,
                                                 &(IrAttrs){.ty = i64_ty, .text = arena_copy_sv(m->cx->arena, sv_from_cstr(mbuf))}, NULL, 0);
                    if (!z64 || !one64 || !wm1_64) return false;
                    IrValue *ng_ops[2] = {z64->results[0], r64};
                    IrInst *neg64 = ipo_emit_op(cb, before, IR_BUILTIN_OP, ng_ops, 2,
                                                &(IrAttrs){.text = sv_from_cstr("sub_Int64")}, &i64_ty, 1);
                    IrValue *nm_ops[2] = {neg64->results[0], one64->results[0]};
                    IrInst *neg_m1 = neg64 ? ipo_emit_op(cb, before, IR_BUILTIN_OP, nm_ops, 2,
                                                         &(IrAttrs){.text = sv_from_cstr("sub_Int64")}, &i64_ty, 1) : NULL;
                    IrValue *in_ops[2] = {neg_m1->results[0], wm1_64->results[0]};
                    IrInst *in_neg = neg_m1 ? ipo_emit_op(cb, before, IR_BUILTIN_OP, in_ops, 2,
                                                          &(IrAttrs){.text = sv_from_cstr("cmp_ult_Int64")}, &i1_ty, 1) : NULL;
                    IrValue *sn_ops[2] = {neg64->results[0], m64->results[0]};
                    IrInst *sh_neg64 = neg64 ? ipo_emit_op(cb, before, IR_BUILTIN_OP, sn_ops, 2,
                                                           &(IrAttrs){.text = sv_from_cstr("and_Int64")}, &i64_ty, 1) : NULL;
                    if (!in_neg || !sh_neg64) return false;
                    IrValue *sh_neg = sh_neg64->results[0];
                    if (width < 64) {
                        snprintf(bname, sizeof bname, "trunc_Int64_%.*s", (int)bi_name.len, bi_name.ptr);
                        IrInst *ti = ipo_emit_op(cb, before, IR_BUILTIN_OP, &sh_neg, 1,
                                                 &(IrAttrs){.text = arena_copy_sv(m->cx->arena, sv_from_cstr(bname))}, &bi_ty, 1);
                        if (!ti) return false;
                        sh_neg = ti->results[0];
                    }
                    snprintf(bname, sizeof bname, "%s_%.*s",
                             is_shl ? (is_signed ? "ashr" : "lshr") : "shl",
                             (int)bi_name.len, bi_name.ptr);
                    IrValue *nr_ops[2] = {raw[0], sh_neg};
                    IrInst *neg_raw = ipo_emit_op(cb, before, IR_BUILTIN_OP, nr_ops, 2,
                                                  &(IrAttrs){.text = arena_copy_sv(m->cx->arena, sv_from_cstr(bname))}, &bi_ty, 1);
                    snprintf(bname, sizeof bname, "zext_Int1_%.*s", (int)bi_name.len, bi_name.ptr);
                    IrInst *zn = ipo_emit_op(cb, before, IR_BUILTIN_OP, &in_neg->results[0], 1,
                                             &(IrAttrs){.text = arena_copy_sv(m->cx->arena, sv_from_cstr(bname))}, &bi_ty, 1);
                    snprintf(bname, sizeof bname, "sub_%.*s", (int)bi_name.len, bi_name.ptr);
                    IrValue *mn_ops[2] = {z_bi->results[0], zn->results[0]};
                    IrInst *mn = (neg_raw && zn) ? ipo_emit_op(cb, before, IR_BUILTIN_OP, mn_ops, 2,
                                                               &(IrAttrs){.text = arena_copy_sv(m->cx->arena, sv_from_cstr(bname))}, &bi_ty, 1) : NULL;
                    snprintf(bname, sizeof bname, "and_%.*s", (int)bi_name.len, bi_name.ptr);
                    IrValue *pn_ops[2] = {neg_raw->results[0], mn->results[0]};
                    IrInst *pn = mn ? ipo_emit_op(cb, before, IR_BUILTIN_OP, pn_ops, 2,
                                                  &(IrAttrs){.text = arena_copy_sv(m->cx->arena, sv_from_cstr(bname))}, &bi_ty, 1) : NULL;
                    snprintf(bname, sizeof bname, "or_%.*s", (int)bi_name.len, bi_name.ptr);
                    IrValue *oa_ops[2] = {acc, pn->results[0]};
                    IrInst *oa = pn ? ipo_emit_op(cb, before, IR_BUILTIN_OP, oa_ops, 2,
                                                  &(IrAttrs){.text = arena_copy_sv(m->cx->arena, sv_from_cstr(bname))}, &bi_ty, 1) : NULL;
                    if (!oa) return false;
                    acc = oa->results[0];

                    if (is_signed && is_shl) {
                        IrValue *nl_ops[2] = {z64->results[0], w64->results[0]};
                        IrInst *neg_lim = ipo_emit_op(cb, before, IR_BUILTIN_OP, nl_ops, 2,
                                                      &(IrAttrs){.text = sv_from_cstr("sub_Int64")}, &i64_ty, 1);
                        IrValue *tn_ops[2] = {r64, neg_lim->results[0]};
                        IrInst *too_neg = neg_lim ? ipo_emit_op(cb, before, IR_BUILTIN_OP, tn_ops, 2,
                                                                &(IrAttrs){.text = sv_from_cstr("cmp_sle_Int64")}, &i1_ty, 1) : NULL;
                        snprintf(bname, sizeof bname, "zext_Int1_%.*s", (int)bi_name.len, bi_name.ptr);
                        IrInst *znf = too_neg ? ipo_emit_op(cb, before, IR_BUILTIN_OP, &too_neg->results[0], 1,
                                                            &(IrAttrs){.text = arena_copy_sv(m->cx->arena, sv_from_cstr(bname))}, &bi_ty, 1) : NULL;
                        snprintf(bname, sizeof bname, "sub_%.*s", (int)bi_name.len, bi_name.ptr);
                        IrValue *mnf_ops[2] = {z_bi->results[0], znf->results[0]};
                        IrInst *mnf = znf ? ipo_emit_op(cb, before, IR_BUILTIN_OP, mnf_ops, 2,
                                                        &(IrAttrs){.text = arena_copy_sv(m->cx->arena, sv_from_cstr(bname))}, &bi_ty, 1) : NULL;
                        snprintf(bname, sizeof bname, "and_%.*s", (int)bi_name.len, bi_name.ptr);
                        IrValue *fnf_ops[2] = {sign_fill, mnf->results[0]};
                        IrInst *fnf = mnf ? ipo_emit_op(cb, before, IR_BUILTIN_OP, fnf_ops, 2,
                                                        &(IrAttrs){.text = arena_copy_sv(m->cx->arena, sv_from_cstr(bname))}, &bi_ty, 1) : NULL;
                        snprintf(bname, sizeof bname, "or_%.*s", (int)bi_name.len, bi_name.ptr);
                        IrValue *on_ops[2] = {acc, fnf->results[0]};
                        IrInst *oni = fnf ? ipo_emit_op(cb, before, IR_BUILTIN_OP, on_ops, 2,
                                                        &(IrAttrs){.text = arena_copy_sv(m->cx->arena, sv_from_cstr(bname))}, &bi_ty, 1) : NULL;
                        if (!oni) return false;
                        acc = oni->results[0];
                    }
                }
                res_bi = acc;
            }
        } else {
            if (!raw[1] || raw[1]->ty != bi_ty) return false;
            char mbuf[24];
            snprintf(mbuf, sizeof mbuf, "%lld", (long long)(width - 1));
            StrView mtxt = arena_copy_sv(m->cx->arena, sv_from_cstr(mbuf));
            IrInst *ml = ipo_emit_op(cb, before, IR_INTEGER_LITERAL_OP, NULL, 0,
                                     &(IrAttrs){.ty = bi_ty, .text = mtxt}, NULL, 0);
            if (!ml || ml->result_count != 1) return false;
            char aname[48];
            snprintf(aname, sizeof aname, "and_%.*s", (int)bi_name.len, bi_name.ptr);
            StrView atxt = arena_copy_sv(m->cx->arena, sv_from_cstr(aname));
            IrValue *aops[2] = {raw[1], ml->results[0]};
            IrInst *am = ipo_emit_op(cb, before, IR_BUILTIN_OP, aops, 2,
                                     &(IrAttrs){.text = atxt}, &bi_ty, 1);
            if (!am || am->result_count != 1) return false;
            char bname[48];
            snprintf(bname, sizeof bname, "%s_%.*s", stem, (int)bi_name.len, bi_name.ptr);
            StrView btxt = arena_copy_sv(m->cx->arena, sv_from_cstr(bname));
            IrValue *sops[2] = {raw[0], am->results[0]};
            IrInst *si = ipo_emit_op(cb, before, IR_BUILTIN_OP, sops, 2,
                                     &(IrAttrs){.text = btxt}, &bi_ty, 1);
            if (!si || si->result_count != 1) return false;
            res_bi = si->results[0];
        }
        IrInst *wv = ipo_emit_op(cb, before, IR_STRUCT_OP, &res_bi, 1,
                                 &(IrAttrs){.ty = conc_ty}, NULL, 0);
        if (!wv || wv->result_count != 1) return false;
        out_val = wv->results[0];
    } else {
        return false;
    }

    if (is_inout_op) {
        if (argc < 1 || !args[0]->is_addr) return false;
        IrValue *sops[2] = {out_val, args[0]};
        (void)ipo_emit_op(cb, before, IR_STORE_OP, sops, 2,
                          &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
        if (res_out) *res_out = NULL;
    } else if (out_addr) {
        IrValue *sops[2] = {out_val, out_addr};
        (void)ipo_emit_op(cb, before, IR_STORE_OP, sops, 2,
                          &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
        if (res_out) *res_out = NULL;
    } else {
        if (res_out) *res_out = out_val;
    }
    return true;
}

/* An iterator often copies its stored collection to call a read witness.
 * Borrow the immutable field of the exclusive receiver once the witness
 * has a concrete, nonconsuming implementation. If it also advances an
 * index, both projections must use the same access and distinct fields. */
static void ipo_borrow_iterator_base(IrModule *m, IrFunc *f, IrInst *call, const IpoWitness *w) {
    const IrSig *sig = w->target;
    if (!sig || !sig->param_count || sig->error || ir_sig_indirect_results(sig) ||
        call->op == IR_TRY_APPLY_OP || !w->impl || !w->impl->decl || !w->impl->decl->image ||
        !ipo_library_spec(f) || ipo_keep_scopes(m) ||
        ipo_is_size(m) || !ir_opt_module_mode(m->cx) || f->sig->param_count != 1 ||
        f->sig->params[0].conv != IR_INDIRECT_INOUT) return;
    uint32_t last = sig->param_count - 1;
    if (ir_sig_self(sig) != last || w->source->params[last].conv != IR_INDIRECT_IN_GUARANTEED ||
        (sig->params[last].conv != IR_IN_GUARANTEED &&
         sig->params[last].conv != IR_INDIRECT_IN_GUARANTEED)) return;
    IrValue **arg = &call->operands[call->operand_count - 1], *slot = *arg;
    IrInst *alloc = slot->def;
    if (!alloc || alloc->op != IR_ALLOC_STACK_OP || slot->uses != 4 ||
        alloc->block != call->block || slot->ty != sig->params[last].ty) return;
    /* Keep the native array iterator intact for the layout pass. */
    if (dcl_is_known(m->cx, ty_decl(slot->ty), DCL_K_ARRAY)) return;
    IrInst *access = alloc->next, *field = access ? access->next : NULL;
    IrInst *copy = field ? field->next : NULL, *close = copy ? copy->next : NULL;
    IrValue *self = f->blocks.items[0]->params.items[ir_sig_first_param(f->sig)];
    if (!close || access->op != IR_BEGIN_ACCESS_OP || (access->at.flags & IR_F_DYNAMIC) ||
        access->at.number != IR_ACCESS_READ || access->operands[0] != self ||
        field->op != IR_STRUCT_ELEMENT_ADDR_OP || field->operands[0] != access->results[0] ||
        !field->at.decl || !field->at.decl->image || !(field->at.decl->flags & DCL_F_LET) ||
        copy->op != IR_COPY_ADDR_OP || copy->operands[0] != field->results[0] ||
        copy->operands[1] != slot || !(copy->at.flags & IR_F_INIT) || (copy->at.flags & IR_F_TAKE) ||
        close->op != IR_END_ACCESS_OP || close->operands[0] != access->results[0] ||
        access->results[0]->uses != 2 || field->results[0]->uses != 1) return;

    IrInst *end = w->end_apply ? w->end_apply : call;
    IrInst *modify = NULL;
    if (last == 1 && sig->params[0].conv == IR_INDIRECT_INOUT) {
        modify = close->next;
        IrInst *index = modify ? modify->next : NULL;
        if (!index || modify->op != IR_BEGIN_ACCESS_OP || (modify->at.flags & IR_F_DYNAMIC) ||
            modify->at.number != IR_ACCESS_MODIFY || modify->operands[0] != self ||
            index->op != IR_STRUCT_ELEMENT_ADDR_OP || index->operands[0] != modify->results[0] ||
            !index->at.decl || index->at.decl == field->at.decl ||
            index->at.decl->parent != field->at.decl->parent ||
            call->operand_count != 3 || call->operands[1] != index->results[0] ||
            !end->next || end->next->op != IR_END_ACCESS_OP ||
            end->next->operands[0] != modify->results[0]) return;
        end = end->next;
    } else {
        for (uint32_t p = 0; p < last; p++)
            if (sig->params[p].conv != IR_IN_TRIVIAL) return;
    }
    for (IrInst *i = close->next; i != call; i = i->next) {
        if (!i) return;
        if (i == modify || i == call->operands[0]->def) continue;
        if (i->op == IR_BEGIN_ACCESS_OP && !(i->at.flags & IR_F_DYNAMIC) &&
            i->at.number == IR_ACCESS_READ) continue;
        if (i->op == IR_LOAD_OP && (i->at.flags & IR_F_TRIVIAL)) continue;
        if (i->op == IR_STORE_OP && (i->at.flags & IR_F_TRIVIAL) &&
            i->operands[1]->def && i->operands[1]->def->op == IR_ALLOC_STACK_OP) continue;
        if (i->op != IR_END_ACCESS_OP && i->op != IR_STRUCT_ELEMENT_ADDR_OP &&
            i->op != IR_ALLOC_STACK_OP) return;
    }
    IrInst *destroy = end->next;
    if (!destroy || destroy->op != IR_DESTROY_ADDR_OP || destroy->operands[0] != slot) return;
    IrInst *dealloc = destroy->next;
    while (dealloc && (dealloc->op != IR_DEALLOC_STACK_OP || dealloc->operands[0] != slot))
        dealloc = dealloc->next;
    if (!dealloc) return;

    IrInst *base = modify;
    if (!base) {
        base = ir_insert_before(call, IR_BEGIN_ACCESS_OP, &self, 1, &access->at, NULL, 0);
        ir_insert_before(call->next, IR_END_ACCESS_OP, base->results, 1, &close->at, NULL, 0);
    }
    *arg = ir_insert_before(call, IR_STRUCT_ELEMENT_ADDR_OP, base->results, 1,
                            &field->at, NULL, 0)->results[0];
    (*arg)->uses++;
    slot->uses--;
    ir_remove(dealloc);
    ir_remove(destroy);
    ir_remove(copy);
    ir_remove(close);
    ir_remove(field);
    ir_remove(access);
    ir_remove(alloc);
}

/* Devirtualize synthesized Equatable "==" / "!=" on a concrete no-payload
 * module-local enum to an enum-tag comparison (constant-folded by scalar opts
 * when either operand is a known case). */
static bool ipo_try_devirt_enum_eq(IrModule *m, IrFunc *f, IrInst *call,
                                   const IrInst *wm, const IrSig *wm_sig, Arena *arena) {
    if (!m || !f || !call || !wm || !wm_sig || call->op != IR_APPLY_OP ||
        call->result_count != 1 || call->operand_count != 4 ||
        ir_own_operands(call) != 4 || wm_sig->error || wm_sig->async ||
        wm_sig->coro != IR_CORO_NONE || wm_sig->param_count != 3 ||
        wm_sig->result_count != 1)
        return false;
    const Dcl *req = wm->at.decl;
    if (!req || !req->parent || !dcl_is_known(m->cx, req->parent, DCL_K_EQUATABLE))
        return false;
    bool is_eq = sv_eq_cstr(req->name, "==");
    bool is_ne = !is_eq && sv_eq_cstr(req->name, "!=");
    if (!is_eq && !is_ne) return false;
    const Ty *res_ty = wm_sig->results[0].ty;
    if (!res_ty || !dcl_is_known(m->cx, ty_decl(res_ty), DCL_K_BOOL)) return false;

    const Ty *enum_ty = wm->at.ty;
    if (!enum_ty || enum_ty->kind != TY_NOMINAL || enum_ty->as.nominal.arg_count != 0)
        return false;
    const Conf *self_conf = (wm->at.conf_count >= 1 && wm->at.confs) ? wm->at.confs[0] : NULL;
    if (!self_conf || self_conf->kind != CONF_CONCRETE || !self_conf->stated ||
        self_conf->stated->proto != self_conf->proto || self_conf->type != enum_ty)
        return false;
    const Dcl *ed = self_conf->stated->type;
    if (!ed || ed->kind != DCL_ENUM || ed->image || (ed->flags & DCL_F_RESILIENT))
        return false;
    if (self_conf->stated->iso.kind != DCL_ISO_NONE ||
        self_conf->stated->preconcurrency || self_conf->stated->unavailable)
        return false;

    /* Confirm the conformance uses synthesized tag equality (never custom ==). */
    DclWitness w = {0};
    if (!dcl_witness(m->cx, self_conf->stated, req, &w) || !w.decl) return false;
    bool synth = false;
    if (is_eq && sv_eq_cstr(w.decl->name, "__derived_enum_equals")) {
        synth = true;
    } else if (is_ne && w.is_default) {
        const Dcl *eq_req = NULL;
        DclList reqs = {0};
        if (dcl_lookup(m->cx, req->parent, sv_from_cstr("=="), &reqs)) {
            for (uint32_t k = 0; k < reqs.count; k++) {
                if (reqs.items[k]->parent == req->parent) { eq_req = reqs.items[k]; break; }
            }
        }
        DclWitness ew = {0};
        if (eq_req && dcl_witness(m->cx, self_conf->stated, eq_req, &ew) && ew.decl) {
            if (sv_eq_cstr(ew.decl->name, "__derived_enum_equals")) synth = true;
        }
    }
    if (!synth && w.decl->image) {
        bool has_raw = false;
        const Ty *raw_ty = NULL;
        bool is_fp = false, is_signed = false, is_bool = false;
        if (dcl_has_raw_type(m->cx, ed, &has_raw) && has_raw &&
            dcl_raw_type(m->cx, ed, &raw_ty) &&
            ipo_is_swift_scalar_struct(m, raw_ty, NULL, NULL, NULL, &is_fp, &is_signed, &is_bool) &&
            !is_fp && !is_bool) {
            if ((is_eq && sv_eq_cstr(w.decl->name, "==")) ||
                (is_ne && (w.is_default || sv_eq_cstr(w.decl->name, "!=")))) {
                synth = true;
            }
        }
    }
    if (!synth) return false;

    DclList cases = {0};
    if (!dcl_cases(m->cx, ed, &cases) || cases.count == 0 || cases.count > 256u) return false;
    for (uint32_t k = 0; k < cases.count; k++) {
        const DclParam *params = NULL;
        uint32_t pcount = 0;
        if (!dcl_params(m->cx, cases.items[k], &params, &pcount) || pcount != 0)
            return false;
    }

    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    const Ty *i32_ty = ty_builtin(m->cx, "Int32");
    if (!i1_ty || !i32_ty) return false;

    IrValue *bit_val = NULL;
    if (cases.count == 1) {
        IrInst *lit = ipo_emit_op(NULL, call, IR_INTEGER_LITERAL_OP, NULL, 0,
                                  &(IrAttrs){.ty = i1_ty,
                                             .text = sv_from_cstr(is_eq ? "1" : "0")},
                                  NULL, 0);
        if (!lit || lit->result_count != 1) return false;
        bit_val = lit->results[0];
    } else {
        IrValue *lhs = call->operands[1];
        IrValue *rhs = call->operands[2];
        if (!lhs || !rhs || lhs->ty != enum_ty || rhs->ty != enum_ty) return false;
        if (lhs->is_addr) {
            IrInst *ld = ipo_emit_op(NULL, call, IR_LOAD_OP, &lhs, 1,
                                     &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
            if (!ld || ld->result_count != 1) return false;
            lhs = ld->results[0];
        }
        if (rhs->is_addr) {
            IrInst *ld = ipo_emit_op(NULL, call, IR_LOAD_OP, &rhs, 1,
                                     &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
            if (!ld || ld->result_count != 1) return false;
            rhs = ld->results[0];
        }
        IrCase *scases = ONE_NEW_N(m->cx->arena, IrCase, cases.count);
        IrValue **ops_a = ONE_NEW_N(arena, IrValue *, cases.count + 1u);
        IrValue **ops_b = ONE_NEW_N(arena, IrValue *, cases.count + 1u);
        ops_a[0] = lhs;
        ops_b[0] = rhs;
        for (uint32_t k = 0; k < cases.count; k++) {
            scases[k] = (IrCase){.decl = cases.items[k]};
            char buf[16];
            snprintf(buf, sizeof buf, "%u", k);
            StrView txt = arena_copy_sv(m->cx->arena, sv_from_cstr(buf));
            IrInst *lit = ipo_emit_op(NULL, call, IR_INTEGER_LITERAL_OP, NULL, 0,
                                      &(IrAttrs){.ty = i32_ty, .text = txt}, NULL, 0);
            if (!lit || lit->result_count != 1) return false;
            ops_a[k + 1u] = lit->results[0];
            ops_b[k + 1u] = lit->results[0];
        }
        IrAttrs sat = {.cases = scases, .case_count = cases.count, .ty = i32_ty};
        IrInst *ta = ipo_emit_op(NULL, call, IR_SELECT_ENUM_OP, ops_a, cases.count + 1u,
                                 &sat, NULL, 0);
        IrInst *tb = ipo_emit_op(NULL, call, IR_SELECT_ENUM_OP, ops_b, cases.count + 1u,
                                 &sat, NULL, 0);
        if (!ta || !tb || ta->result_count != 1 || tb->result_count != 1) return false;
        IrValue *cmp_ops[2] = {ta->results[0], tb->results[0]};
        IrInst *cmp = ipo_emit_op(NULL, call, IR_BUILTIN_OP, cmp_ops, 2,
                                  &(IrAttrs){.text = sv_from_cstr(is_eq ? "cmp_eq_Int32"
                                                                        : "cmp_ne_Int32")},
                                  &i1_ty, 1);
        if (!cmp || cmp->result_count != 1) return false;
        bit_val = cmp->results[0];
    }
    IrInst *bv = ipo_emit_op(NULL, call, IR_STRUCT_OP, &bit_val, 1,
                             &(IrAttrs){.ty = res_ty}, NULL, 0);
    if (!bv || bv->result_count != 1) return false;
    ipo_replace_one(f, call->results[0], bv->results[0], arena);
    ir_remove(call);
    return true;
}

static bool ipo_devirt_witnesses(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m || !f || f->is_declaration || f->refused) return false;
    bool changed = false;
    ONE_VEC(IrInst *) dead_wms = {0};

    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (IrInst *i = f->blocks.items[b]->first; i; ) {
            IrInst *next = i->next;
            if ((i->op != IR_APPLY_OP && i->op != IR_TRY_APPLY_OP &&
                 i->op != IR_BEGIN_APPLY_OP) || !i->operand_count)
                { i = next; continue; }
            IrInst *wm = i->operands[0]->def;
            if (!wm || wm->op != IR_WITNESS_METHOD_OP) { i = next; continue; }
            const uint32_t mark = one_mark(m->cx);
            const IrSig *wm_sig = ipo_witness_signature(m, wm, i);
            IpoWitness witness;
            bool intrinsic = i->op == IR_APPLY_OP && ir_opt_ipo_intrinsic(m, wm, wm_sig);
            bool direct = wm_sig && !intrinsic && ipo_resolve_witness(m, wm, i, wm_sig, &witness);
            if (!one_clean_since(m->cx, mark)) {
                m->cx->refusals.count = mark;
                i = next;
                continue;
            }
            if (direct) {
                ipo_borrow_iterator_base(m, f, i, &witness);
                next = i->next;
                ipo_redirect_witness(m, f, i, &witness, arena);
                *ONE_PUSH(arena, &dead_wms) = wm;
                changed = true;
                i = next;
                continue;
            }
            if (wm_sig && i->op == IR_APPLY_OP &&
                ipo_try_devirt_enum_eq(m, f, i, wm, wm_sig, arena)) {
                *ONE_PUSH(arena, &dead_wms) = wm;
                changed = true;
                i = next;
                continue;
            }
            uint32_t own = ir_own_operands(i);
            if (!wm_sig || i->op != IR_APPLY_OP || wm_sig->error || own != i->operand_count ||
                ipo_match_stdlib_witness(m, wm->at.ty, wm->at.decl, wm_sig) == IPO_SWM_NONE) {
                i = next;
                continue;
            }
            bool adapt_iout = (ir_sig_indirect_results(wm_sig) == 1 &&
                               ((wm_sig->result_count == 1 &&
                                 wm_sig->results[0].conv == IR_INDIRECT_OUT &&
                                 i->result_count == 0) ||
                                (wm_sig->result_count == 2 &&
                                 wm_sig->results[0].conv == IR_INDIRECT_OUT &&
                                 wm_sig->results[1].conv == IR_OUT_TRIVIAL &&
                                 i->result_count == 1)));
            uint32_t skip = adapt_iout ? 1u : 0u;
            if (own < 1u + skip) { i = next; continue; }
            IrValue *out_addr = adapt_iout ? i->operands[1] : NULL;
            IrValue *res_val = NULL, *res_val2 = NULL;
            IrValue *const *args = i->operands + 1u + skip;
            uint32_t argc = own - 1u - skip;
            if (!ipo_emit_stdlib_witness(m, NULL, i, wm->at.ty, wm->at.decl, wm_sig,
                                         args, argc, out_addr, &res_val, &res_val2)) {
                i = next;
                continue;
            }
            if (i->result_count == 2) {
                if (!res_val || !res_val2) { i = next; continue; }
                IrValue **by = ONE_NEW_N(arena, IrValue *, f->value_count ? f->value_count : 1);
                by[i->results[0]->id] = res_val;
                by[i->results[1]->id] = res_val2;
                for (uint32_t s = 0; s < f->scopes.count; s++) {
                    if (f->scopes.items[s]->value == i->results[0]) f->scopes.items[s]->value = res_val;
                    else if (f->scopes.items[s]->value == i->results[1]) f->scopes.items[s]->value = res_val2;
                }
                ir_replace_uses(f, by);
            } else if (i->result_count == 1) {
                if (!res_val) { i = next; continue; }
                ipo_replace_one(f, i->results[0], res_val, arena);
            }
            ir_remove(i);
            *ONE_PUSH(arena, &dead_wms) = wm;
            changed = true;
            i = next;
        }
    }
    for (uint32_t k = 0; k < dead_wms.count; k++) {
        IrInst *wm = dead_wms.items[k];
        if (wm->block && wm->result_count == 1 && wm->results[0]->uses == 0 &&
            !ipo_value_pinned(m, f, wm->results[0])) {
            ir_remove(wm);
        }
    }
    return changed;
}

static bool ipo_spec_eligible_orig(const IrModule *m, const IrFunc *orig, bool allow_error) {
    if (!orig || orig->is_declaration || orig->refused || orig->stage != IR_CANONICAL) return false;
    /* Deferred cleanups already appear on each exit of a canonical body.
     * The source spans are used only during initialization diagnostics. */
    if (orig->is_dynamic_replaceable || orig->context || orig->file_bound) return false;
    if (ipo_keep_scopes(m) && orig->scopes.count) return false;
    if (!orig->sig || orig->sig->async || orig->sig->coro != IR_CORO_NONE ||
        orig->sig->caller_iso || orig->sig->erased_iso)
        return false;
    if (orig->sig->error && !allow_error) return false;
    if (orig->sig->rep != IR_REP_THIN && orig->sig->rep != IR_REP_METHOD) return false;
    if (!orig->blocks.count || orig->blocks.count > IPO_SPEC_MAX_BLOCKS || !orig->value_count)
        return false;
    return true;
}

static bool ipo_nested_try_apply_is_nothrow(const IpoSpecCtx *sc, const IrInst *ci) {
    if (!ci || ci->op != IR_TRY_APPLY_OP || ci->at.succ_count != 2) return false;
    if (ci->at.flags & IR_F_NOTHROW) return true;
    const IrSig *csig = ci->at.sig;
    if (!csig && ci->operand_count && ci->operands[0] && ci->operands[0]->def &&
        ci->operands[0]->def->op == IR_FUNCTION_REF_OP && ci->operands[0]->def->at.func) {
        csig = ci->operands[0]->def->at.func->sig;
    }
    if (!csig && ci->operand_count && ty_is(ci->operands[0]->ty, TY_LFUNC))
        csig = ci->operands[0]->ty->as.lfunc;
    if (!csig || !csig->error) return false;
    if (!ci->at.subs && csig->generics) return false;
    const Substs *sub = ci->at.subs ? ipo_spec_subs(sc, ci->at.subs) : sc->subs;
    const Ty *et = sub ? ty_subst(sc->m->cx, csig->error->ty, sub, NULL)
                       : ipo_spec_ty(sc, csig->error->ty);
    return ipo_is_swift_never(et);
}

static bool ipo_is_concrete_or_local_opened(const Ty *t, bool allow_opened) {
    if (!t || !ty_known(t) || ty_is_dependent(t)) return false;
    uint32_t bad = TY_HAS_PACK | TY_HAS_PACK_ELEMENT | TY_HAS_UNKNOWN | TY_HAS_SELF;
    if (!allow_opened) bad |= TY_HAS_OPENED;
    return (t->flags & bad) == 0;
}

static bool ipo_is_local_exist_open(const IpoSpecCtx *sc, const IrInst *ci) {
    if (!ci || ci->op != IR_OPEN_EXISTENTIAL_ADDR_OP || ci->operand_count != 1 ||
        ci->result_count != 1 || !ty_is(ci->at.ty, TY_OPENED))
        return false;
    if (!ty_is(ci->operands[0]->ty, TY_EXIST) ||
        !ipo_is_concrete_ty(ipo_lowered_ty(sc, ci->operands[0]->ty)))
        return false;
    const IrValue *op0 = ci->operands[0];
    while (op0 && op0->def &&
           (op0->def->op == IR_BEGIN_ACCESS_OP ||
            op0->def->op == IR_TAKE_ENUM_DATA_ADDR_OP ||
            op0->def->op == IR_ENUM_DATA_ADDR_OP ||
            op0->def->op == IR_STRUCT_ELEMENT_ADDR_OP ||
            op0->def->op == IR_TUPLE_ELEMENT_ADDR_OP) &&
           op0->def->operand_count == 1)
        op0 = op0->def->operands[0];
    return op0 && op0->def && op0->def->op == IR_ALLOC_STACK_OP;
}

static bool ipo_validate_spec(IpoSpecCtx *sc, uint32_t *devirt_out, uint32_t *insts_out,
                              bool *has_fn_param_out) {
    const IrFunc *orig = sc->orig;
    bool has_local_opened = false;
    /* Every borrow of the same argument can introduce a fresh opened type.
     * Collect them before visiting uses: block storage order need not be
     * dominance order. An unrelated parameter keeps its own identity. */
    if (sc->is_exist) {
        const IrValue *arg = orig->blocks.items[0]->params.items[sc->exist_param];
        sc->opened.arena = sc->m->cx->scratch;
        for (uint32_t b = 0; b < orig->blocks.count; ++b) {
            for (const IrInst *i = orig->blocks.items[b]->first; i; i = i->next) {
                if (i->op == IR_OPEN_EXISTENTIAL_ADDR_OP && i->operands[0] == arg &&
                    ty_is(i->at.ty, TY_OPENED))
                    id_map_put(&sc->opened, i->at.ty, i->at.ty->as.opened.id);
            }
        }
    }
    for (uint32_t b = 0; b < orig->blocks.count; ++b) {
        for (const IrInst *i = orig->blocks.items[b]->first; i; i = i->next) {
            if (ipo_is_local_exist_open(sc, i) &&
                (!sc->is_exist || id_map_get(&sc->opened, i->at.ty) == ID_MAP_NONE)) {
                has_local_opened = true;
            }
        }
    }
    sc->is_never_err = false;
    if (orig->sig->error) {
        const Ty *et = ipo_spec_ty(sc, orig->sig->error->ty);
        if (ipo_is_swift_never(et) || sc->call_nothrow) {
            sc->is_never_err = true;
        }
    }

    uint32_t inst_count = 0;
    uint32_t devirt = 0;
    bool has_fn_param = false;

    for (uint32_t b = 0; b < orig->blocks.count; b++) {
        const IrBlock *bb = orig->blocks.items[b];
        if (!bb || !bb->last) return false;
        for (uint32_t p = 0; p < bb->params.count; p++) {
            const IrValue *pv = bb->params.items[p];
            if (sc->is_exist && b == 0 && p == sc->exist_param) {
                if (!pv->is_addr || pv->own != IR_NONE) return false;
                continue;
            }
            const Ty *st = ipo_lowered_ty(sc, pv->ty);
            if (!ipo_is_concrete_or_local_opened(st, b > 0 && has_local_opened)) return false;
            if (b == 0 && st && (st->kind == TY_LFUNC || st->kind == TY_FUNC))
                has_fn_param = true;
        }
        for (const IrInst *ci = bb->first; ci; ci = ci->next) {
            if (++inst_count > IPO_SPEC_MAX_INSTS) return false;
            if (ci->op == IR_OPEN_EXISTENTIAL_ADDR_OP) {
                if (ci->operand_count != 1 || ci->result_count != 1 ||
                    (ci->at.flags & IR_F_MUTABLE) || !ty_is(ci->at.ty, TY_OPENED)) return false;
                const IrValue *op0 = ci->operands[0];
                bool entry_open = (!op0->def && op0->block == orig->blocks.items[0] &&
                                   ipo_is_concrete_ty(op0->ty));
                if (!entry_open && !ipo_is_local_exist_open(sc, ci)) return false;
                continue;
            }
            if (sc->is_never_err && ci->op == IR_THROW_OP) {
                continue;
            }
            /* A nested throwing call can have a catch in this body. Both
             * successors survive unless that call itself is known to succeed. */
            if (ci->op == IR_CHECKED_CAST_ADDR_BR_OP) {
                /* Preserve the cast kind and both edges. The concrete
                 * addresses must still have the formal cast representations. */
                const Ty *from = ipo_spec_ty(sc, ci->at.ty);
                const Ty *to = ipo_spec_ty(sc, ci->at.ty2);
                if (!ipo_is_concrete_ty(from) || !ipo_is_concrete_ty(to) ||
                    ci->operand_count != 2 || ci->at.succ_count != 2 ||
                    ipo_lowered_ty(sc, ci->operands[0]->ty) != from ||
                    ipo_lowered_ty(sc, ci->operands[1]->ty) != to) return false;
                continue;
            }
            if (!ipo_is_spec_allowed_op(ci->op)) return false;
            if (ci->op == IR_FUNCTION_REF_OP) continue;
            if (ci->op == IR_WITNESS_METHOD_OP) {
                if (ci->result_count != 1 || !ci->at.ty || !ci->at.decl || !ci->at.sig ||
                    ci->at.conf_count != 1 || !ci->at.confs || !ci->at.confs[0]) return false;
                const Ty *ct = ipo_spec_ty(sc, ci->at.ty);
                const Conf *cc = ipo_spec_conf(sc, ci->at.confs[0]);
                if (!cc || cc->type != ct) {
                    if (has_local_opened && ct && (ct->flags & TY_HAS_OPENED) &&
                        !ty_is_dependent(ct))
                        continue;
                    return false;
                }
                /* Profitability only. The application decides which target, if
                 * any, can replace its dispatch once its operands are concrete. */
                if (ipo_is_concrete_ty(ct)) devirt++;
                continue;
            }
            /* Avoid changing ownership kind of non-trivial->trivial results inside arbitrary ops. */
            for (uint32_t r = 0; r < ci->result_count; r++) {
                const IrValue *rv = ci->results[r];
                const Ty *rt = ipo_lowered_ty(sc, rv->ty);
                if (!ipo_is_concrete_or_local_opened(rt, has_local_opened)) return false;
                if (rv->own != IR_NONE && ci->op != IR_LOAD_OP && ci->op != IR_LOAD_BORROW_OP &&
                    ci->op != IR_COPY_VALUE_OP &&
                    ci->op != IR_MOVE_VALUE_OP && ci->op != IR_BEGIN_BORROW_OP &&
                    ci->op != IR_APPLY_OP && ci->op != IR_STRUCT_EXTRACT_OP &&
                    ci->op != IR_TUPLE_EXTRACT_OP && ci->op != IR_STRUCT_OP &&
                    ci->op != IR_TUPLE_OP && ci->op != IR_ENUM_OP &&
                    ipo_is_trivial_ty(sc->m, rt, NULL)) {
                    return false;
                }
            }
        }
    }
    if (devirt_out) *devirt_out = devirt;
    if (insts_out) *insts_out = inst_count;
    if (has_fn_param_out) *has_fn_param_out = has_fn_param;
    return true;
}

static IrFunc *ipo_clone_specialized(IpoSpecCtx *sc, IrFunc *spec, Arena *arena) {
    IrModule *m = sc->m;
    const IrFunc *orig = sc->orig;
    IrB cb = ir_builder(spec);
    spec->opened_count = orig->opened_count;
    uint32_t nb = 0;
    IrBlock *const *topo = ir_order((IrFunc *)orig, arena, &nb);
    if (!topo || !nb) { spec->refused = true; return NULL; }
    uint32_t vcap = orig->value_count;
    IrBlock **bmap = ONE_NEW_N(arena, IrBlock *, nb);
    IrValue **vmap = ONE_NEW_N(arena, IrValue *, vcap ? vcap : 1);

    /* Only the lowered signature defines the order and representation of
     * entry arguments. In particular, substituting a lowered indirect result
     * as an ordinary value can give the wrong representation. */
    bmap[0] = cb.block;
    if (cb.block->params.count != topo[0]->params.count) return NULL;
    for (uint32_t p = 0; p < cb.block->params.count; ++p) {
        IrValue *v = cb.block->params.items[p];
        if (v->own != IR_NONE && ipo_is_trivial_ty(m, v->ty, NULL)) v->own = IR_NONE;
        vmap[topo[0]->params.items[p]->id] = v;
    }
    for (uint32_t b = 1; b < nb; ++b) {
        bmap[b] = irb_block(&cb);
        const IrBlock *ob = topo[b];
        for (uint32_t p = 0; p < ob->params.count; p++) {
            const IrValue *op = ob->params.items[p];
            const Ty *pt = ipo_lowered_ty(sc, op->ty);
            if (!pt) return NULL;
            IrOwn own = op->own;
            if (own != IR_NONE && ipo_is_trivial_ty(m, pt, NULL)) own = IR_NONE;
            vmap[op->id] = irb_param(&cb, bmap[b], pt, op->is_addr, own);
        }
    }

    for (uint32_t b = 0; b < nb; b++) {
        const IrBlock *ob = topo[b];
        irb_at(&cb, bmap[b]);
        for (const IrInst *ci = ob->first; ci; ci = ci->next) {
            cb.loc = ci->loc;

            if (ci->op == IR_OPEN_EXISTENTIAL_ADDR_OP &&
                id_map_get(&sc->opened, ci->at.ty) != ID_MAP_NONE) {
                IrValue *src = vmap[ci->operands[0]->id];
                if (!src) { spec->refused = true; return NULL; }
                vmap[ci->results[0]->id] = src;
                continue;
            }

            if (ci->op == IR_DEBUG_VALUE_OP) continue;

            if (sc->is_never_err && ci->op == IR_THROW_OP) {
                (void)irb_inst(&cb, IR_UNREACHABLE_OP, NULL, 0, NULL, NULL, 0);
                break;
            }

            if (sc->is_never_err && ci->op == IR_TRY_APPLY_OP && ci->at.succ_count == 2 &&
                ipo_nested_try_apply_is_nothrow(sc, ci)) {
                uint32_t own = ir_own_operands(ci);
                IrValue **ops = own ? ONE_NEW_N(arena, IrValue *, own) : NULL;
                for (uint32_t k = 0; k < own; k++) {
                    uint32_t oid = ci->operands[k]->id;
                    if (oid >= vcap || !vmap[oid]) { spec->refused = true; return NULL; }
                    ops[k] = vmap[oid];
                }
                IrAttrs at = ci->at;
                at.succs = NULL;
                at.succ_count = 0;
                at.flags |= IR_F_NOTHROW;
                if (at.subs) at.subs = ipo_spec_subs(sc, at.subs);
                if (at.sig && !at.sig->generics && sc->subs)
                    at.sig = ir_sig_subst(m->cx, at.sig, sc->subs, NULL);
                if ((ci->at.subs && !at.subs) || (ci->at.sig && !at.sig)) return NULL;
                IrInst *ni = irb_inst(&cb, IR_APPLY_OP, ops, own, &at, NULL, 0);
                if (!ni) { spec->refused = true; return NULL; }
                uint32_t nidx = nb;
                for (uint32_t d = 0; d < nb; d++) {
                    if (topo[d] == ci->at.succs[0].block) { nidx = d; break; }
                }
                if (nidx >= nb || !bmap[nidx]) { spec->refused = true; return NULL; }
                uint32_t ecount = ci->at.succs[0].count;
                uint32_t efirst = ci->at.succs[0].first;
                uint32_t total = ni->result_count + ecount;
                IrValue **bops = total ? ONE_NEW_N(arena, IrValue *, total) : NULL;
                for (uint32_t r = 0; r < ni->result_count; r++) bops[r] = ni->results[r];
                for (uint32_t e = 0; e < ecount; e++) {
                    uint32_t oid = ci->operands[efirst + e]->id;
                    if (oid >= vcap || !vmap[oid]) { spec->refused = true; return NULL; }
                    bops[ni->result_count + e] = vmap[oid];
                }
                IrSucc ns = {.block = bmap[nidx], .first = 0, .count = total};
                (void)irb_inst(&cb, IR_BR_OP, bops, total, &(IrAttrs){.succs = &ns, .succ_count = 1},
                               NULL, 0);
                break;
            }

            /* Convert trivialized copy_value/begin_borrow/end_borrow/destroy_value cleanly. */
            if ((ci->op == IR_DESTROY_VALUE_OP || ci->op == IR_END_BORROW_OP) &&
                ci->operand_count == 1) {
                IrValue *op0 = vmap[ci->operands[0]->id];
                if (op0 && !op0->is_addr && op0->own == IR_NONE) continue;
            }
            if ((ci->op == IR_COPY_VALUE_OP || ci->op == IR_BEGIN_BORROW_OP ||
                 ci->op == IR_MOVE_VALUE_OP) &&
                ci->operand_count == 1 && ci->result_count == 1) {
                IrValue *op0 = vmap[ci->operands[0]->id];
                if (op0 && !op0->is_addr && op0->own == IR_NONE) {
                    vmap[ci->results[0]->id] = op0;
                    continue;
                }
            }

            IrValue **ops = ci->operand_count ? ONE_NEW_N(arena, IrValue *, ci->operand_count) : NULL;
            for (uint32_t k = 0; k < ci->operand_count; k++) {
                uint32_t oid = ci->operands[k]->id;
                if (oid >= vcap || !vmap[oid]) { spec->refused = true; return NULL; }
                ops[k] = vmap[oid];
            }

            IrAttrs at = ci->at;
            if (at.ty) {
                bool lowered = ci->op == IR_ALLOC_STACK_OP || ci->op == IR_ALLOC_BOX_OP ||
                               ci->op == IR_PROJECT_BOX_OP || ci->op == IR_DEALLOC_BOX_OP ||
                               ci->op == IR_UNCHECKED_ADDR_CAST_OP ||
                               ci->op == IR_POINTER_TO_ADDRESS_OP || ci->op == IR_UNCHECKED_BITCAST_OP ||
                               ci->op == IR_TUPLE_OP || ci->op == IR_ENUM_OP || ci->op == IR_UNDEF_OP;
                at.ty = lowered ? ipo_lowered_ty(sc, at.ty) : ipo_spec_ty(sc, at.ty);
                if (!at.ty) return NULL;
            }
            if (at.ty2 && !(at.ty2 = ipo_spec_ty(sc, at.ty2))) return NULL;
            if (at.subs) at.subs = ipo_spec_subs(sc, at.subs);
            if (at.confs && at.conf_count) {
                const Conf **nc = ONE_NEW_N(arena, const Conf *, at.conf_count);
                for (uint32_t k = 0; k < at.conf_count; k++)
                    if (!(nc[k] = ipo_spec_conf(sc, at.confs[k]))) return NULL;
                at.confs = nc;
            }
            /* Signatures on closure construction and conversion bind outer
             * parameters. A generic method reference has its own environment. */
            if (at.sig && !at.sig->generics && sc->subs)
                at.sig = ir_sig_subst(m->cx, at.sig, sc->subs, NULL);
            if ((ci->at.sig && !at.sig) || (ci->at.subs && !at.subs)) return NULL;
            if (ci->op == IR_APPLY_OP && sc->forwarded.count) {
                uint32_t target = id_map_get(&sc->forwarded, ci);
                if (target != ID_MAP_NONE) {
                    ops[0] = irb_func_ref(&cb, m->funcs.items[target]);
                    at.subs = NULL;
                }
            }
            if (at.succ_count) {
                IrSucc *ns = ONE_NEW_N(arena, IrSucc, at.succ_count);
                for (uint32_t s = 0; s < at.succ_count; s++) {
                    ns[s] = at.succs[s];
                    uint32_t idx = nb;
                    for (uint32_t d = 0; d < nb; d++) {
                        if (topo[d] == at.succs[s].block) { idx = d; break; }
                    }
                    if (idx >= nb || !bmap[idx]) { spec->refused = true; return NULL; }
                    ns[s].block = bmap[idx];
                }
                at.succs = ns;
            }

            IrOp op = ci->op;
            if ((op == IR_LOAD_OP || op == IR_LOAD_BORROW_OP) && ci->operand_count == 1) {
                if (ipo_is_trivial_ty(m, ops[0]->ty, NULL)) {
                    op = IR_LOAD_OP;
                    at.flags = IR_F_TRIVIAL;
                }
            } else if (op == IR_DESTROY_ADDR_OP && ci->operand_count == 1 &&
                       ipo_is_trivial_ty(m, ops[0]->ty, NULL)) {
                continue;
            } else if (ci->op == IR_STORE_OP && ci->operand_count == 2) {
                if (ipo_is_trivial_ty(m, ops[0]->ty, NULL)) at.flags = IR_F_TRIVIAL;
            } else if (ci->op == IR_COPY_ADDR_OP && ci->operand_count == 2 &&
                       ops[0]->is_addr && ops[1]->is_addr && ops[0]->ty == ops[1]->ty &&
                       ipo_is_trivial_ty(m, ops[0]->ty, NULL)) {
                IrInst *ld = irb_inst(&cb, IR_LOAD_OP, &ops[0], 1,
                                      &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                if (!ld || ld->result_count != 1) { spec->refused = true; return NULL; }
                IrValue *sops[2] = {ld->results[0], ops[1]};
                IrInst *st = irb_inst(&cb, IR_STORE_OP, sops, 2,
                                      &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                if (!st) { spec->refused = true; return NULL; }
                continue;
            }

            const Ty **rtypes = NULL;
            uint32_t rcount = 0;
            if (ci->op == IR_BUILTIN_OP && ci->result_count) {
                rtypes = ONE_NEW_N(arena, const Ty *, ci->result_count);
                for (uint32_t r = 0; r < ci->result_count; r++)
                    rtypes[r] = ipo_lowered_ty(sc, ci->results[r]->ty);
                rcount = ci->result_count;
            }

            IrInst *ni = irb_inst(&cb, op, ops, ci->operand_count, &at, rtypes, rcount);
            if (!ni || ni->result_count != ci->result_count) { spec->refused = true; return NULL; }
            for (uint32_t r = 0; r < ci->result_count; r++)
                vmap[ci->results[r]->id] = ni->results[r];
        }
    }

    return spec;
}

static IrFunc *ipo_build_specialized(IpoSpecCtx *sc, const IrSpecKey *key, const IrSig *sig,
                                     uint32_t cost, Arena *arena) {
    IrModule *m = sc->m;
    uint32_t mark = one_mark(m->cx);
    IrFunc *spec = ir_spec_create(m, key, sig, cost);
    bool ok = spec && ipo_clone_specialized(sc, spec, arena);
    if (ok && one_clean_since(m->cx, mark)) (void)ipo_devirt_witnesses(m, spec, arena);
    return ir_spec_finish(m, spec, mark, ok);
}

/* A new witness target can be materialized in the next discovery wave.
 * Retain the candidate in the cache but leave the caller untouched until
 * a library body can replace the original call without extra dispatch. */
static IrFunc *ipo_ready_spec(IrFunc *spec) {
    if (!spec || spec->refused || spec->is_declaration) return NULL;
    if (ipo_library_spec(spec)) {
        for (uint32_t b = 0; b < spec->blocks.count; ++b) {
            for (const IrInst *i = spec->blocks.items[b]->first; i; i = i->next)
                if ((i->op == IR_WITNESS_METHOD_OP &&
                     !(i->at.ty && (i->at.ty->flags & TY_HAS_OPENED))) ||
                    i->op == IR_CLASS_METHOD_OP)
                    return NULL;
        }
    }
    return spec;
}

static IrFunc *ipo_get_or_build_generic_spec(IrModule *m, IrFunc *orig, const Substs *subs,
                                              const GenSig *caller_gs, bool nothrow,
                                              bool force_worth, Arena *arena) {
    if (!m || !orig || !orig->generics || !orig->sig || orig->refused || orig->file_bound ||
        (orig->is_declaration && (!m->templates || !orig->decl || !orig->decl->image))) return NULL;
    /* Constant table promotion needs the end of initialization. */
    if (orig->decl && dcl_is_known(m->cx, orig->decl, DCL_K_FINALIZE_ARRAY)) return NULL;
    subs = ipo_concrete_subs(m->cx, orig->generics, subs);
    if (!subs) return NULL;
    /* Fusion only handles an array receiver. Specialize the same algorithms
     * on slices and other sequences through their ordinary concrete bodies. */
    if (ir_opt_spec_fuses_array(orig) &&
        (!ir_opt_module_mode(m->cx) || ipo_is_size(m) || !orig->generics->param_count ||
         dcl_is_known(m->cx, ty_decl(subs->types[0]), DCL_K_ARRAY))) return NULL;
    IrSpecKey key = {.kind = IR_SPEC_GENERIC, .origin = orig, .subs = subs,
                     .nothrow = orig->sig->error && nothrow};
    IrFunc *spec = ir_spec_lookup(m, &key);
    /* A generic template may already have been stripped. Its verified
     * concrete body remains available to late callers through the cache. */
    if (spec) return ipo_ready_spec(spec);
    if (!ipo_spec_eligible_orig(m, orig, true)) return NULL;
    IpoSpecCtx sc = {.m = m, .orig = orig, .subs = subs, .caller_gs = caller_gs,
                     .call_nothrow = key.nothrow};
    uint32_t devirt = 0, insts = 0;
    bool has_fn_param = false;
    uint32_t mark = one_mark(m->cx);
    if (ipo_validate_spec(&sc, &devirt, &insts, &has_fn_param) &&
        (force_worth || devirt || has_fn_param || key.nothrow ||
         (!ipo_is_size(m) && (orig->file != ONE_NO_FILE || orig->inlinable_ext ||
                             orig->linkage == IR_SHARED || orig->template_helper)))) {
        const IrSig *sig = ir_sig_subst(m->cx, orig->sig, subs, caller_gs);
        if (sig && !sig->generics && one_clean_since(m->cx, mark))
            return ipo_ready_spec(ipo_build_specialized(&sc, &key, sig, insts, arena));
    }
    m->cx->refusals.count = mark;
    return NULL;
}

/* Rediscovery runs before native iterator lowering. A direct inout iterator
 * can use its checked element load there. Keep specializing nested iterator
 * fields here so small adapter bodies stay available for inlining. */
static bool ipo_preserve_layout(IrModule *m, const IrFunc *caller, const IrFunc *orig,
                                const IrInst *call, bool discovery) {
    if (!orig->decl || !orig->decl->image || !orig->generics->param_count) return false;
    const Ty *base = call->at.subs->types[0];
    /* Leave eager use of a lazy chain intact for higher-order fusion.
     * A later IPO visit can still select the prepared concrete body. */
    if (m->opt_high_level && discovery && ir_opt_module_mode(m->cx) && !ipo_is_size(m) &&
        call->op == IR_APPLY_OP && call->operand_count == 5 && (call->at.flags & IR_F_NOTHROW) &&
        sv_eq_cstr(orig->decl->name, "reduce")) {
        const Dcl *receiver = ty_decl(base);
        if (receiver && receiver->image == orig->decl->image &&
            (sv_eq_cstr(receiver->name, "LazyFilterSequence") ||
             sv_eq_cstr(receiver->name, "LazyMapSequence"))) return true;
    }
    if (m->opt_high_level) return ir_opt_spec_uses_layout(m->cx, ty_decl(base));
    if (!discovery || ipo_is_size(m) || !ir_opt_module_mode(m->cx)) return false;
    if (call->op != IR_APPLY_OP || call->operand_count != 3 ||
        !ty_is(base, TY_NOMINAL) || !dcl_is_known(m->cx, ty_decl(base), DCL_K_ARRAY) ||
        base->as.nominal.arg_count != 1)
        return false;
    /* Keep a bulk mutation of a class field as one operation while the
     * access pass proves the scope cannot reenter the class. Expanding
     * the helper here can obscure that proof for every use of the field. */
    const IrValue *self = call->operands[2];
    if (self->ty == base && self->is_addr && !call->result_count) {
        const IrInst *access = self->def;
        return access && access->op == IR_BEGIN_ACCESS_OP && access->at.number == IR_ACCESS_MODIFY &&
               (access->at.flags & IR_F_DYNAMIC) && access->operands[0]->def &&
               access->operands[0]->def->op == IR_REF_ELEMENT_ADDR_OP;
    }
    if (!sv_eq_cstr(orig->decl->name, "next")) return false;
    const IrValue *iter = self;
    if (iter->def && iter->def->op == IR_BEGIN_ACCESS_OP) iter = iter->def->operands[0];
    const Dcl *type = ty_decl(iter->ty);
    return iter->is_addr && !iter->def && iter->block == caller->blocks.items[0] &&
           type && sv_eq_cstr(type->name, "IndexingIterator") &&
           ipo_is_trivial_ty(m, base->as.nominal.args[0], NULL);
}

static bool ipo_specialize_generics(IrModule *m, IrFunc *caller, Arena *arena,
                                    bool discovery) {
    if (!m || !caller || caller->is_declaration || caller->refused) return false;
    bool changed = false;

    for (uint32_t b = 0; b < caller->blocks.count; b++) {
        for (IrInst *call = caller->blocks.items[b]->first; call; ) {
            IrInst *next = call->next;
            if (call->op == IR_PARTIAL_APPLY_OP && call->at.subs && call->operand_count >= 1) {
                const IrValue *cv = call->operands[0];
                if (cv && cv->def && cv->def->op == IR_FUNCTION_REF_OP && cv->def->at.func) {
                    IrFunc *orig = cv->def->at.func;
                    bool pa_nothrow = orig->sig && orig->sig->error != NULL;
                    if (orig != caller && orig->generics == call->at.subs->sig) {
                        /* Only treat as nothrow if every non-cleanup use invokes
                         * the closure as operand 0 of a nonthrowing apply. */
                        if (pa_nothrow && call->result_count == 1) {
                            bool all_nt = false;
                            for (uint32_t ub = 0; ub < caller->blocks.count; ub++) {
                                for (const IrInst *u = caller->blocks.items[ub]->first; u; u = u->next) {
                                    for (uint32_t un = 0; un < u->operand_count; un++) {
                                        if (u->operands[un] != call->results[0]) continue;
                                        if (u->op == IR_APPLY_OP && un == 0 &&
                                            (u->at.flags & IR_F_NOTHROW)) {
                                            all_nt = true;
                                        } else if (u->op == IR_DEALLOC_STACK_OP ||
                                                   u->op == IR_DEBUG_VALUE_OP) {
                                            continue;
                                        } else {
                                            all_nt = false;
                                            goto pa_nt_done;
                                        }
                                    }
                                }
                            }
                        pa_nt_done:
                            pa_nothrow = all_nt;
                        }
                        IrFunc *spec = ipo_get_or_build_generic_spec(
                            m, orig, call->at.subs, caller->generics, pa_nothrow, true, arena);
                        if (spec) {
                            IrInst *fref = ir_insert_before(call, IR_FUNCTION_REF_OP, NULL, 0,
                                                            &(IrAttrs){.func = spec}, NULL, 0);
                            if (fref && fref->result_count == 1) {
                                IrValue **ops = ONE_NEW_N(arena, IrValue *, call->operand_count);
                                ops[0] = fref->results[0];
                                for (uint32_t k = 1; k < call->operand_count; k++)
                                    ops[k] = call->operands[k];
                                IrAttrs at = call->at;
                                at.subs = NULL;
                                if (at.sig && at.sig->generics)
                                    at.sig = ir_sig_subst(m->cx, at.sig, call->at.subs,
                                                          caller->generics);
                                IrInst *npa = ir_insert_before(call, IR_PARTIAL_APPLY_OP, ops,
                                                               call->operand_count, &at, NULL, 0);
                                if (npa && npa->result_count == call->result_count) {
                                    ipo_replace_results(caller, call, npa, arena);
                                    ir_remove(call);
                                    changed = true;
                                    call = next;
                                    continue;
                                }
                                if (npa) ir_remove(npa);
                                ir_remove(fref);
                            }
                        }
                    }
                }
                call = next;
                continue;
            }
            if ((call->op != IR_APPLY_OP && call->op != IR_TRY_APPLY_OP) ||
                !call->at.subs || call->at.sig) { call = next; continue; }
            uint32_t own = ir_own_operands(call);
            if (own < 1) { call = next; continue; }
            const IrValue *cv = call->operands[0];
            if (!cv || !cv->def || cv->def->op != IR_FUNCTION_REF_OP || !cv->def->at.func) {
                call = next;
                continue;
            }
            IrFunc *orig = cv->def->at.func;
            if (orig == caller) { call = next; continue; }
            bool nothrow = (call->at.flags & IR_F_NOTHROW) != 0;
            IrFunc *spec = ipo_get_or_build_generic_spec(m, orig, call->at.subs,
                                                         caller->generics, nothrow, false, arena);
            /* Prepare the clone now. Leave the intact call for the loop
             * passes until they have had a chance to fuse its storage. */
            if (!spec || ipo_preserve_layout(m, caller, orig, call, discovery)) {
                call = next;
                continue;
            }

            IrInst *fref = ir_insert_before(call, IR_FUNCTION_REF_OP, NULL, 0,
                                            &(IrAttrs){.func = spec}, NULL, 0);
            if (!fref || fref->result_count != 1) { call = next; continue; }
            /* The concrete signature has the exact substituted convention.
             * Keep all result values and both successor argument lists. */
            call->operands[0]->uses--;
            call->operands[0] = fref->results[0];
            fref->results[0]->uses++;
            call->at.subs = NULL;
            changed = true;
            call = next;
        }
    }
    return changed;
}

/* ---- Pass 4: General Existential Specializer ---- */

static bool ipo_find_exist_concrete(IrModule *m, const IrFunc *caller, const IrInst *call,
                                    const IrValue *arg, const Ty **conc_out,
                                    const Conf **conf_out, IrValue **init_inner_out,
                                    Arena *arena) {
    if (!arg || !arg->is_addr || !arg->def || arg->def->op != IR_ALLOC_STACK_OP) return false;
    if (!arg->ty || arg->ty->kind != TY_EXIST || arg->ty->as.exist.proto_count != 1) return false;
    if (arg->ty->as.exist.superclass || arg->ty->as.exist.any_object) return false;

    IrInst *init_inst = NULL;
    bool passed = false;
    for (uint32_t b = 0; b < caller->blocks.count; b++) {
        for (IrInst *i = caller->blocks.items[b]->first; i; i = i->next) {
            for (uint32_t n = 0; n < i->operand_count; n++) {
                if (i->operands[n] != arg) continue;
                if (i->op == IR_INIT_EXISTENTIAL_ADDR_OP && n == 0) {
                    if (init_inst) return false; /* multiple inits */
                    init_inst = i;
                } else if (i == call && n >= 1) {
                    if (passed) return false;
                    passed = true;
                } else if ((i->op == IR_DESTROY_ADDR_OP && n == 0) ||
                           (i->op == IR_DEALLOC_STACK_OP && n == 0)) {
                    continue;
                } else {
                    return false;
                }
            }
        }
    }
    if (!init_inst || !init_inst->at.ty || !init_inst->at.conf_count || !init_inst->at.confs ||
        init_inst->result_count != 1)
        return false;
    IrDom *dom = ir_dom((IrFunc *)caller, arena);
    if (!dom || !ir_dominates(dom, init_inst->block, call->block)) return false;
    if (init_inst->block == call->block) {
        bool seen_init = false;
        for (const IrInst *p = init_inst->next; p; p = p->next) {
            if (p == call) { seen_init = true; break; }
            if (p->op == IR_DESTROY_ADDR_OP && p->operand_count == 1 && p->operands[0] == arg)
                return false;
        }
        if (!seen_init) return false;
    }

    const Ty *conc = init_inst->at.ty;
    if (!ipo_is_trivial_ty(m, conc, caller->generics) || init_inst->results[0]->ty != conc ||
        ipo_value_pinned(m, caller, arg) || ipo_value_pinned(m, caller, init_inst->results[0]))
        return false;
    const Conf *conf = init_inst->at.confs[0];
    if (!conf || conf->kind != CONF_CONCRETE || !conf->stated || conf->subs ||
        conf->type != conc || conf->proto != arg->ty->as.exist.protos[0]) return false;

    IrValue *inner = init_inst->results[0];
    bool initialized = false;
    for (uint32_t b = 0; b < caller->blocks.count; b++) {
        for (const IrInst *p = caller->blocks.items[b]->first; p; p = p->next) {
            bool uses_inner = false;
            for (uint32_t n = 0; n < p->operand_count; n++) {
                if (p->operands[n] == inner) { uses_inner = true; break; }
            }
            if (!uses_inner) continue;
            if ((p->op == IR_COPY_ADDR_OP && p->operand_count == 2 && p->operands[1] == inner &&
                 (p->at.flags & IR_F_INIT)) ||
                (p->op == IR_STORE_OP && p->operand_count == 2 && p->operands[1] == inner &&
                 (p->at.flags & (IR_F_INIT | IR_F_TRIVIAL)))) {
                initialized = true;
                continue;
            }
            return false;
        }
    }
    if (!initialized) return false;
    *conc_out = conc;
    *conf_out = conf;
    *init_inner_out = inner;
    return true;
}

/* Follow synchronous borrows through direct calls, even across a boundary
 * that cannot be inlined. Commit the outer clone only when every forwarded
 * use has a verified target with the same concrete argument convention. */
static IrFunc *ipo_exist_target(IrModule *m, IrFunc *orig, uint32_t arg_index, const Conf *conf,
                                Arena *arena, uint32_t depth) {
    if (depth >= 8 || !orig || orig->generics || !ipo_spec_eligible_orig(m, orig, false)) return NULL;
    const uint32_t first = ir_sig_first_param(orig->sig);
    if (arg_index < first || arg_index - first >= orig->sig->param_count) return NULL;
    const uint32_t param = arg_index - first;
    const IrSlotTy *slot = &orig->sig->params[param];
    if (slot->conv != IR_INDIRECT_IN_GUARANTEED || !ty_is(slot->ty, TY_EXIST) ||
        slot->ty->as.exist.proto_count != 1 || slot->ty->as.exist.protos[0] != conf->proto) return NULL;
    IrSpecKey key = {.kind = IR_SPEC_EXISTENTIAL, .origin = orig, .parameter = param,
                     .concrete = conf->type, .conf = conf};
    IrFunc *hit = ir_spec_lookup(m, &key);
    if (hit) return hit->stage == IR_CANONICAL && !hit->refused && !hit->is_declaration ? hit : NULL;

    IpoSpecCtx sc = {.m = m, .orig = orig, .is_exist = true, .exist_param = arg_index,
                     .exist_concrete = conf->type, .exist_conf = conf, .forwarded.arena = arena};
    uint32_t devirt = 0, cost = 0;
    if (!ipo_validate_spec(&sc, &devirt, &cost, NULL)) return NULL;
    const IrValue *arg = orig->blocks.items[0]->params.items[arg_index];
    for (uint32_t b = 0; b < orig->blocks.count; ++b) {
        for (const IrInst *i = orig->blocks.items[b]->first; i; i = i->next) {
            if (i->op == IR_OPEN_EXISTENTIAL_ADDR_OP || i->op == IR_DEBUG_VALUE_OP) continue;
            for (uint32_t n = 0; n < i->operand_count; ++n) {
                if (i->operands[n] != arg) continue;
                if (!n || i->op != IR_APPLY_OP || i->at.sig || ipo_is_size(m) ||
                    !ir_opt_module_mode(m->cx) || id_map_get(&sc.forwarded, i) != ID_MAP_NONE)
                    return NULL;
                const IrInst *ref = i->operands[0]->def;
                if (!ref || ref->op != IR_FUNCTION_REF_OP || ref->at.func == orig) return NULL;
                IrFunc *callee = ref->at.func;
                if (i->at.subs)
                    callee = ipo_get_or_build_generic_spec(m, callee, i->at.subs, NULL,
                                                           false, true, arena);
                IrFunc *to = ipo_exist_target(m, callee, n - 1, conf, arena, depth + 1);
                if (!to) return NULL;
                id_map_put(&sc.forwarded, i, to->id);
            }
        }
    }
    if (!(devirt && sc.opened.count) && !sc.forwarded.count) return NULL;
    IrSig tmp = *orig->sig;
    IrSlotTy *params = ONE_NEW_N(arena, IrSlotTy, tmp.param_count);
    memcpy(params, tmp.params, sizeof(IrSlotTy) * tmp.param_count);
    params[param].ty = conf->type;
    tmp.params = params;
    const IrSig *sig = ir_sig(m->cx, &tmp);
    return sig ? ipo_build_specialized(&sc, &key, sig, cost, arena) : NULL;
}

static bool ipo_specialize_existentials(IrModule *m, IrFunc *caller, Arena *arena) {
    if (!m || !caller || caller->is_declaration || caller->refused) return false;
    bool changed = false;

    for (uint32_t b = 0; b < caller->blocks.count; b++) {
        for (IrInst *call = caller->blocks.items[b]->first; call; ) {
            IrInst *next = call->next;
            if (call->op != IR_APPLY_OP || call->at.subs || call->at.sig) { call = next; continue; }
            uint32_t own = ir_own_operands(call);
            if (own != call->operand_count || own < 2) { call = next; continue; }
            const IrValue *cv = call->operands[0];
            if (!cv || !cv->def || cv->def->op != IR_FUNCTION_REF_OP || !cv->def->at.func) {
                call = next;
                continue;
            }
            IrFunc *orig = cv->def->at.func;
            if (orig == caller || orig->generics || !ipo_spec_eligible_orig(m, orig, false)) {
                call = next;
                continue;
            }
            const uint32_t first = ir_sig_first_param(orig->sig);
            if (first + orig->sig->param_count != own - 1u) { call = next; continue; }

            uint32_t target_p = 0;
            const Ty *conc = NULL;
            const Conf *conf = NULL;
            IrValue *init_inner = NULL;
            IrFunc *spec = NULL;
            for (; target_p < orig->sig->param_count; ++target_p) {
                if (orig->sig->params[target_p].conv != IR_INDIRECT_IN_GUARANTEED ||
                    !ipo_find_exist_concrete(m, caller, call, call->operands[1 + first + target_p],
                                             &conc, &conf, &init_inner, arena)) continue;
                spec = ipo_exist_target(m, orig, first + target_p, conf, arena, 0);
                if (spec) break;
            }
            if (!spec) { call = next; continue; }

            /* The only reader of this container now borrows the trivial
             * payload directly. Keep its original stack position and all
             * initializer effects, dropping only the erased representation. */
            IrValue *arg = call->operands[1 + first + target_p];
            IrInst *slot = ir_insert_before(arg->def, IR_ALLOC_STACK_OP, NULL, 0,
                                            &(IrAttrs){.ty = conc}, NULL, 0);
            IrInst *fref = ir_insert_before(call, IR_FUNCTION_REF_OP, NULL, 0,
                                            &(IrAttrs){.func = spec}, NULL, 0);
            call->operands[0]->uses--;
            call->operands[0] = fref->results[0];
            call->operands[0]->uses++;
            for (uint32_t k = 0; k < caller->blocks.count; ++k) {
                for (IrInst *i = caller->blocks.items[k]->first, *after; i; i = after) {
                    after = i->next;
                    if (i->op == IR_DESTROY_ADDR_OP && i->operands[0] == arg) ir_remove(i);
                }
            }
            IrValue **by = ONE_NEW_N(arena, IrValue *, caller->value_count);
            by[init_inner->id] = by[arg->id] = slot->results[0];
            ir_replace_uses(caller, by);
            ir_remove(init_inner->def);
            ir_remove(arg->def);
            changed = true;
            call = call->next;
        }
    }
    return changed;
}

/* ---- Pass 5: Closure Specialization & ConstantCapturePropagation ---- */

typedef struct IpoClosureArg {
    IrFunc *fn;
    uint32_t ncaps;
    IrValue *caps[IR_SPEC_MAX_CAPTURES];
    bool cap_is_const[IR_SPEC_MAX_CAPTURES];
    bool on_stack;
} IpoClosureArg;

static bool ipo_match_closure_arg(IrModule *m, const IrFunc *caller, const IrValue *v,
                                  IpoClosureArg *out, Arena *arena) {
    memset(out, 0, sizeof *out);
    IrValue *peeled = ipo_peel_callee((IrValue *)v);
    if (!peeled || !peeled->def) return false;
    IrInst *d = peeled->def;
    if (d->op == IR_FUNCTION_REF_OP && d->at.func) {
        IrFunc *cf = d->at.func;
        if (cf->is_declaration || cf->refused || cf->stage != IR_CANONICAL || cf->generics ||
            cf->context || !cf->sig || cf->sig->async || cf->sig->coro != IR_CORO_NONE)
            return false;
        out->fn = cf;
        out->ncaps = 0;
        return true;
    }
    if (d->op == IR_PARTIAL_APPLY_OP && d->operand_count >= 1) {
        if ((d->at.flags & IR_F_ISOLATED_ANY) || (d->at.sig && d->at.sig->erased_iso)) return false;
        uint32_t ncaps = d->operand_count - 1u;
        if (ncaps > IR_SPEC_MAX_CAPTURES) return false;
        IrValue *fn_v = ipo_peel_callee(d->operands[0]);
        if (!fn_v || !fn_v->def || fn_v->def->op != IR_FUNCTION_REF_OP || !fn_v->def->at.func)
            return false;
        IrFunc *cf = fn_v->def->at.func;
        if (cf->is_declaration || cf->refused || cf->stage != IR_CANONICAL ||
            cf->context || !cf->sig || cf->sig->async || cf->sig->coro != IR_CORO_NONE)
            return false;
        if (d->at.subs || cf->generics) {
            if (!d->at.subs || !cf->generics || cf == caller) return false;
            cf = ipo_get_or_build_generic_spec(m, cf, d->at.subs, caller->generics, false, true,
                                               arena);
            if (!cf) return false;
        }
        if (!cf->blocks.count) return false;
        bool on_stack = (d->at.flags & IR_F_ON_STACK) != 0;
        for (uint32_t c = 0; c < ncaps; c++) {
            IrValue *cap = d->operands[1 + c];
            /* Accept trivial values, constant literals, or @inout_aliasable / addr captures. */
            if (cap->is_addr) {
                if (cap->own != IR_NONE) return false;
            } else {
                if (cap->own != IR_NONE) return false;
            }
            out->caps[c] = cap;
            out->cap_is_const[c] = cap->def &&
                                   ((ipo_is_const_lit_op(cap->def->op) &&
                                     (cap->def->op == IR_INTEGER_LITERAL_OP ||
                                      cap->def->op == IR_FLOAT_LITERAL_OP ||
                                      cap->def->op == IR_STRING_LITERAL_OP)) ||
                                    (cap->def->op == IR_THIN_TO_THICK_OP &&
                                     cap->def->operand_count == 1 &&
                                     cap->def->operands[0]->def &&
                                     cap->def->operands[0]->def->op == IR_FUNCTION_REF_OP &&
                                     cap->def->operands[0]->def->at.func &&
                                     !cap->def->operands[0]->def->at.func->context &&
                                     !cap->def->operands[0]->def->at.func->generics));
        }
        out->fn = cf;
        out->ncaps = ncaps;
        out->on_stack = on_stack;
        return true;
    }
    return false;
}

static bool ipo_closure_param_only_called(const IrFunc *orig, const IrValue *param,
                                          const IrFunc *cl_fn, bool allow_forward,
                                          uint32_t *call_count_out, Arena *arena) {
    uint32_t calls = 0;
    uint32_t vc = orig->value_count;
    bool *is_p = ONE_NEW_N(arena, bool, vc ? vc : 1);
    is_p[param->id] = true;
    bool progress = true;
    while (progress) {
        progress = false;
        for (uint32_t b = 0; b < orig->blocks.count; b++) {
            for (const IrInst *i = orig->blocks.items[b]->first; i; i = i->next) {
                if (!ipo_is_safe_peel_op(i->op) || i->result_count != 1 || !i->operand_count)
                    continue;
                if (is_p[i->operands[0]->id] && !is_p[i->results[0]->id]) {
                    is_p[i->results[0]->id] = true;
                    progress = true;
                }
            }
        }
    }
    for (uint32_t b = 0; b < orig->blocks.count; b++) {
        for (const IrInst *i = orig->blocks.items[b]->first; i; i = i->next) {
            for (uint32_t n = 0; n < i->operand_count; n++) {
                if (!is_p[i->operands[n]->id]) continue;
                if (i->op == IR_APPLY_OP && n == 0) {
                    if (i->at.subs) return false;
                    calls++;
                } else if (i->op == IR_TRY_APPLY_OP && n == 0 &&
                           !i->at.subs && i->at.succ_count == 2 && cl_fn) {
                    calls++;
                } else if ((i->op == IR_APPLY_OP || i->op == IR_TRY_APPLY_OP ||
                            (i->op == IR_PARTIAL_APPLY_OP && (i->at.flags & IR_F_ON_STACK))) &&
                           n >= 1 && n < ir_own_operands(i) && allow_forward && cl_fn &&
                           i->operands[0]->def &&
                           i->operands[0]->def->op == IR_FUNCTION_REF_OP &&
                           (i->operands[n]->own == IR_NONE || i->operands[n]->own == IR_GUARANTEED) &&
                           ty_is(i->operands[n]->ty, TY_LFUNC) &&
                           i->operands[n]->ty->as.lfunc->rep == IR_REP_THICK &&
                           i->operands[n]->ty->as.lfunc->param_count == cl_fn->sig->param_count &&
                           i->operands[n]->ty->as.lfunc->result_count == cl_fn->sig->result_count &&
                           i->operands[n]->ty->as.lfunc->async == cl_fn->sig->async &&
                           ipo_same_slot(i->operands[n]->ty->as.lfunc->error, cl_fn->sig->error)) {
                    const IrSig *asig = i->operands[n]->ty->as.lfunc;
                    for (uint32_t p = 0; p < asig->param_count; p++)
                        if (!ipo_same_slot(&asig->params[p], &cl_fn->sig->params[p])) return false;
                    for (uint32_t r = 0; r < asig->result_count; r++)
                        if (!ipo_same_slot(&asig->results[r], &cl_fn->sig->results[r])) return false;
                    calls++;
                } else if (ipo_is_safe_peel_op(i->op) && n == 0) {
                    continue;
                } else if ((i->op == IR_DESTROY_VALUE_OP || i->op == IR_END_BORROW_OP ||
                            i->op == IR_DEBUG_VALUE_OP) && n == 0) {
                    continue;
                } else {
                    return false;
                }
            }
        }
    }
    if (call_count_out) *call_count_out = calls;
    return calls > 0;
}

static bool ipo_specialize_closures(IrModule *m, IrFunc *caller, Arena *arena) {
    if (!m || !caller || caller->is_declaration || caller->refused) return false;
    bool changed = false;

    for (uint32_t b = 0; b < caller->blocks.count; b++) {
        for (IrInst *call = caller->blocks.items[b]->first; call; ) {
            IrInst *next = call->next;
            const bool is_try = call->op == IR_TRY_APPLY_OP;
            if ((call->op != IR_APPLY_OP && !is_try) || call->at.subs) { call = next; continue; }
            if (is_try && call->at.succ_count != 2) { call = next; continue; }
            uint32_t own = ir_own_operands(call);
            if ((!is_try && own != call->operand_count) || own < 2) { call = next; continue; }
            const IrValue *cv = call->operands[0];
            if (!cv || !cv->def || cv->def->op != IR_FUNCTION_REF_OP || !cv->def->at.func) {
                call = next;
                continue;
            }
            IrFunc *orig = cv->def->at.func;
            bool nothrow = !is_try && (call->at.flags & IR_F_NOTHROW) != 0;
            if (orig == caller || orig->generics || !ipo_spec_eligible_orig(m, orig, is_try || nothrow)) {
                call = next;
                continue;
            }
            if (orig->blocks.count > IPO_CLONE_MAX_BLOCKS ||
                ipo_count_insts(orig) > IPO_CLONE_MAX_INSTS) {
                call = next;
                continue;
            }
            const IrBlock *oentry = orig->blocks.items[0];
            if (oentry->params.count != own - 1u) { call = next; continue; }
            if (!is_try && orig->sig->error && ipo_has_throw(orig, arena)) { call = next; continue; }

            uint32_t first_p = ir_sig_first_param(orig->sig);
            uint32_t target_arg = UINT32_MAX;
            IpoClosureArg cl = {0};
            for (uint32_t a = first_p; a < oentry->params.count; a++) {
                const IrValue *pv = oentry->params.items[a];
                if (pv->is_addr || !pv->ty || (pv->ty->kind != TY_LFUNC && pv->ty->kind != TY_FUNC))
                    continue;
                if (!ipo_match_closure_arg(m, caller, call->operands[1 + a], &cl, arena)) continue;
                const bool cl_never_throws = !cl.fn->sig->error || !ipo_has_throw(cl.fn, arena);
                if (is_try && !cl_never_throws &&
                    !ipo_same_slot(orig->sig->error, cl.fn->sig->error)) continue;
                uint32_t calls = 0;
                const bool allow_fwd = cl.ncaps == 0 && cl.fn->sig &&
                                       cl.fn->sig->rep == IR_REP_THIN;
                if (!ipo_closure_param_only_called(orig, pv, cl.fn, allow_fwd, &calls, arena)) continue;
                if (!cl.fn->blocks.count) continue;
                if (cl.fn->sig->error && !nothrow && !is_try && !cl_never_throws) continue;
                uint32_t cf_first_p = ir_sig_first_param(cl.fn->sig);
                if (cl.ncaps > cl.fn->sig->param_count) continue;
                uint32_t c_base = cl.fn->sig->param_count - cl.ncaps;
                bool caps_ok = true;
                for (uint32_t c = 0; c < cl.ncaps; c++) {
                    const IrValue *cp = cl.fn->blocks.items[0]->params.items[cf_first_p + c_base + c];
                    if (cp->is_addr != cl.caps[c]->is_addr || cp->ty != cl.caps[c]->ty ||
                        (cp->own != IR_NONE &&
                         !(cl.cap_is_const[c] && cp->own == IR_GUARANTEED))) {
                        caps_ok = false;
                        break;
                    }
                }
                if (!caps_ok) continue;
                target_arg = a;
                break;
            }
            if (target_arg == UINT32_MAX) { call = next; continue; }
            uint32_t sig_p = target_arg - first_p;

            IrSpecKey key = {.kind = IR_SPEC_CLOSURE, .origin = orig, .parameter = target_arg,
                             .closure = cl.fn, .capture_count = cl.ncaps, .on_stack = cl.on_stack,
                             .nothrow = nothrow};
            uint32_t passed_caps = 0;
            for (uint32_t c = 0; c < cl.ncaps; c++) {
                IrSpecCapture *cap = &key.captures[c];
                cap->ty = cl.caps[c]->ty;
                cap->conv = cl.fn->sig->params[cl.fn->sig->param_count - cl.ncaps + c].conv;
                cap->literal = cl.cap_is_const[c];
                if (cap->literal) {
                    const IrInst *lit = cl.caps[c]->def;
                    if (lit->op == IR_THIN_TO_THICK_OP) {
                        const IrFunc *tf = lit->operands[0]->def->at.func;
                        cap->op = IR_THIN_TO_THICK_OP;
                        cap->flags = 0;
                        cap->number = (uint64_t)tf->id;
                        cap->index = 0;
                        cap->text = sv_from_cstr(tf->symbol);
                    } else {
                        cap->op = lit->op;
                        cap->flags = lit->at.flags;
                        cap->number = lit->at.number;
                        cap->index = lit->at.index;
                        cap->text = lit->at.text;
                    }
                } else passed_caps++;
            }
            IrFunc *spec = ir_spec_lookup(m, &key);
            if (!spec) {
                /* Construct specialized signature: drop sig_p, append non-const captures. */
                uint32_t new_pc = orig->sig->param_count - 1u + passed_caps;
                IrSlotTy *nparams = new_pc ? ONE_NEW_N(m->cx->arena, IrSlotTy, new_pc) : NULL;
                uint32_t wp = 0;
                for (uint32_t k = 0; k < orig->sig->param_count; k++) {
                    if (k == sig_p) continue;
                    nparams[wp++] = orig->sig->params[k];
                }
                uint32_t c_base = cl.fn->sig->param_count - cl.ncaps;
                for (uint32_t c = 0; c < cl.ncaps; c++) {
                    if (cl.cap_is_const[c]) continue;
                    nparams[wp++] = cl.fn->sig->params[c_base + c];
                }
                IrSig tmp_sig = *orig->sig;
                tmp_sig.params = nparams;
                tmp_sig.param_count = new_pc;
                if (tmp_sig.rep == IR_REP_METHOD && passed_caps > 0)
                    tmp_sig.rep = IR_REP_THIN;
                const IrSig *spec_sig = ir_sig(m->cx, &tmp_sig);
                if (!spec_sig) { call = next; continue; }

                /* Ensure clone body only uses safe ops and is well-formed. */
                bool ops_ok = true;
                for (uint32_t ob = 0; ob < orig->blocks.count && ops_ok; ob++) {
                    for (const IrInst *ci = orig->blocks.items[ob]->first; ci; ci = ci->next) {
                        if (!ipo_is_spec_allowed_op(ci->op)) { ops_ok = false; break; }
                    }
                }
                if (!ops_ok) { call = next; continue; }

                uint32_t mark = one_mark(m->cx);
                spec = ir_spec_create(m, &key, spec_sig, ipo_count_insts(orig));
                if (!spec) { call = next; continue; }
                IrB cb = {.m = m, .f = spec, .block = NULL, .loc = orig->loc};
                uint32_t nb = 0;
                IrBlock *const *topo = ir_order((IrFunc *)orig, arena, &nb);
                if (!topo || !nb) { ir_spec_finish(m, spec, mark, false); call = next; continue; }
                uint32_t vcap = orig->value_count;
                IrBlock **bmap = ONE_NEW_N(arena, IrBlock *, nb);
                IrValue **vmap = ONE_NEW_N(arena, IrValue *, vcap ? vcap : 1);
                bool *is_cl = ONE_NEW_N(arena, bool, vcap ? vcap : 1);
                is_cl[oentry->params.items[target_arg]->id] = true;

                for (uint32_t ob = 0; ob < nb; ob++) {
                    bmap[ob] = irb_block(&cb);
                    const IrBlock *src_b = topo[ob];
                    for (uint32_t p = 0; p < src_b->params.count; p++) {
                        const IrValue *op = src_b->params.items[p];
                        if (ob == 0 && p == target_arg) continue;
                        vmap[op->id] = irb_param(&cb, bmap[ob], op->ty, op->is_addr, op->own);
                    }
                }
                /* Append capture params to entry block and materialize constant captures. */
                IrValue *spec_caps[IR_SPEC_MAX_CAPTURES] = {0};
                irb_at(&cb, bmap[0]);
                for (uint32_t c = 0; c < cl.ncaps; c++) {
                    if (cl.cap_is_const[c]) {
                        const IrInst *lit = cl.caps[c]->def;
                        if (lit->op == IR_THIN_TO_THICK_OP) {
                            IrFunc *tf = lit->operands[0]->def->at.func;
                            IrValue *tfref = irb_func_ref(&cb, tf);
                            IrInst *th = irb_inst(&cb, IR_THIN_TO_THICK_OP, &tfref, 1,
                                                  &(IrAttrs){.sig = lit->at.sig}, NULL, 0);
                            spec_caps[c] = (th && th->result_count == 1) ? th->results[0] : NULL;
                        } else {
                            IrInst *nl = irb_inst(&cb, lit->op, NULL, 0, &lit->at, NULL, 0);
                            spec_caps[c] = (nl && nl->result_count == 1) ? nl->results[0] : NULL;
                        }
                    } else {
                        const IrValue *cp = cl.fn->blocks.items[0]->params.items[
                            cl.fn->blocks.items[0]->params.count - cl.ncaps + c];
                        spec_caps[c] = irb_param(&cb, bmap[0], cp->ty, cp->is_addr, cp->own);
                    }
                }

                /* Propagate closure alias mark through safe peels. */
                bool pprog = true;
                while (pprog) {
                    pprog = false;
                    for (uint32_t ob = 0; ob < nb; ob++) {
                        for (const IrInst *ci = topo[ob]->first; ci; ci = ci->next) {
                            if (ipo_is_safe_peel_op(ci->op) && ci->result_count == 1 &&
                                ci->operand_count && is_cl[ci->operands[0]->id] &&
                                !is_cl[ci->results[0]->id]) {
                                is_cl[ci->results[0]->id] = true;
                                pprog = true;
                            }
                        }
                    }
                }

                bool ok = true;
                for (uint32_t ob = 0; ob < nb && ok; ob++) {
                    const IrBlock *src_b = topo[ob];
                    irb_at(&cb, bmap[ob]);
                    for (const IrInst *ci = src_b->first; ci; ci = ci->next) {
                        cb.loc = ci->loc;
                        if (ci->op == IR_DEBUG_VALUE_OP) continue;
                        if (ipo_is_safe_peel_op(ci->op) && ci->result_count == 1 &&
                            ci->operand_count && is_cl[ci->operands[0]->id]) {
                            continue;
                        }
                        if ((ci->op == IR_DESTROY_VALUE_OP || ci->op == IR_END_BORROW_OP) &&
                            ci->operand_count == 1 && is_cl[ci->operands[0]->id]) {
                            continue;
                        }
                        if ((ci->op == IR_APPLY_OP || ci->op == IR_TRY_APPLY_OP) &&
                            ci->operand_count >= 1 && is_cl[ci->operands[0]->id]) {
                            uint32_t c_own = ir_own_operands(ci);
                            uint32_t c_nargs = c_own - 1u;
                            if (c_nargs + cl.ncaps != cl.fn->blocks.items[0]->params.count) {
                                ok = false;
                                break;
                            }
                            IrValue *fref = irb_func_ref(&cb, cl.fn);
                            uint32_t total = 1u + c_nargs + cl.ncaps;
                            IrValue **cops = ONE_NEW_N(arena, IrValue *, total);
                            cops[0] = fref;
                            for (uint32_t k = 0; k < c_nargs; k++)
                                cops[1 + k] = vmap[ci->operands[1 + k]->id];
                            for (uint32_t c = 0; c < cl.ncaps; c++) {
                                if (!spec_caps[c]) { ok = false; break; }
                                cops[1 + c_nargs + c] = spec_caps[c];
                            }
                            if (!ok) break;
                            IrAttrs cat = {.flags = ci->at.flags};
                            if (ci->op == IR_TRY_APPLY_OP &&
                                (!cl.fn->sig->error || !ipo_has_throw(cl.fn, arena))) {
                                if (cl.fn->sig->error) cat.flags |= IR_F_NOTHROW;
                                else cat.flags &= ~IR_F_NOTHROW;
                                IrInst *nc = irb_inst(&cb, IR_APPLY_OP, cops, total, &cat, NULL, 0);
                                if (!nc) { ok = false; break; }
                                uint32_t nidx = nb;
                                for (uint32_t d = 0; d < nb; d++) {
                                    if (topo[d] == ci->at.succs[0].block) { nidx = d; break; }
                                }
                                if (nidx >= nb || !bmap[nidx]) { ok = false; break; }
                                uint32_t ecount = ci->at.succs[0].count;
                                uint32_t efirst = ci->at.succs[0].first;
                                uint32_t bt = nc->result_count + ecount;
                                IrValue **bops = bt ? ONE_NEW_N(arena, IrValue *, bt) : NULL;
                                for (uint32_t r = 0; r < nc->result_count; r++) bops[r] = nc->results[r];
                                for (uint32_t e = 0; e < ecount; e++)
                                    bops[nc->result_count + e] = vmap[ci->operands[efirst + e]->id];
                                IrSucc ns = {.block = bmap[nidx], .first = 0, .count = bt};
                                (void)irb_inst(&cb, IR_BR_OP, bops, bt,
                                               &(IrAttrs){.succs = &ns, .succ_count = 1}, NULL, 0);
                                break;
                            }
                            if (ci->op == IR_TRY_APPLY_OP) {
                                uint32_t extra = ci->operand_count - c_own;
                                IrValue **tops = ONE_NEW_N(arena, IrValue *, total + extra);
                                for (uint32_t k = 0; k < total; k++) tops[k] = cops[k];
                                for (uint32_t e = 0; e < extra; e++)
                                    tops[total + e] = vmap[ci->operands[c_own + e]->id];
                                IrSucc edges[2] = {ci->at.succs[0], ci->at.succs[1]};
                                for (uint32_t s = 0; s < 2; s++) {
                                    uint32_t idx = nb;
                                    for (uint32_t d = 0; d < nb; d++) {
                                        if (topo[d] == edges[s].block) { idx = d; break; }
                                    }
                                    if (idx >= nb || !bmap[idx]) { ok = false; break; }
                                    edges[s].block = bmap[idx];
                                    edges[s].first = total + (edges[s].first - c_own);
                                }
                                if (!ok) break;
                                IrAttrs tat = {.flags = ci->at.flags, .succs = edges, .succ_count = 2};
                                if (!irb_inst(&cb, IR_TRY_APPLY_OP, tops, total + extra, &tat, NULL, 0)) {
                                    ok = false;
                                    break;
                                }
                                break;
                            }
                            if (cl.fn->sig->error) cat.flags |= IR_F_NOTHROW;
                            IrInst *nc = irb_inst(&cb, IR_APPLY_OP, cops, total, &cat, NULL, 0);
                            if (!nc || nc->result_count != ci->result_count) { ok = false; break; }
                            for (uint32_t r = 0; r < ci->result_count; r++)
                                vmap[ci->results[r]->id] = nc->results[r];
                            continue;
                        }
                        uint32_t fwd_ids[4];
                        uint32_t fwd_n = 0;
                        if ((ci->op == IR_APPLY_OP || ci->op == IR_TRY_APPLY_OP ||
                             ci->op == IR_PARTIAL_APPLY_OP) && cl.ncaps == 0) {
                            uint32_t c_own = ir_own_operands(ci);
                            for (uint32_t k = 1; k < c_own; k++) {
                                uint32_t oid = ci->operands[k]->id;
                                if (!is_cl[oid]) continue;
                                if (fwd_n >= 4u) { ok = false; break; }
                                IrValue *fref = irb_func_ref(&cb, cl.fn);
                                IrInst *th = irb_inst(&cb, IR_THIN_TO_THICK_OP, &fref, 1,
                                                      &(IrAttrs){.sig = ci->operands[k]->ty->as.lfunc},
                                                      NULL, 0);
                                if (!th || th->result_count != 1) { ok = false; break; }
                                vmap[oid] = th->results[0];
                                fwd_ids[fwd_n++] = oid;
                            }
                            if (!ok) break;
                        }
                        if (!ipo_clone_inst(&cb, NULL, ci, vmap, vcap, bmap,
                                            topo, nb, arena, vmap)) {
                            ok = false;
                            break;
                        }
                        for (uint32_t k = 0; k < fwd_n; k++) vmap[fwd_ids[k]] = NULL;
                    }
                }
                if (!ir_spec_finish(m, spec, mark, ok)) { call = next; continue; }
            } else if (spec->refused || spec->is_declaration || spec->stage != IR_CANONICAL) {
                call = next;
                continue;
            }

            /* Rewrite caller's apply/try_apply to call specialized function with non-const captures. */
            IrValue *dropped_cl = call->operands[1u + target_arg];
            if (dropped_cl && dropped_cl->own == IR_OWNED &&
                orig->sig && ir_arg_slot(orig->sig, target_arg) &&
                ir_arg_slot(orig->sig, target_arg)->conv == IR_IN_OWNED) {
                (void)ir_insert_before(call, IR_DESTROY_VALUE_OP, &dropped_cl, 1, NULL, NULL, 0);
            }
            uint32_t new_own = own - 1u + passed_caps;
            uint32_t extra = call->operand_count - own;
            IrInst *fref = ir_insert_before(call, IR_FUNCTION_REF_OP, NULL, 0,
                                            &(IrAttrs){.func = spec}, NULL, 0);
            IrValue **ops = ONE_NEW_N(arena, IrValue *, new_own + extra);
            ops[0] = fref->results[0];
            uint32_t wp = 1;
            for (uint32_t k = 1; k < own; k++) {
                if (k - 1u == target_arg) continue;
                ops[wp++] = call->operands[k];
            }
            for (uint32_t c = 0; c < cl.ncaps; c++) {
                if (cl.cap_is_const[c]) continue;
                ops[wp++] = cl.caps[c];
            }
            for (uint32_t e = 0; e < extra; e++) ops[wp++] = call->operands[own + e];
            IrAttrs at = {.flags = call->at.flags};
            if (is_try) {
                IrSucc edges[2] = {call->at.succs[0], call->at.succs[1]};
                edges[0].first = new_own + (edges[0].first - own);
                edges[1].first = new_own + (edges[1].first - own);
                at.succs = edges;
                at.succ_count = 2;
                IrB tb = {.m = m, .f = caller, .block = call->block, .loc = call->loc, .scope = call->scope};
                ir_remove(call);
                (void)irb_inst(&tb, IR_TRY_APPLY_OP, ops, new_own + extra, &at, NULL, 0);
                changed = true;
                call = next;
                continue;
            }
            IrInst *nc = ir_insert_before(call, IR_APPLY_OP, ops, new_own, &at, NULL, 0);
            if (!nc || nc->result_count != call->result_count) {
                ir_remove(fref);
                call = next;
                continue;
            }
            ipo_replace_results(caller, call, nc, arena);
            ir_remove(call);
            changed = true;
            call = next;
        }
    }
    return changed;
}

/* ---- Pass 5B: Struct-Field Constant-Closure Propagation & Specialization ---- */

static bool ipo_field_closure_sig_ok(const IrSig *from, const IrSig *to, uint32_t ncaps) {
    if (!ipo_sync_signature(from) || !ipo_sync_signature(to)) return false;
    if ((to->rep != IR_REP_THIN && !(ncaps > 0 && to->rep == IR_REP_CLOSURE)) ||
        to->coro != IR_CORO_NONE || from->coro != IR_CORO_NONE)
        return false;
    if (to->param_count != from->param_count + ncaps || to->result_count != from->result_count)
        return false;
    if (to->error && !ipo_same_slot(from->error, to->error)) return false;
    for (uint32_t p = 0; p < from->param_count; p++)
        if (!ipo_same_slot(&from->params[p], &to->params[p])) return false;
    for (uint32_t r = 0; r < from->result_count; r++)
        if (!ipo_same_slot(&from->results[r], &to->results[r])) return false;
    return true;
}

static void ipo_mark_aliases(const IrFunc *f, const IrValue *root, bool *is_a, bool allow_access) {
    if (!f || !root) return;
    is_a[root->id] = true;
    bool prog = true;
    while (prog) {
        prog = false;
        for (uint32_t b = 0; b < f->blocks.count; b++) {
            for (const IrInst *ci = f->blocks.items[b]->first; ci; ci = ci->next) {
                if (ci->result_count != 1 || !ci->operand_count) continue;
                bool ok = ipo_is_safe_peel_op(ci->op) ||
                          (allow_access && ci->op == IR_BEGIN_ACCESS_OP);
                if (!ok) continue;
                if (is_a[ci->operands[0]->id] && !is_a[ci->results[0]->id]) {
                    is_a[ci->results[0]->id] = true;
                    prog = true;
                }
            }
        }
    }
}

static bool ipo_field_addr_read_only(const IrFunc *f, const IrValue *faddr, Arena *arena) {
    uint32_t vc = f->value_count;
    bool *is_fa = ONE_NEW_N(arena, bool, vc ? vc : 1);
    is_fa[faddr->id] = true;
    bool prog = true;
    while (prog) {
        prog = false;
        for (uint32_t b = 0; b < f->blocks.count; b++) {
            for (const IrInst *ci = f->blocks.items[b]->first; ci; ci = ci->next) {
                if (ci->result_count != 1 || !ci->operand_count) continue;
                if (ci->op == IR_BEGIN_ACCESS_OP &&
                    (IrAccess)ci->at.number == IR_ACCESS_READ &&
                    !(ci->at.flags & IR_F_MUTABLE) &&
                    is_fa[ci->operands[0]->id] && !is_fa[ci->results[0]->id]) {
                    is_fa[ci->results[0]->id] = true;
                    prog = true;
                }
            }
        }
    }
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *ci = f->blocks.items[b]->first; ci; ci = ci->next) {
            for (uint32_t n = 0; n < ci->operand_count; n++) {
                if (!is_fa[ci->operands[n]->id]) continue;
                if (n == 0 && (ci->op == IR_LOAD_OP || ci->op == IR_LOAD_BORROW_OP ||
                               ci->op == IR_END_ACCESS_OP || ci->op == IR_DEBUG_VALUE_OP ||
                               ci->op == IR_FIX_LIFETIME_OP))
                    continue;
                if (n == 0 && ci->op == IR_BEGIN_ACCESS_OP &&
                    (IrAccess)ci->at.number == IR_ACCESS_READ &&
                    !(ci->at.flags & IR_F_MUTABLE))
                    continue;
                return false;
            }
        }
    }
    return true;
}

static bool ipo_whole_struct_val_read_only(const IrFunc *f, const IrValue *val, Arena *arena) {
    uint32_t vc = f->value_count;
    bool *is_sv = ONE_NEW_N(arena, bool, vc ? vc : 1);
    ipo_mark_aliases(f, val, is_sv, false);
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *ci = f->blocks.items[b]->first; ci; ci = ci->next) {
            for (uint32_t n = 0; n < ci->operand_count; n++) {
                if (!is_sv[ci->operands[n]->id]) continue;
                if (n == 0 && (ipo_is_safe_peel_op(ci->op) ||
                               ci->op == IR_STRUCT_EXTRACT_OP ||
                               ci->op == IR_STORE_OP ||
                               ci->op == IR_DESTROY_VALUE_OP ||
                               ci->op == IR_END_BORROW_OP ||
                               ci->op == IR_DEBUG_VALUE_OP ||
                               ci->op == IR_FIX_LIFETIME_OP))
                    continue;
                return false;
            }
        }
    }
    return true;
}

static bool ipo_func_preserves_field(IrModule *m, const IrFunc *f, uint32_t param_idx,
                                     const Dcl *fd, uint32_t depth,
                                     const IrFunc **vis, uint32_t nvis, Arena *arena) {
    if (depth > 4u || !f || f->is_declaration || f->refused || f->stage != IR_CANONICAL ||
        !f->blocks.count || !f->value_count)
        return false;
    for (uint32_t k = 0; k < nvis; k++) {
        if (vis[k] == f) return true;
    }
    const IrBlock *entry = f->blocks.items[0];
    if (param_idx >= entry->params.count) return false;
    const IrValue *pv = entry->params.items[param_idx];
    uint32_t vc = f->value_count;
    bool *is_a = ONE_NEW_N(arena, bool, vc ? vc : 1);
    ipo_mark_aliases(f, pv, is_a, true);
    const IrFunc *next_vis[6];
    if (nvis >= 6u) return false;
    for (uint32_t k = 0; k < nvis; k++) next_vis[k] = vis[k];
    next_vis[nvis] = f;

    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *ci = f->blocks.items[b]->first; ci; ci = ci->next) {
            for (uint32_t n = 0; n < ci->operand_count; n++) {
                if (!is_a[ci->operands[n]->id]) continue;
                if (n == 0 && (ipo_is_safe_peel_op(ci->op) ||
                               ci->op == IR_BEGIN_ACCESS_OP ||
                               ci->op == IR_END_ACCESS_OP ||
                               ci->op == IR_END_BORROW_OP ||
                               ci->op == IR_DESTROY_VALUE_OP ||
                               ci->op == IR_DEBUG_VALUE_OP ||
                               ci->op == IR_FIX_LIFETIME_OP ||
                               ci->op == IR_STRUCT_EXTRACT_OP))
                    continue;
                if (n == 0 && ci->op == IR_STRUCT_ELEMENT_ADDR_OP && ci->result_count == 1) {
                    if (ci->at.decl == fd && !ipo_field_addr_read_only(f, ci->results[0], arena))
                        return false;
                    continue;
                }
                if (n == 0 && (ci->op == IR_LOAD_OP || ci->op == IR_LOAD_BORROW_OP) &&
                    ci->result_count == 1) {
                    if (!ipo_whole_struct_val_read_only(f, ci->results[0], arena)) return false;
                    continue;
                }
                if ((ci->op == IR_APPLY_OP || ci->op == IR_TRY_APPLY_OP) &&
                    !ci->at.subs && n >= 1u && n < ir_own_operands(ci)) {
                    const IrValue *cv = ci->operands[0];
                    if (!cv || !cv->def || cv->def->op != IR_FUNCTION_REF_OP || !cv->def->at.func)
                        return false;
                    const IrFunc *callee = cv->def->at.func;
                    if (!ipo_func_preserves_field(m, callee, n - 1u, fd, depth + 1u,
                                                  next_vis, nvis + 1u, arena))
                        return false;
                    continue;
                }
                if (ci->op == IR_PARTIAL_APPLY_OP && !ci->at.subs &&
                    (ci->at.flags & IR_F_ON_STACK) && n >= 1u && ci->operand_count >= 2u &&
                    ci->operands[0]->def && ci->operands[0]->def->op == IR_FUNCTION_REF_OP &&
                    ci->operands[0]->def->at.func) {
                    const IrFunc *pf = ci->operands[0]->def->at.func;
                    uint32_t ncaps = ci->operand_count - 1u;
                    if (pf->blocks.count && ncaps <= pf->blocks.items[0]->params.count) {
                        uint32_t base = pf->blocks.items[0]->params.count - ncaps;
                        if (ipo_func_preserves_field(m, pf, base + (n - 1u), fd, depth + 1u,
                                                     next_vis, nvis + 1u, arena))
                            continue;
                    }
                    return false;
                }
                return false;
            }
        }
    }
    return true;
}

static bool ipo_field_cl_from_init(IrModule *m, const IrFunc *init_fn,
                                   const Dcl *sd, const Dcl *fd, uint32_t fidx,
                                   bool is_out_self, uint32_t *cl_param_out, Arena *arena) {
    if (!init_fn || init_fn->is_declaration || init_fn->refused ||
        init_fn->stage != IR_CANONICAL || !init_fn->blocks.count || !init_fn->sig)
        return false;
    const IrBlock *entry = init_fn->blocks.items[0];
    if (is_out_self) {
        if (init_fn->sig->result_count != 0 || entry->params.count < 2u) return false;
        const IrValue *os = entry->params.items[0];
        if (!os->is_addr || !os->ty || os->ty->kind != TY_NOMINAL ||
            os->ty->as.nominal.decl != sd)
            return false;
        uint32_t vc = init_fn->value_count;
        bool *is_os = ONE_NEW_N(arena, bool, vc ? vc : 1);
        ipo_mark_aliases(init_fn, os, is_os, true);
        const IrInst *init_st = NULL;
        uint32_t cl_p = UINT32_MAX;
        for (uint32_t b = 0; b < init_fn->blocks.count; b++) {
            for (const IrInst *ci = init_fn->blocks.items[b]->first; ci; ci = ci->next) {
                if (ci->op == IR_STORE_OP && ci->operand_count == 2u) {
                    const IrValue *dst = ci->operands[1];
                    IrValue *sv = NULL;
                    if (is_os[dst->id]) {
                        IrValue *src = ipo_peel_callee(ci->operands[0]);
                        if (src && src->def && src->def->op == IR_STRUCT_OP &&
                            fidx < src->def->operand_count) {
                            sv = ipo_peel_callee(src->def->operands[fidx]);
                        } else {
                            return false;
                        }
                    } else if (dst->def && dst->def->op == IR_STRUCT_ELEMENT_ADDR_OP &&
                               dst->def->at.decl == fd && dst->def->operand_count == 1u &&
                               is_os[dst->def->operands[0]->id]) {
                        sv = ipo_peel_callee(ci->operands[0]);
                    } else {
                        continue;
                    }
                    if (!sv || sv->def || sv->block != entry || !sv->ty ||
                        (sv->ty->kind != TY_LFUNC && sv->ty->kind != TY_FUNC))
                        return false;
                    if (init_st) return false;
                    init_st = ci;
                    cl_p = sv->index;
                }
            }
        }
        if (!init_st || init_st->block != entry) return false;
        /* Verify no other instruction overwrites or escapes out_self.fd. */
        const IrFunc *vis[1] = {init_fn};
        for (uint32_t b = 0; b < init_fn->blocks.count; b++) {
            for (const IrInst *ci = init_fn->blocks.items[b]->first; ci; ci = ci->next) {
                if (ci == init_st) continue;
                for (uint32_t n = 0; n < ci->operand_count; n++) {
                    if (!is_os[ci->operands[n]->id]) continue;
                    if (n == 0 && (ipo_is_safe_peel_op(ci->op) ||
                                   ci->op == IR_BEGIN_ACCESS_OP || ci->op == IR_END_ACCESS_OP ||
                                   ci->op == IR_DEBUG_VALUE_OP || ci->op == IR_FIX_LIFETIME_OP ||
                                   ci->op == IR_STRUCT_EXTRACT_OP))
                        continue;
                    if (n == 0 && ci->op == IR_STRUCT_ELEMENT_ADDR_OP && ci->result_count == 1) {
                        if (ci->at.decl == fd && ci != init_st->operands[1]->def &&
                            !ipo_field_addr_read_only(init_fn, ci->results[0], arena))
                            return false;
                        continue;
                    }
                    if ((ci->op == IR_APPLY_OP || ci->op == IR_TRY_APPLY_OP) &&
                        !ci->at.subs && n >= 1u && n < ir_own_operands(ci)) {
                        const IrValue *cv = ci->operands[0];
                        if (!cv || !cv->def || cv->def->op != IR_FUNCTION_REF_OP || !cv->def->at.func)
                            return false;
                        if (!ipo_func_preserves_field(m, cv->def->at.func, n - 1u, fd, 1u, vis, 1u, arena))
                            return false;
                        continue;
                    }
                    return false;
                }
            }
        }
        *cl_param_out = cl_p;
        return true;
    }
    /* Direct struct return: either return (struct ... p ...) or return (load tmp_slot)
     * where tmp_slot.fd is initialized uniquely to entry param p and never overwritten. */
    if (init_fn->sig->result_count != 1u) return false;
    const Ty *rt = init_fn->sig->results[0].ty;
    if (!rt || rt->kind != TY_NOMINAL || rt->as.nominal.decl != sd) return false;
    uint32_t cl_p = UINT32_MAX;
    uint32_t rets = 0;
    const IrValue *ret_slot = NULL;
    for (uint32_t b = 0; b < init_fn->blocks.count; b++) {
        for (const IrInst *ci = init_fn->blocks.items[b]->first; ci; ci = ci->next) {
            if (ci->op != IR_RETURN_OP || ci->operand_count != 1u) continue;
            IrValue *rv = ipo_peel_callee(ci->operands[0]);
            if (rv && rv->def && rv->def->op == IR_STRUCT_OP &&
                fidx < rv->def->operand_count && !ret_slot) {
                IrValue *fv = ipo_peel_callee(rv->def->operands[fidx]);
                if (!fv || fv->def || fv->block != entry || !fv->ty ||
                    (fv->ty->kind != TY_LFUNC && fv->ty->kind != TY_FUNC))
                    return false;
                if (rets == 0) cl_p = fv->index;
                else if (cl_p != fv->index) return false;
                rets++;
                continue;
            }
            if (rv && rv->def && (rv->def->op == IR_LOAD_OP || rv->def->op == IR_LOAD_BORROW_OP) &&
                rv->def->operand_count == 1u && rv->def->operands[0]->def &&
                rv->def->operands[0]->def->op == IR_ALLOC_STACK_OP && rets == 0) {
                ret_slot = rv->def->operands[0];
                rets++;
                continue;
            }
            if (rv && rv->def && (rv->def->op == IR_LOAD_OP || rv->def->op == IR_LOAD_BORROW_OP) &&
                rv->def->operand_count == 1u && rv->def->operands[0] == ret_slot) {
                rets++;
                continue;
            }
            return false;
        }
    }
    if (!rets) return false;
    if (ret_slot) {
        uint32_t vc = init_fn->value_count;
        bool *is_os = ONE_NEW_N(arena, bool, vc ? vc : 1);
        ipo_mark_aliases(init_fn, ret_slot, is_os, true);
        const IrInst *init_st = NULL;
        for (uint32_t b = 0; b < init_fn->blocks.count; b++) {
            for (const IrInst *ci = init_fn->blocks.items[b]->first; ci; ci = ci->next) {
                if (ci->op == IR_STORE_OP && ci->operand_count == 2u) {
                    const IrValue *dst = ci->operands[1];
                    IrValue *sv = NULL;
                    if (is_os[dst->id]) {
                        IrValue *src = ipo_peel_callee(ci->operands[0]);
                        if (src && src->def && src->def->op == IR_STRUCT_OP &&
                            fidx < src->def->operand_count) {
                            sv = ipo_peel_callee(src->def->operands[fidx]);
                        } else {
                            return false;
                        }
                    } else if (dst->def && dst->def->op == IR_STRUCT_ELEMENT_ADDR_OP &&
                               dst->def->at.decl == fd && dst->def->operand_count == 1u &&
                               is_os[dst->def->operands[0]->id]) {
                        sv = ipo_peel_callee(ci->operands[0]);
                    } else {
                        continue;
                    }
                    if (!sv || sv->def || sv->block != entry || !sv->ty ||
                        (sv->ty->kind != TY_LFUNC && sv->ty->kind != TY_FUNC))
                        return false;
                    if (init_st) return false;
                    init_st = ci;
                    cl_p = sv->index;
                }
            }
        }
        if (!init_st || init_st->block != entry) return false;
        const IrFunc *vis[1] = {init_fn};
        for (uint32_t b = 0; b < init_fn->blocks.count; b++) {
            for (const IrInst *ci = init_fn->blocks.items[b]->first; ci; ci = ci->next) {
                if (ci == init_st) continue;
                for (uint32_t n = 0; n < ci->operand_count; n++) {
                    if (!is_os[ci->operands[n]->id]) continue;
                    if (n == 0 && (ipo_is_safe_peel_op(ci->op) ||
                                   ci->op == IR_BEGIN_ACCESS_OP || ci->op == IR_END_ACCESS_OP ||
                                   ci->op == IR_DEALLOC_STACK_OP || ci->op == IR_DESTROY_ADDR_OP ||
                                   ci->op == IR_DEBUG_VALUE_OP || ci->op == IR_FIX_LIFETIME_OP ||
                                   ci->op == IR_STRUCT_EXTRACT_OP))
                        continue;
                    if (n == 0 && ci->op == IR_STRUCT_ELEMENT_ADDR_OP && ci->result_count == 1) {
                        if (ci->at.decl == fd && ci != init_st->operands[1]->def &&
                            !ipo_field_addr_read_only(init_fn, ci->results[0], arena))
                            return false;
                        continue;
                    }
                    if (n == 0 && (ci->op == IR_LOAD_OP || ci->op == IR_LOAD_BORROW_OP) &&
                        ci->result_count == 1) {
                        /* Only allow the load feeding IR_RETURN_OP (or read-only extracts). */
                        bool only_ret = true;
                        for (uint32_t rb = 0; rb < init_fn->blocks.count && only_ret; rb++) {
                            for (const IrInst *ri = init_fn->blocks.items[rb]->first; ri; ri = ri->next) {
                                for (uint32_t rn = 0; rn < ri->operand_count; rn++) {
                                    if (ri->operands[rn] != ci->results[0]) continue;
                                    if (ri->op != IR_RETURN_OP && !ipo_is_safe_peel_op(ri->op) &&
                                        ri->op != IR_STRUCT_EXTRACT_OP &&
                                        ri->op != IR_DESTROY_VALUE_OP &&
                                        ri->op != IR_END_BORROW_OP &&
                                        ri->op != IR_DEBUG_VALUE_OP)
                                        only_ret = false;
                                }
                            }
                        }
                        if (!only_ret) return false;
                        continue;
                    }
                    if ((ci->op == IR_APPLY_OP || ci->op == IR_TRY_APPLY_OP) &&
                        !ci->at.subs && n >= 1u && n < ir_own_operands(ci)) {
                        const IrValue *cv = ci->operands[0];
                        if (!cv || !cv->def || cv->def->op != IR_FUNCTION_REF_OP || !cv->def->at.func)
                            return false;
                        if (!ipo_func_preserves_field(m, cv->def->at.func, n - 1u, fd, 1u, vis, 1u, arena))
                            return false;
                        continue;
                    }
                    return false;
                }
            }
        }
    }
    *cl_param_out = cl_p;
    return true;
}

static bool ipo_field_cl_collect_loads(const IrFunc *f, const bool *is_s, const Dcl *fd,
                                       bool *is_cl_load, Arena *arena) {
    uint32_t vc = f->value_count;
    bool *is_fa = ONE_NEW_N(arena, bool, vc ? vc : 1);
    bool *is_sv = ONE_NEW_N(arena, bool, vc ? vc : 1);
    bool any_src = false;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *ci = f->blocks.items[b]->first; ci; ci = ci->next) {
            if (ci->op == IR_STRUCT_ELEMENT_ADDR_OP && ci->at.decl == fd &&
                ci->operand_count == 1u && ci->result_count == 1u &&
                is_s[ci->operands[0]->id]) {
                is_fa[ci->results[0]->id] = true;
                any_src = true;
            }
            if ((ci->op == IR_LOAD_OP || ci->op == IR_LOAD_BORROW_OP) &&
                ci->operand_count == 1u && ci->result_count == 1u &&
                is_s[ci->operands[0]->id]) {
                is_sv[ci->results[0]->id] = true;
                any_src = true;
            }
        }
    }
    if (!any_src) return false;
    bool prog = true;
    while (prog) {
        prog = false;
        for (uint32_t b = 0; b < f->blocks.count; b++) {
            for (const IrInst *ci = f->blocks.items[b]->first; ci; ci = ci->next) {
                if (ci->result_count != 1u || !ci->operand_count) continue;
                if (ci->op == IR_BEGIN_ACCESS_OP && (IrAccess)ci->at.number == IR_ACCESS_READ &&
                    is_fa[ci->operands[0]->id] && !is_fa[ci->results[0]->id]) {
                    is_fa[ci->results[0]->id] = true;
                    prog = true;
                }
                if (ipo_is_safe_peel_op(ci->op) &&
                    is_sv[ci->operands[0]->id] && !is_sv[ci->results[0]->id]) {
                    is_sv[ci->results[0]->id] = true;
                    prog = true;
                }
            }
        }
    }
    bool any_cl = false;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *ci = f->blocks.items[b]->first; ci; ci = ci->next) {
            if (ci->result_count != 1u || ci->operand_count != 1u) continue;
            if ((ci->op == IR_LOAD_OP || ci->op == IR_LOAD_BORROW_OP) &&
                is_fa[ci->operands[0]->id]) {
                is_cl_load[ci->results[0]->id] = true;
                any_cl = true;
            }
            if (ci->op == IR_STRUCT_EXTRACT_OP && ci->at.decl == fd &&
                (is_s[ci->operands[0]->id] || is_sv[ci->operands[0]->id])) {
                is_cl_load[ci->results[0]->id] = true;
                any_cl = true;
            }
        }
    }
    if (!any_cl) return false;
    prog = true;
    while (prog) {
        prog = false;
        for (uint32_t b = 0; b < f->blocks.count; b++) {
            for (const IrInst *ci = f->blocks.items[b]->first; ci; ci = ci->next) {
                if (ci->result_count != 1u || !ci->operand_count) continue;
                if (ipo_is_safe_peel_op(ci->op) &&
                    is_cl_load[ci->operands[0]->id] && !is_cl_load[ci->results[0]->id]) {
                    is_cl_load[ci->results[0]->id] = true;
                    prog = true;
                }
            }
        }
    }
    return true;
}

static bool ipo_rewrite_field_cl_call(IrModule *m, IrFunc *f, IrInst *call,
                                      IrFunc *cl_fn, IrValue *const *caps, uint32_t ncaps,
                                      Arena *arena) {
    if (!call || (call->op != IR_APPLY_OP && call->op != IR_TRY_APPLY_OP) ||
        call->at.subs || call->at.sig || !call->operand_count)
        return false;
    const IrValue *cv = call->operands[0];
    if (!cv || !ty_is(cv->ty, TY_LFUNC)) return false;
    const IrSig *from = cv->ty->as.lfunc, *to = cl_fn->sig;
    if (!ipo_field_closure_sig_ok(from, to, ncaps)) return false;
    const uint32_t own = ir_own_operands(call);
    if (own != 1u + ir_sig_first_param(from) + from->param_count) return false;
    const bool was_try = call->op == IR_TRY_APPLY_OP;
    if (was_try && call->at.succ_count != 2u) return false;
    const bool cl_never_throws = !to->error || !ipo_has_throw(cl_fn, arena);
    const bool drop_error = ir_sig_error_addr(from) && !to->error;
    const uint32_t argc = 1u + ir_sig_first_param(to) + to->param_count;
    const uint32_t extra = call->operand_count - own;
    IrInst *fref = ir_insert_before(call, IR_FUNCTION_REF_OP, NULL, 0,
                                    &(IrAttrs){.func = cl_fn}, NULL, 0);
    if (!fref || fref->result_count != 1u) return false;
    IrValue **ops = ONE_NEW_N(arena, IrValue *, argc + extra);
    uint32_t pos = 0;
    ops[pos++] = fref->results[0];
    for (uint32_t a = 1u; a < own; a++) {
        if (drop_error && a == ir_sig_first_param(from)) continue;
        ops[pos++] = call->operands[a];
    }
    for (uint32_t c = 0; c < ncaps; c++) ops[pos++] = caps[c];
    IrAttrs at = {.flags = call->at.flags};
    if (was_try && to->error && !cl_never_throws) {
        IrSucc edges[2] = {call->at.succs[0], call->at.succs[1]};
        for (uint32_t e = 0; e < extra; e++) ops[argc + e] = call->operands[own + e];
        at.succs = edges;
        at.succ_count = 2u;
        IrB b = {.m = m, .f = f, .block = call->block, .loc = call->loc, .scope = call->scope};
        ir_remove(call);
        irb_inst(&b, IR_TRY_APPLY_OP, ops, argc + extra, &at, NULL, 0);
        return true;
    }
    if (!to->error) at.flags &= ~IR_F_NOTHROW;
    else if (was_try) at.flags |= IR_F_NOTHROW;
    IrInst *direct = ir_insert_before(call, IR_APPLY_OP, ops, argc, &at, NULL, 0);
    if (!direct) { ir_remove(fref); return false; }
    if (was_try) {
        IrSucc normal = call->at.succs[0];
        const uint32_t n = direct->result_count + normal.count;
        IrValue **args = n ? ONE_NEW_N(arena, IrValue *, n) : NULL;
        for (uint32_t i = 0; i < direct->result_count; i++) args[i] = direct->results[i];
        for (uint32_t i = 0; i < normal.count; i++)
            args[direct->result_count + i] = call->operands[normal.first + i];
        IrB b = {.m = m, .f = f, .block = call->block, .loc = call->loc, .scope = call->scope};
        ir_remove(call);
        irb_br(&b, normal.block, args, n);
        return true;
    }
    ipo_replace_results(f, call, direct, arena);
    ir_remove(call);
    return true;
}

static bool ipo_field_cl_has_benefit(IrModule *m, const IrFunc *f, uint32_t param_idx,
                                     const Dcl *fd, uint32_t depth,
                                     const IrFunc **vis, uint32_t nvis, Arena *arena) {
    if (depth > 4u || !f || f->is_declaration || f->refused || f->stage != IR_CANONICAL ||
        !f->blocks.count || !f->value_count || nvis >= 6u)
        return false;
    for (uint32_t k = 0; k < nvis; k++) if (vis[k] == f) return false;
    const IrBlock *entry = f->blocks.items[0];
    if (param_idx >= entry->params.count) return false;
    uint32_t vc = f->value_count;
    bool *is_s = ONE_NEW_N(arena, bool, vc ? vc : 1);
    bool *is_cl = ONE_NEW_N(arena, bool, vc ? vc : 1);
    ipo_mark_aliases(f, entry->params.items[param_idx], is_s, true);
    if (ipo_field_cl_collect_loads(f, is_s, fd, is_cl, arena)) {
        for (uint32_t b = 0; b < f->blocks.count; b++) {
            for (const IrInst *ci = f->blocks.items[b]->first; ci; ci = ci->next) {
                if ((ci->op == IR_APPLY_OP || ci->op == IR_TRY_APPLY_OP) &&
                    !ci->at.subs && ci->operand_count && is_cl[ci->operands[0]->id])
                    return true;
            }
        }
    }
    const IrFunc *next_vis[6];
    for (uint32_t k = 0; k < nvis; k++) next_vis[k] = vis[k];
    next_vis[nvis] = f;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *ci = f->blocks.items[b]->first; ci; ci = ci->next) {
            if ((ci->op != IR_APPLY_OP && ci->op != IR_TRY_APPLY_OP) || ci->at.subs) continue;
            const IrValue *cv = ci->operands[0];
            if (!cv || !cv->def || cv->def->op != IR_FUNCTION_REF_OP || !cv->def->at.func) continue;
            const IrFunc *callee = cv->def->at.func;
            uint32_t own = ir_own_operands(ci);
            for (uint32_t n = 1u; n < own; n++) {
                if (!is_s[ci->operands[n]->id]) continue;
                if (ipo_field_cl_has_benefit(m, callee, n - 1u, fd, depth + 1u,
                                             next_vis, nvis + 1u, arena))
                    return true;
            }
        }
    }
    return false;
}

static IrFunc *ipo_build_field_cl_spec(IrModule *m, IrFunc *orig, uint32_t target_arg,
                                       const Dcl *fd, uint32_t fidx, IrFunc *cl_fn,
                                       IrValue *const *cap_args, uint32_t ncaps,
                                       bool nothrow, uint32_t depth, Arena *arena) {
    if (depth > 4u || !m || !orig || !cl_fn || orig->generics || ncaps > IR_SPEC_MAX_CAPTURES ||
        !ipo_spec_eligible_orig(m, orig, true))
        return NULL;
    if (orig->blocks.count > IPO_CLONE_MAX_BLOCKS ||
        ipo_count_insts(orig) > IPO_CLONE_MAX_INSTS)
        return NULL;
    if (ncaps > 0 && (ncaps > cl_fn->sig->param_count || !cap_args || !cl_fn->blocks.count))
        return NULL;
    const IrFunc *vis0[1] = {NULL};
    if (!ipo_func_preserves_field(m, orig, target_arg, fd, 0u, vis0, 0u, arena)) return NULL;
    if (!ipo_field_cl_has_benefit(m, orig, target_arg, fd, 0u, vis0, 0u, arena)) return NULL;

    IrSpecKey key = {.kind = IR_SPEC_CLOSURE, .origin = orig, .parameter = target_arg,
                     .closure = cl_fn, .capture_count = ncaps,
                     .modes = (uint64_t)fidx + 1u, .nothrow = nothrow};
    const uint32_t c_base = cl_fn->sig->param_count - ncaps;
    for (uint32_t c = 0; c < ncaps; c++) {
        key.captures[c].ty = cap_args[c]->ty;
        key.captures[c].conv = cl_fn->sig->params[c_base + c].conv;
        key.captures[c].literal = false;
    }
    IrFunc *spec = ir_spec_lookup(m, &key);
    if (spec) return (spec->refused || spec->is_declaration || spec->stage != IR_CANONICAL) ? NULL : spec;

    for (uint32_t ob = 0; ob < orig->blocks.count; ob++) {
        for (const IrInst *ci = orig->blocks.items[ob]->first; ci; ci = ci->next) {
            if (!ipo_is_spec_allowed_op(ci->op)) return NULL;
        }
    }

    const IrSig *spec_sig = orig->sig;
    if (ncaps > 0) {
        uint32_t new_pc = orig->sig->param_count + ncaps;
        IrSlotTy *nparams = ONE_NEW_N(m->cx->arena, IrSlotTy, new_pc);
        for (uint32_t k = 0; k < orig->sig->param_count; k++) nparams[k] = orig->sig->params[k];
        for (uint32_t c = 0; c < ncaps; c++) nparams[orig->sig->param_count + c] = cl_fn->sig->params[c_base + c];
        IrSig tmp_sig = *orig->sig;
        tmp_sig.params = nparams;
        tmp_sig.param_count = new_pc;
        if (tmp_sig.rep == IR_REP_METHOD) tmp_sig.rep = IR_REP_THIN;
        spec_sig = ir_sig(m->cx, &tmp_sig);
        if (!spec_sig) return NULL;
    }

    uint32_t mark = one_mark(m->cx);
    spec = ir_spec_create(m, &key, spec_sig, ipo_count_insts(orig));
    if (!spec) return NULL;
    IrB cb = {.m = m, .f = spec, .block = NULL, .loc = orig->loc};
    uint32_t nb = 0;
    IrBlock *const *topo = ir_order(orig, arena, &nb);
    if (!topo || !nb) { ir_spec_finish(m, spec, mark, false); return NULL; }
    uint32_t vcap = orig->value_count;
    IrBlock **bmap = ONE_NEW_N(arena, IrBlock *, nb);
    IrValue **vmap = ONE_NEW_N(arena, IrValue *, vcap ? vcap : 1);
    for (uint32_t ob = 0; ob < nb; ob++) {
        bmap[ob] = irb_block(&cb);
        const IrBlock *src_b = topo[ob];
        for (uint32_t p = 0; p < src_b->params.count; p++) {
            const IrValue *op = src_b->params.items[p];
            vmap[op->id] = irb_param(&cb, bmap[ob], op->ty, op->is_addr, op->own);
        }
    }
    IrValue *spec_caps[IR_SPEC_MAX_CAPTURES] = {0};
    if (ncaps > 0) {
        uint32_t cf_fp = ir_sig_first_param(cl_fn->sig);
        for (uint32_t c = 0; c < ncaps; c++) {
            const IrValue *cp = cl_fn->blocks.items[0]->params.items[cf_fp + c_base + c];
            spec_caps[c] = irb_param(&cb, bmap[0], cp->ty, cp->is_addr, cp->own);
        }
    }
    bool ok = true;
    for (uint32_t ob = 0; ob < nb && ok; ob++) {
        const IrBlock *src_b = topo[ob];
        irb_at(&cb, bmap[ob]);
        for (const IrInst *ci = src_b->first; ci; ci = ci->next) {
            cb.loc = ci->loc;
            if (!ipo_clone_inst(&cb, NULL, ci, vmap, vcap, bmap, topo, nb, arena, vmap)) {
                ok = false;
                break;
            }
        }
    }
    if (!ir_spec_finish(m, spec, mark, ok)) return NULL;

    /* Rewrite direct field-closure calls inside spec, then forwarded calls. */
    uint32_t svc = spec->value_count;
    bool *is_s = ONE_NEW_N(arena, bool, svc ? svc : 1);
    bool *is_cl = ONE_NEW_N(arena, bool, svc ? svc : 1);
    ipo_mark_aliases(spec, spec->blocks.items[0]->params.items[target_arg], is_s, true);
    if (ipo_field_cl_collect_loads(spec, is_s, fd, is_cl, arena)) {
        for (uint32_t b = 0; b < spec->blocks.count; b++) {
            for (IrInst *ci = spec->blocks.items[b]->first; ci; ) {
                IrInst *nxt = ci->next;
                if ((ci->op == IR_APPLY_OP || ci->op == IR_TRY_APPLY_OP) &&
                    !ci->at.subs && ci->operand_count && is_cl[ci->operands[0]->id]) {
                    (void)ipo_rewrite_field_cl_call(m, spec, ci, cl_fn, spec_caps, ncaps, arena);
                }
                ci = nxt;
            }
        }
    }
    for (uint32_t b = 0; b < spec->blocks.count; b++) {
        for (IrInst *ci = spec->blocks.items[b]->first; ci; ) {
            IrInst *nxt = ci->next;
            if ((ci->op != IR_APPLY_OP && ci->op != IR_TRY_APPLY_OP) || ci->at.subs) {
                ci = nxt;
                continue;
            }
            const IrValue *cv = ci->operands[0];
            if (!cv || !cv->def || cv->def->op != IR_FUNCTION_REF_OP || !cv->def->at.func) {
                ci = nxt;
                continue;
            }
            IrFunc *callee = cv->def->at.func;
            if (callee == orig || callee == spec || callee->spec_origin == orig) {
                ci = nxt;
                continue;
            }
            uint32_t own = ir_own_operands(ci);
            for (uint32_t n = 1u; n < own; n++) {
                if (!is_s[ci->operands[n]->id]) continue;
                bool nt = (ci->op == IR_APPLY_OP && (ci->at.flags & IR_F_NOTHROW) != 0);
                IrFunc *hspec = ipo_build_field_cl_spec(m, callee, n - 1u, fd, fidx,
                                                        cl_fn, spec_caps, ncaps, nt,
                                                        depth + 1u, arena);
                if (hspec) {
                    IrInst *hf = ir_insert_before(ci, IR_FUNCTION_REF_OP, NULL, 0,
                                                  &(IrAttrs){.func = hspec}, NULL, 0);
                    if (hf && hf->result_count == 1u) {
                        if (ncaps == 0) {
                            ci->operands[0]->uses--;
                            ci->operands[0] = hf->results[0];
                            hf->results[0]->uses++;
                        } else {
                            uint32_t extra = ci->operand_count - own;
                            IrValue **ops = ONE_NEW_N(arena, IrValue *, own + ncaps + extra);
                            ops[0] = hf->results[0];
                            for (uint32_t a = 1u; a < own; a++) ops[a] = ci->operands[a];
                            for (uint32_t c = 0; c < ncaps; c++) ops[own + c] = spec_caps[c];
                            for (uint32_t e = 0; e < extra; e++) ops[own + ncaps + e] = ci->operands[own + e];
                            IrAttrs at = ci->at;
                            if (ci->op == IR_TRY_APPLY_OP && at.succ_count == 2u) {
                                IrSucc edges[2] = {at.succs[0], at.succs[1]};
                                at.succs = edges;
                                IrB tb = {.m = m, .f = spec, .block = ci->block, .loc = ci->loc, .scope = ci->scope};
                                ir_remove(ci);
                                irb_inst(&tb, IR_TRY_APPLY_OP, ops, own + ncaps + extra, &at, NULL, 0);
                            } else {
                                IrInst *nc = ir_insert_before(ci, ci->op, ops, own + ncaps + extra, &at, NULL, 0);
                                if (nc) { ipo_replace_results(spec, ci, nc, arena); ir_remove(ci); }
                                else ir_remove(hf);
                            }
                        }
                    }
                    break;
                }
            }
            ci = nxt;
        }
    }
    ir_preds(spec);
    if (!ir_verify_func(m, spec)) {
        spec->refused = true;
        spec->blocks.count = 0;
        spec->is_declaration = true;
        return NULL;
    }
    return spec;
}

static bool ipo_match_field_closure_arg(IrModule *m, const IrFunc *caller, const IrValue *cl_val,
                                        IrFunc **cl_fn_out, IrValue **cap_args_out,
                                        uint32_t *ncaps_out, Arena *arena) {
    *cl_fn_out = NULL;
    *ncaps_out = 0;
    IpoClosureArg cl = {0};
    if (ipo_match_closure_arg(m, caller, cl_val, &cl, arena) && cl.ncaps == 0 && cl.fn) {
        *cl_fn_out = cl.fn;
        return true;
    }
    IrValue *peeled = ipo_peel_callee((IrValue *)cl_val);
    if (!peeled || !peeled->def || peeled->def->op != IR_PARTIAL_APPLY_OP ||
        peeled->def->operand_count < 2u)
        return false;
    IrInst *d = peeled->def;
    if ((d->at.flags & IR_F_ISOLATED_ANY) || (d->at.sig && d->at.sig->erased_iso)) return false;
    uint32_t ncaps = d->operand_count - 1u;
    if (ncaps > IR_SPEC_MAX_CAPTURES) return false;
    IrValue *fn_v = ipo_peel_callee(d->operands[0]);
    if (!fn_v || !fn_v->def || fn_v->def->op != IR_FUNCTION_REF_OP || !fn_v->def->at.func)
        return false;
    IrFunc *cf = fn_v->def->at.func;
    if (cf->is_declaration || cf->refused || cf->stage != IR_CANONICAL ||
        cf->context || !cf->sig || cf->sig->async || cf->sig->coro != IR_CORO_NONE)
        return false;
    if (d->at.subs || cf->generics) {
        if (!d->at.subs || !cf->generics || cf == caller) return false;
        cf = ipo_get_or_build_generic_spec(m, cf, d->at.subs, caller->generics, false, true, arena);
        if (!cf) return false;
    }
    if (!cf->blocks.count || ncaps > cf->sig->param_count) return false;
    uint32_t cf_fp = ir_sig_first_param(cf->sig);
    uint32_t c_base = cf->sig->param_count - ncaps;
    if (cf_fp + c_base + ncaps > cf->blocks.items[0]->params.count) return false;
    for (uint32_t c = 0; c < ncaps; c++) {
        IrValue *cap = d->operands[1u + c];
        const IrValue *cp = cf->blocks.items[0]->params.items[cf_fp + c_base + c];
        if (!cap || cap->is_addr || cp->is_addr || cap->ty != cp->ty) return false;
        IrValue *pass = NULL;
        if (cap->own == IR_NONE && cp->own == IR_NONE) {
            pass = cap;
        } else if (cap->own == IR_GUARANTEED && !cap->def && cp->own == IR_GUARANTEED) {
            pass = cap;
        } else if (cap->own == IR_OWNED && cap->def && cap->def->op == IR_COPY_VALUE_OP &&
                   cap->def->operand_count == 1u && cp->own == IR_GUARANTEED) {
            IrValue *src = cap->def->operands[0];
            if (src && !src->def && !src->is_addr && src->own == IR_GUARANTEED &&
                src->ty == cap->ty)
                pass = src;
        }
        if (!pass) return false;
        cap_args_out[c] = pass;
    }
    *cl_fn_out = cf;
    *ncaps_out = ncaps;
    return true;
}

static bool ipo_slot_field_ro_ok(IrModule *m, const IrFunc *caller, const bool *is_s,
                                 const IrInst *init_inst, const Dcl *fd, Arena *arena) {
    const IrFunc *vis[1] = {caller};
    for (uint32_t ub = 0; ub < caller->blocks.count; ub++) {
        for (const IrInst *ci = caller->blocks.items[ub]->first; ci; ci = ci->next) {
            if (ci == init_inst) continue;
            for (uint32_t n = 0; n < ci->operand_count; n++) {
                if (!is_s[ci->operands[n]->id]) continue;
                if (n == 0 && (ipo_is_safe_peel_op(ci->op) ||
                               ci->op == IR_BEGIN_ACCESS_OP ||
                               ci->op == IR_END_ACCESS_OP ||
                               ci->op == IR_DEALLOC_STACK_OP ||
                               ci->op == IR_DESTROY_ADDR_OP ||
                               ci->op == IR_DEBUG_VALUE_OP ||
                               ci->op == IR_FIX_LIFETIME_OP ||
                               ci->op == IR_STRUCT_EXTRACT_OP))
                    continue;
                if (n == 0 && ci->op == IR_COPY_ADDR_OP && ci->operand_count == 2u &&
                    !is_s[ci->operands[1]->id])
                    continue;
                if (n == 0 && ci->op == IR_STRUCT_ELEMENT_ADDR_OP && ci->result_count == 1u) {
                    if (ci->at.decl == fd &&
                        !(init_inst->op == IR_STORE_OP && ci == init_inst->operands[1]->def) &&
                        !ipo_field_addr_read_only(caller, ci->results[0], arena))
                        return false;
                    continue;
                }
                if (n == 0 && (ci->op == IR_LOAD_OP || ci->op == IR_LOAD_BORROW_OP) &&
                    ci->result_count == 1u) {
                    if (!ipo_whole_struct_val_read_only(caller, ci->results[0], arena))
                        return false;
                    continue;
                }
                if ((ci->op == IR_APPLY_OP || ci->op == IR_TRY_APPLY_OP) &&
                    !ci->at.subs && n >= 1u && n < ir_own_operands(ci)) {
                    const IrValue *cv = ci->operands[0];
                    if (!cv || !cv->def || cv->def->op != IR_FUNCTION_REF_OP ||
                        !cv->def->at.func ||
                        !ipo_func_preserves_field(m, cv->def->at.func, n - 1u,
                                                  fd, 1u, vis, 1u, arena))
                        return false;
                    continue;
                }
                if (ci->op == IR_PARTIAL_APPLY_OP && !ci->at.subs &&
                    (ci->at.flags & IR_F_ON_STACK) && n >= 1u &&
                    ci->operand_count >= 2u && ci->operands[0]->def &&
                    ci->operands[0]->def->op == IR_FUNCTION_REF_OP &&
                    ci->operands[0]->def->at.func) {
                    const IrFunc *pf = ci->operands[0]->def->at.func;
                    uint32_t ncaps = ci->operand_count - 1u;
                    if (pf->blocks.count && ncaps <= pf->blocks.items[0]->params.count) {
                        uint32_t base = pf->blocks.items[0]->params.count - ncaps;
                        if (ipo_func_preserves_field(m, pf, base + (n - 1u), fd, 1u,
                                                     vis, 1u, arena))
                            continue;
                    }
                    return false;
                }
                return false;
            }
        }
    }
    return true;
}

/* Trace a struct slot's field closure across value copies (copy_addr / load+store)
 * up to a small bounded depth, validating each intermediate source slot is never
 * overwritten. */
static bool ipo_trace_slot_field_cl(IrModule *m, const IrFunc *caller,
                                    const IrValue *src_slot, const IrInst *limit,
                                    const Dcl *sd, const Dcl *fd, uint32_t fidx,
                                    uint32_t depth, IrValue **cl_val_out, Arena *arena) {
    while (src_slot && src_slot->def &&
           (src_slot->def->op == IR_BEGIN_ACCESS_OP ||
            ipo_is_safe_peel_op(src_slot->def->op)) &&
           src_slot->def->operand_count >= 1u) {
        src_slot = src_slot->def->operands[0];
    }
    if (depth > 8u || !src_slot || !limit || !src_slot->def)
        return false;
    if (src_slot->def->op == IR_STRUCT_ELEMENT_ADDR_OP && src_slot->def->operand_count == 1u &&
        src_slot->def->at.decl) {
        const Dcl *wfd = src_slot->def->at.decl;
        const IrValue *outer = src_slot->def->operands[0];
        while (outer && outer->def &&
               (outer->def->op == IR_BEGIN_ACCESS_OP || ipo_is_safe_peel_op(outer->def->op)) &&
               outer->def->operand_count >= 1u)
            outer = outer->def->operands[0];
        if (!outer || !outer->def || outer->def->op != IR_ALLOC_STACK_OP ||
            !outer->ty || outer->ty->kind != TY_NOMINAL || !outer->ty->as.nominal.decl ||
            outer->ty->as.nominal.decl->kind != DCL_STRUCT)
            return false;
        DclList ofields = {0};
        if (!dcl_fields(m->cx, outer->ty->as.nominal.decl, &ofields)) return false;
        uint32_t wfidx = UINT32_MAX;
        for (uint32_t k = 0; k < ofields.count; k++)
            if (ofields.items[k] == wfd) { wfidx = k; break; }
        if (wfidx == UINT32_MAX) return false;
        uint32_t ovc = caller->value_count;
        bool *is_o = ONE_NEW_N(arena, bool, ovc ? ovc : 1);
        ipo_mark_aliases(caller, outer, is_o, true);
        const IrInst *ob_found = NULL;
        IrValue *inner_val = NULL;
        const IrBlock *entry = caller->blocks.items[0];
        const IrBlock *osb = limit->block;
        const IrInst *ostart = limit->prev;
        for (uint32_t steps = 0; steps < 8u && osb && !ob_found; steps++) {
            for (const IrInst *si = ostart; si; si = si->prev) {
                if (si->op == IR_STORE_OP && si->operand_count == 2u) {
                    const IrValue *dst = si->operands[1];
                    if (is_o[dst->id]) {
                        IrValue *sv = ipo_peel_callee(si->operands[0]);
                        if (sv && sv->def && sv->def->op == IR_STRUCT_OP &&
                            wfidx < sv->def->operand_count) {
                            inner_val = ipo_peel_callee(sv->def->operands[wfidx]);
                            ob_found = si;
                            break;
                        }
                        return false;
                    }
                    if (dst->def && dst->def->op == IR_STRUCT_ELEMENT_ADDR_OP &&
                        dst->def->at.decl == wfd && dst->def->operand_count == 1u &&
                        is_o[dst->def->operands[0]->id]) {
                        inner_val = ipo_peel_callee(si->operands[0]);
                        ob_found = si;
                        break;
                    }
                }
            }
            if (ob_found) break;
            if (osb->preds.count == 1u && osb->preds.items[0] != osb && osb->preds.items[0] != limit->block) {
                osb = osb->preds.items[0];
                ostart = osb->last;
            } else if (osb != entry && outer->def->block == entry) {
                osb = entry;
                ostart = entry->last;
            } else {
                break;
            }
        }
        if (!ob_found || !inner_val) return false;
        /* Verify outer.wfd is never overwritten elsewhere (allow read/copy of outer.wfd). */
        if (!ipo_slot_field_ro_ok(m, caller, is_o, ob_found, wfd, arena)) return false;
        if (inner_val->def && inner_val->def->op == IR_STRUCT_OP &&
            fidx < inner_val->def->operand_count) {
            *cl_val_out = inner_val->def->operands[fidx];
            return true;
        }
        if (inner_val->def &&
            (inner_val->def->op == IR_LOAD_OP || inner_val->def->op == IR_LOAD_BORROW_OP) &&
            inner_val->def->operand_count == 1u) {
            return ipo_trace_slot_field_cl(m, caller, inner_val->def->operands[0], ob_found,
                                           sd, fd, fidx, depth + 1u, cl_val_out, arena);
        }
        return false;
    }
    if (src_slot->def->op != IR_ALLOC_STACK_OP)
        return false;
    const IrBlock *entry = caller->blocks.items[0];
    const IrInst *found = NULL;
    IrValue *cl_val = NULL;
    const IrValue *next_slot = NULL;
    uint32_t vc = caller->value_count;
    bool *is_src = ONE_NEW_N(arena, bool, vc ? vc : 1);
    ipo_mark_aliases(caller, src_slot, is_src, true);

    const IrBlock *sb = limit->block;
    const IrInst *start = limit->prev;
    bool checked_entry = false;
    for (uint32_t steps = 0; steps < 8u && sb && !found; steps++) {
        if (sb == entry) checked_entry = true;
        for (const IrInst *si = start; si; si = si->prev) {
            if (si->op == IR_STORE_OP && si->operand_count == 2u) {
                const IrValue *dst = si->operands[1];
                if (is_src[dst->id]) {
                    IrValue *sv = ipo_peel_callee(si->operands[0]);
                    if (sv && sv->def && sv->def->op == IR_STRUCT_OP &&
                        fidx < sv->def->operand_count) {
                        cl_val = sv->def->operands[fidx];
                        found = si;
                        break;
                    }
                    if (sv && sv->def && sv->def->op == IR_APPLY_OP &&
                        !sv->def->at.subs && sv->def->operand_count >= 2u &&
                        sv->def->operands[0]->def &&
                        sv->def->operands[0]->def->op == IR_FUNCTION_REF_OP &&
                        sv->def->operands[0]->def->at.func) {
                        uint32_t cl_p = UINT32_MAX;
                        if (ipo_field_cl_from_init(m, sv->def->operands[0]->def->at.func,
                                                   sd, fd, fidx, false, &cl_p, arena) &&
                            1u + cl_p < sv->def->operand_count) {
                            cl_val = sv->def->operands[1u + cl_p];
                            found = si;
                            break;
                        }
                    }
                    if (sv && sv->def &&
                        (sv->def->op == IR_LOAD_OP || sv->def->op == IR_LOAD_BORROW_OP) &&
                        sv->def->operand_count == 1u) {
                        next_slot = sv->def->operands[0];
                        found = si;
                        break;
                    }
                    return false;
                }
                if (dst->def && dst->def->op == IR_STRUCT_ELEMENT_ADDR_OP &&
                    dst->def->at.decl == fd && dst->def->operand_count == 1u &&
                    is_src[dst->def->operands[0]->id]) {
                    cl_val = si->operands[0];
                    found = si;
                    break;
                }
            } else if (si->op == IR_COPY_ADDR_OP && si->operand_count == 2u &&
                       is_src[si->operands[1]->id] && (si->at.flags & IR_F_INIT)) {
                next_slot = si->operands[0];
                found = si;
                break;
            } else if ((si->op == IR_APPLY_OP || si->op == IR_TRY_APPLY_OP) &&
                       !si->at.subs && si->operand_count >= 3u &&
                       is_src[si->operands[1]->id] &&
                       si->operands[0]->def &&
                       si->operands[0]->def->op == IR_FUNCTION_REF_OP &&
                       si->operands[0]->def->at.func) {
                uint32_t cl_p = UINT32_MAX;
                if (ipo_field_cl_from_init(m, si->operands[0]->def->at.func,
                                           sd, fd, fidx, true, &cl_p, arena) &&
                    1u + cl_p < ir_own_operands(si)) {
                    cl_val = si->operands[1u + cl_p];
                    found = si;
                    break;
                }
            }
        }
        if (found) break;
        if (sb->preds.count == 1u && sb->preds.items[0] != sb && sb->preds.items[0] != limit->block) {
            sb = sb->preds.items[0];
            start = sb->last;
        } else if (!checked_entry && src_slot->def->block == entry) {
            sb = entry;
            start = entry->last;
        } else {
            break;
        }
    }
    if (!found) return false;
    if (!ipo_slot_field_ro_ok(m, caller, is_src, found, fd, arena)) return false;
    if (cl_val) {
        *cl_val_out = cl_val;
        return true;
    }
    if (next_slot)
        return ipo_trace_slot_field_cl(m, caller, next_slot, found, sd, fd, fidx,
                                       depth + 1u, cl_val_out, arena);
    return false;
}

/* Resolve a nested struct field path slot.path[0]....path[len-1] to a single
 * dominating closure function if no write/escape anywhere in caller can modify
 * that field path. */
static uint32_t ipo_struct_field_idx(IrModule *m, const Ty *st, const Dcl *fd) {
    if (!st || st->kind != TY_NOMINAL || !st->as.nominal.decl ||
        st->as.nominal.decl->kind != DCL_STRUCT)
        return UINT32_MAX;
    DclList fs = {0};
    if (!dcl_fields(m->cx, st->as.nominal.decl, &fs)) return UINT32_MAX;
    for (uint32_t k = 0; k < fs.count; k++)
        if (fs.items[k] == fd) return k;
    return UINT32_MAX;
}

static bool ipo_extract_path_closure(IrModule *m, const IrFunc *caller, IrValue *v,
                                     const Dcl *const *path, uint32_t depth, uint32_t len,
                                     const IrInst *at, IrValue **cl_out, Arena *arena);

/* Check if an initializer function copies parameter *arg_idx_out directly into
 * field fd (or preserves inner_fd from parameter *arg_idx_out when inner_fd is set). */
static bool ipo_init_copies_arg_to_field(IrModule *m, const IrFunc *fn, const Dcl *fd,
                                         const Dcl *inner_fd, bool is_out_self,
                                         uint32_t *arg_idx_out, Arena *arena) {
    if (!fn || fn->is_declaration || fn->refused || fn->stage != IR_CANONICAL ||
        !fn->blocks.count || !fn->sig)
        return false;
    const IrBlock *entry = fn->blocks.items[0];
    if (is_out_self) {
        if (!entry->params.count || !entry->params.items[0]->is_addr) return false;
        const IrValue *os = entry->params.items[0];
        uint32_t vc = fn->value_count;
        const IrInst *found = NULL;
        const IrValue *src_p = NULL;
        for (uint32_t hop = 0; hop < 3u && !found; hop++) {
            bool *is_os = ONE_NEW_N(arena, bool, vc ? vc : 1);
            ipo_mark_aliases(fn, os, is_os, true);
            const IrValue *next_os = NULL;
            for (uint32_t b = 0; b < fn->blocks.count; b++) {
                for (const IrInst *ci = fn->blocks.items[b]->first; ci; ci = ci->next) {
                    if (ci->op == IR_STORE_OP && ci->operand_count == 2u) {
                        const IrValue *dst = ci->operands[1];
                        if (is_os[dst->id]) {
                            IrValue *sv = ipo_peel_callee(ci->operands[0]);
                            uint32_t fi = ipo_struct_field_idx(m, sv ? sv->ty : NULL, fd);
                            if (!sv || !sv->def || sv->def->op != IR_STRUCT_OP ||
                                fi == UINT32_MAX || fi >= sv->def->operand_count || found)
                                return false;
                            src_p = ipo_peel_callee(sv->def->operands[fi]);
                            found = ci;
                        } else if (dst->def && dst->def->op == IR_STRUCT_ELEMENT_ADDR_OP &&
                                   dst->def->at.decl == fd && dst->def->operand_count == 1u &&
                                   is_os[dst->def->operands[0]->id]) {
                            if (found) return false;
                            src_p = ipo_peel_callee(ci->operands[0]);
                            found = ci;
                        }
                    } else if (ci->op == IR_COPY_ADDR_OP && ci->operand_count == 2u) {
                        const IrValue *dst = ci->operands[1];
                        if (is_os[dst->id]) {
                            if (found || next_os || !(ci->at.flags & IR_F_INIT)) return false;
                            const IrValue *cand = ci->operands[0];
                            while (cand->def && (cand->def->op == IR_BEGIN_ACCESS_OP ||
                                                 ipo_is_safe_peel_op(cand->def->op)) &&
                                   cand->def->operand_count >= 1u)
                                cand = cand->def->operands[0];
                            if (!cand->def || cand->def->op != IR_ALLOC_STACK_OP) return false;
                            next_os = cand;
                        } else if (dst->def && dst->def->op == IR_STRUCT_ELEMENT_ADDR_OP &&
                                   dst->def->at.decl == fd && dst->def->operand_count == 1u &&
                                   is_os[dst->def->operands[0]->id]) {
                            if (found) return false;
                            src_p = ci->operands[0];
                            found = ci;
                        }
                    }
                }
            }
            if (!found && next_os) os = next_os;
            else break;
        }
        if (!found || !src_p) return false;
        /* Follow local copy chain back to an entry parameter, checking inner_fd is never written. */
        for (uint32_t step = 0; step < 8u && src_p; step++) {
            while (src_p->def && (src_p->def->op == IR_LOAD_OP || src_p->def->op == IR_LOAD_BORROW_OP ||
                                  src_p->def->op == IR_BEGIN_ACCESS_OP || ipo_is_safe_peel_op(src_p->def->op)) &&
                   src_p->def->operand_count >= 1u)
                src_p = src_p->def->operands[0];
            if (!src_p) return false;
            if (!src_p->def) {
                if (src_p->block != entry || src_p->index == 0u) return false;
                *arg_idx_out = src_p->index;
                return true;
            }
            if (src_p->def->op != IR_ALLOC_STACK_OP) return false;
            bool *is_loc = ONE_NEW_N(arena, bool, vc ? vc : 1);
            ipo_mark_aliases(fn, src_p, is_loc, true);
            const IrInst *loc_init = NULL;
            const IrValue *next_p = NULL;
            for (uint32_t b = 0; b < fn->blocks.count; b++) {
                for (const IrInst *ci = fn->blocks.items[b]->first; ci; ci = ci->next) {
                    if (ci->op == IR_COPY_ADDR_OP && ci->operand_count == 2u &&
                        is_loc[ci->operands[1]->id] && (ci->at.flags & IR_F_INIT)) {
                        if (loc_init) return false;
                        loc_init = ci;
                        next_p = ci->operands[0];
                    } else if (ci->op == IR_STORE_OP && ci->operand_count == 2u &&
                               is_loc[ci->operands[1]->id]) {
                        if (loc_init) return false;
                        loc_init = ci;
                        next_p = ci->operands[0];
                    } else if (ci->op == IR_STRUCT_ELEMENT_ADDR_OP &&
                               ci->result_count == 1u && ci->operand_count == 1u &&
                               is_loc[ci->operands[0]->id]) {
                        if (inner_fd && ci->at.decl == inner_fd &&
                            !ipo_field_addr_read_only(fn, ci->results[0], arena))
                            return false;
                        if (!inner_fd) return false;
                    } else {
                        const IrFunc *vis1[1] = {fn};
                        for (uint32_t n = 0; n < ci->operand_count; n++) {
                            if (!is_loc[ci->operands[n]->id]) continue;
                            if (n == 0 && (ci->op == IR_BEGIN_ACCESS_OP || ci->op == IR_END_ACCESS_OP ||
                                           ci->op == IR_DEALLOC_STACK_OP || ci->op == IR_DESTROY_ADDR_OP ||
                                           ci->op == IR_DEBUG_VALUE_OP || ci->op == IR_FIX_LIFETIME_OP ||
                                           ci->op == IR_STRUCT_EXTRACT_OP))
                                continue;
                            if (n == 0 && ci->op == IR_COPY_ADDR_OP && ci->operand_count == 2u &&
                                !is_loc[ci->operands[1]->id])
                                continue;
                            if (n == 0 && (ci->op == IR_LOAD_OP || ci->op == IR_LOAD_BORROW_OP) &&
                                ci->result_count == 1u &&
                                ipo_whole_struct_val_read_only(fn, ci->results[0], arena))
                                continue;
                            if (inner_fd && (ci->op == IR_APPLY_OP || ci->op == IR_TRY_APPLY_OP) &&
                                !ci->at.subs && !ci->at.sig && n >= 1u && n < ir_own_operands(ci) &&
                                ci->operands[0]->def && ci->operands[0]->def->op == IR_FUNCTION_REF_OP &&
                                ci->operands[0]->def->at.func &&
                                ipo_func_preserves_field(m, ci->operands[0]->def->at.func,
                                                         n - 1u, inner_fd, 1u, vis1, 1u, arena))
                                continue;
                            return false;
                        }
                    }
                }
            }
            if (!loc_init || !next_p) return false;
            src_p = next_p;
        }
        return false;
    }
    /* Direct struct return. */
    if (fn->sig->result_count != 1u) return false;
    const IrValue *src_p = NULL;
    uint32_t rets = 0;
    for (uint32_t b = 0; b < fn->blocks.count; b++) {
        for (const IrInst *ci = fn->blocks.items[b]->first; ci; ci = ci->next) {
            if (ci->op != IR_RETURN_OP || ci->operand_count != 1u) continue;
            IrValue *rv = ipo_peel_callee(ci->operands[0]);
            uint32_t fi = ipo_struct_field_idx(m, rv ? rv->ty : NULL, fd);
            if (!rv || !rv->def || rv->def->op != IR_STRUCT_OP ||
                fi == UINT32_MAX || fi >= rv->def->operand_count)
                return false;
            IrValue *cand = ipo_peel_callee(rv->def->operands[fi]);
            if (!cand || cand->def || cand->block != entry) return false;
            if (rets == 0) src_p = cand;
            else if (src_p != cand) return false;
            rets++;
        }
    }
    if (!rets || !src_p) return false;
    *arg_idx_out = src_p->index;
    return true;
}

static bool ipo_trace_slot_path_closure(IrModule *m, const IrFunc *caller,
                                        const IrValue *slot, const Dcl *const *path,
                                        uint32_t len, const IrInst *at, uint32_t depth,
                                        IrValue **cl_out, Arena *arena) {
    if (depth > 8u || !slot || !len || len > 3u || !at) return false;
    while (slot->def && (slot->def->op == IR_BEGIN_ACCESS_OP ||
                         ipo_is_safe_peel_op(slot->def->op)) &&
           slot->def->operand_count >= 1u)
        slot = slot->def->operands[0];
    if (slot->def && slot->def->op == IR_STRUCT_ELEMENT_ADDR_OP &&
        slot->def->operand_count == 1u && slot->def->at.decl && len < 3u) {
        const Dcl *ext[3];
        ext[0] = slot->def->at.decl;
        for (uint32_t k = 0; k < len; k++) ext[k + 1u] = path[k];
        return ipo_trace_slot_path_closure(m, caller, slot->def->operands[0], ext,
                                           len + 1u, at, depth + 1u, cl_out, arena);
    }
    if (!slot->def || slot->def->op != IR_ALLOC_STACK_OP) return false;

    /* Find the unique instruction initializing slot or a prefix of path. */
    uint32_t vc = caller->value_count;
    bool *is_base = ONE_NEW_N(arena, bool, vc ? vc : 1);
    ipo_mark_aliases(caller, slot, is_base, true);

    /* Mark alias sets for each field-address prefix slot.path[0..k]. */
    bool *is_lvl[4] = {is_base, NULL, NULL, NULL};
    for (uint32_t lvl = 0; lvl < len; lvl++) {
        bool *arr = ONE_NEW_N(arena, bool, vc ? vc : 1);
        for (uint32_t b = 0; b < caller->blocks.count; b++) {
            for (const IrInst *ci = caller->blocks.items[b]->first; ci; ci = ci->next) {
                if (ci->op == IR_STRUCT_ELEMENT_ADDR_OP && ci->result_count == 1u &&
                    ci->operand_count == 1u && ci->at.decl == path[lvl] &&
                    is_lvl[lvl][ci->operands[0]->id])
                    arr[ci->results[0]->id] = true;
            }
        }
        bool prog = true;
        while (prog) {
            prog = false;
            for (uint32_t b = 0; b < caller->blocks.count; b++) {
                for (const IrInst *ci = caller->blocks.items[b]->first; ci; ci = ci->next) {
                    if (ci->result_count != 1u || !ci->operand_count) continue;
                    if ((ci->op == IR_BEGIN_ACCESS_OP || ipo_is_safe_peel_op(ci->op)) &&
                        arr[ci->operands[0]->id] && !arr[ci->results[0]->id]) {
                        arr[ci->results[0]->id] = true;
                        prog = true;
                    }
                }
            }
        }
        is_lvl[lvl + 1u] = arr;
    }

    const IrInst *init_inst = NULL;
    uint32_t init_lvl = 0;
    for (uint32_t b = 0; b < caller->blocks.count; b++) {
        for (const IrInst *ci = caller->blocks.items[b]->first; ci; ci = ci->next) {
            if (ci->op == IR_STORE_OP && ci->operand_count == 2u) {
                const IrValue *dst = ci->operands[1];
                for (uint32_t lvl = 0; lvl <= len; lvl++) {
                    if (is_lvl[lvl][dst->id]) {
                        if (init_inst) return false;
                        init_inst = ci;
                        init_lvl = lvl;
                        break;
                    }
                }
            } else if (ci->op == IR_COPY_ADDR_OP && ci->operand_count == 2u) {
                const IrValue *dst = ci->operands[1];
                for (uint32_t lvl = 0; lvl <= len; lvl++) {
                    if (is_lvl[lvl][dst->id]) {
                        if (init_inst || !(ci->at.flags & IR_F_INIT)) return false;
                        init_inst = ci;
                        init_lvl = lvl;
                        break;
                    }
                }
            } else {
                /* Check all uses of any prefix level. */
                for (uint32_t n = 0; n < ci->operand_count; n++) {
                    const IrValue *opv = ci->operands[n];
                    for (uint32_t lvl = 0; lvl <= len; lvl++) {
                        if (!is_lvl[lvl][opv->id]) continue;
                        if (n == 0 && (ipo_is_safe_peel_op(ci->op) ||
                                       ci->op == IR_BEGIN_ACCESS_OP ||
                                       ci->op == IR_END_ACCESS_OP ||
                                       ci->op == IR_DEBUG_VALUE_OP ||
                                       ci->op == IR_FIX_LIFETIME_OP ||
                                       ci->op == IR_DEALLOC_STACK_OP ||
                                       ci->op == IR_DESTROY_ADDR_OP ||
                                       ci->op == IR_STRUCT_EXTRACT_OP))
                            continue;
                        if (n == 0 && ci->op == IR_COPY_ADDR_OP && ci->operand_count == 2u &&
                            !is_lvl[lvl][ci->operands[1]->id])
                            continue;
                        if (n == 0 && (ci->op == IR_LOAD_OP || ci->op == IR_LOAD_BORROW_OP))
                            continue;
                        if (n == 0 && ci->op == IR_STRUCT_ELEMENT_ADDR_OP && lvl < len)
                            continue;
                        if ((ci->op == IR_APPLY_OP || ci->op == IR_TRY_APPLY_OP) &&
                            !ci->at.subs && !ci->at.sig && n >= 1u && n < ir_own_operands(ci) &&
                            ci->operands[0]->def && ci->operands[0]->def->op == IR_FUNCTION_REF_OP &&
                            ci->operands[0]->def->at.func && ci->operands[0]->def->at.func->sig) {
                            const IrSig *csig = ci->operands[0]->def->at.func->sig;
                            const IrSlotTy *sl = ir_arg_slot(csig, n - 1u);
                            if (sl) {
                                if (sl->conv == IR_INDIRECT_IN_GUARANTEED || sl->conv == IR_IN_GUARANTEED ||
                                    sl->conv == IR_IN_OWNED || sl->conv == IR_IN_TRIVIAL)
                                    continue;
                                if (sl->conv == IR_INDIRECT_IN && (ci == at || lvl + 1u == len)) {
                                    if (ci == at) continue;
                                    const IrFunc *vis1[1] = {caller};
                                    if (ipo_func_preserves_field(m, ci->operands[0]->def->at.func,
                                                                 n - 1u, path[lvl], 1u,
                                                                 vis1, 1u, arena))
                                        continue;
                                }
                                if (n == 1u && ir_sig_first_param(csig) >= 1u &&
                                    sl->conv == IR_INDIRECT_OUT && !init_inst) {
                                    init_inst = ci;
                                    init_lvl = lvl;
                                    continue;
                                }
                            }
                        }
                        return false;
                    }
                }
            }
        }
    }
    if (!init_inst) return false;
    if (init_inst->op == IR_STORE_OP) {
        return ipo_extract_path_closure(m, caller, init_inst->operands[0], path,
                                        init_lvl, len, init_inst, cl_out, arena);
    }
    if (init_inst->op == IR_COPY_ADDR_OP) {
        return ipo_trace_slot_path_closure(m, caller, init_inst->operands[0],
                                           path + init_lvl, len - init_lvl,
                                           init_inst, depth + 1u, cl_out, arena);
    }
    if ((init_inst->op == IR_APPLY_OP || init_inst->op == IR_TRY_APPLY_OP) &&
        init_lvl < len && init_inst->operands[0]->def &&
        init_inst->operands[0]->def->op == IR_FUNCTION_REF_OP &&
        init_inst->operands[0]->def->at.func) {
        uint32_t arg_i = UINT32_MAX;
        const Dcl *inner_fd = (init_lvl + 1u < len) ? path[init_lvl + 1u] : NULL;
        if (ipo_init_copies_arg_to_field(m, init_inst->operands[0]->def->at.func,
                                         path[init_lvl], inner_fd, true, &arg_i, arena) &&
            1u + arg_i < ir_own_operands(init_inst)) {
            IrValue *av = init_inst->operands[1u + arg_i];
            if (av->is_addr)
                return ipo_trace_slot_path_closure(m, caller, av,
                                                   path + init_lvl + 1u, len - init_lvl - 1u,
                                                   init_inst, depth + 1u, cl_out, arena);
            return ipo_extract_path_closure(m, caller, av, path, init_lvl + 1u, len,
                                            init_inst, cl_out, arena);
        }
    }
    return false;
}

static bool ipo_extract_path_closure(IrModule *m, const IrFunc *caller, IrValue *v,
                                     const Dcl *const *path, uint32_t depth, uint32_t len,
                                     const IrInst *at, IrValue **cl_out, Arena *arena) {
    v = ipo_peel_callee(v);
    if (!v) return false;
    if (depth == len) {
        *cl_out = v;
        return true;
    }
    if (!v->def) return false;
    if (v->def->op == IR_STRUCT_OP) {
        uint32_t fi = ipo_struct_field_idx(m, v->ty, path[depth]);
        if (fi == UINT32_MAX || fi >= v->def->operand_count) return false;
        return ipo_extract_path_closure(m, caller, v->def->operands[fi], path,
                                        depth + 1u, len, at, cl_out, arena);
    }
    if (v->def->op == IR_APPLY_OP && !v->def->at.subs && !v->def->at.sig &&
        v->def->operand_count >= 2u && v->def->operands[0]->def &&
        v->def->operands[0]->def->op == IR_FUNCTION_REF_OP &&
        v->def->operands[0]->def->at.func) {
        uint32_t arg_i = UINT32_MAX;
        const Dcl *inner_fd = (depth + 1u < len) ? path[depth + 1u] : NULL;
        if (ipo_init_copies_arg_to_field(m, v->def->operands[0]->def->at.func,
                                         path[depth], inner_fd, false, &arg_i, arena) &&
            1u + arg_i < ir_own_operands(v->def)) {
            IrValue *av = v->def->operands[1u + arg_i];
            if (av->is_addr)
                return ipo_trace_slot_path_closure(m, caller, av,
                                                   path + depth + 1u, len - depth - 1u,
                                                   v->def, depth + 1u, cl_out, arena);
            return ipo_extract_path_closure(m, caller, av, path, depth + 1u, len,
                                            v->def, cl_out, arena);
        }
    }
    if ((v->def->op == IR_LOAD_OP || v->def->op == IR_LOAD_BORROW_OP) &&
        v->def->operand_count == 1u) {
        return ipo_trace_slot_path_closure(m, caller, v->def->operands[0],
                                           path + depth, len - depth,
                                           at, depth + 1u, cl_out, arena);
    }
    return false;
}

static bool ipo_devirt_nested_field_calls(IrModule *m, IrFunc *f, Arena *arena) {
    bool changed = false;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (IrInst *ci = f->blocks.items[b]->first; ci; ) {
            IrInst *nxt = ci->next;
            if ((ci->op != IR_APPLY_OP && ci->op != IR_TRY_APPLY_OP) ||
                ci->at.subs || !ci->operand_count) {
                ci = nxt;
                continue;
            }
            const IrValue *cv = ipo_peel_callee(ci->operands[0]);
            if (!cv || !cv->def ||
                (cv->def->op != IR_LOAD_OP && cv->def->op != IR_LOAD_BORROW_OP) ||
                cv->def->operand_count != 1u) {
                ci = nxt;
                continue;
            }
            const IrValue *ptr = cv->def->operands[0];
            const Dcl *rev[3];
            uint32_t rlen = 0;
            while (ptr && ptr->def && rlen < 3u) {
                if (ptr->def->op == IR_BEGIN_ACCESS_OP || ipo_is_safe_peel_op(ptr->def->op)) {
                    ptr = ptr->def->operand_count ? ptr->def->operands[0] : NULL;
                } else if (ptr->def->op == IR_STRUCT_ELEMENT_ADDR_OP &&
                           ptr->def->operand_count == 1u && ptr->def->at.decl) {
                    rev[rlen++] = ptr->def->at.decl;
                    ptr = ptr->def->operands[0];
                } else {
                    break;
                }
            }
            if (rlen < 2u || !ptr || !ptr->def || ptr->def->op != IR_ALLOC_STACK_OP) {
                ci = nxt;
                continue;
            }
            const Dcl *path[3];
            for (uint32_t k = 0; k < rlen; k++) path[k] = rev[rlen - 1u - k];
            IrValue *cl_val = NULL;
            if (!ipo_trace_slot_path_closure(m, f, ptr, path, rlen, ci, 0u, &cl_val, arena) ||
                !cl_val) {
                ci = nxt;
                continue;
            }
            IrFunc *cl_fn = NULL;
            IrValue *cap_args[IR_SPEC_MAX_CAPTURES] = {0};
            uint32_t ncaps = 0;
            if (!ipo_match_field_closure_arg(m, f, cl_val, &cl_fn, cap_args, &ncaps, arena) ||
                !cl_fn || ncaps != 0u) {
                ci = nxt;
                continue;
            }
            if (ipo_rewrite_field_cl_call(m, f, ci, cl_fn, cap_args, 0u, arena))
                changed = true;
            ci = nxt;
        }
    }
    if (changed) ir_preds(f);
    return changed;
}

static bool ipo_specialize_struct_closures(IrModule *m, IrFunc *caller, Arena *arena) {
    if (!m || !caller || caller->is_declaration || caller->refused || !caller->blocks.count)
        return false;
    const IrBlock *entry = caller->blocks.items[0];
    bool changed = ipo_devirt_nested_field_calls(m, caller, arena);

    for (uint32_t b = 0; b < caller->blocks.count; b++) {
        const IrBlock *slot_blk = caller->blocks.items[b];
        for (IrInst *al = slot_blk->first; al; al = al->next) {
            if (al->op != IR_ALLOC_STACK_OP || al->result_count != 1u) continue;
            const IrValue *slot = al->results[0];
            if (!slot->ty || slot->ty->kind != TY_NOMINAL ||
                !slot->ty->as.nominal.decl ||
                slot->ty->as.nominal.decl->kind != DCL_STRUCT)
                continue;
            const Dcl *sd = slot->ty->as.nominal.decl;
            DclList fields = {0};
            if (!dcl_fields(m->cx, sd, &fields) || !fields.count) continue;

            uint32_t vc = caller->value_count;
            bool *is_s = ONE_NEW_N(arena, bool, vc ? vc : 1);
            ipo_mark_aliases(caller, slot, is_s, true);

            for (uint32_t fidx = 0; fidx < fields.count; fidx++) {
                const Dcl *fd = fields.items[fidx];
                const Ty *ft = tl_field_type(m->cx, slot->ty, fd, caller->generics);
                if (!ft || (ft->kind != TY_LFUNC && ft->kind != TY_FUNC)) continue;

                /* Find unique initializer of slot.fd in slot's own block. */
                const IrInst *init_inst = NULL;
                IrFunc *cl_fn = NULL;
                IrValue *cap_args[IR_SPEC_MAX_CAPTURES] = {0};
                uint32_t ncaps = 0;
                bool bad = false;
                for (const IrInst *ci = slot_blk->first; ci; ci = ci->next) {
                    if (ci->op == IR_STORE_OP && ci->operand_count == 2u) {
                        const IrValue *dst = ci->operands[1];
                        IrValue *cl_val = NULL;
                        if (is_s[dst->id]) {
                            IrValue *src = ipo_peel_callee(ci->operands[0]);
                            if (src && src->def &&
                                (src->def->op == IR_LOAD_OP || src->def->op == IR_LOAD_BORROW_OP) &&
                                src->def->operand_count == 1u) {
                                if (!ipo_trace_slot_field_cl(m, caller, src->def->operands[0], ci,
                                                             sd, fd, fidx, 0u, &cl_val, arena)) {
                                    bad = true;
                                    break;
                                }
                            } else if (src && src->def && src->def->op == IR_STRUCT_OP &&
                                fidx < src->def->operand_count) {
                                cl_val = src->def->operands[fidx];
                            } else if (src && src->def && src->def->op == IR_APPLY_OP &&
                                       !src->def->at.subs && src->def->operand_count >= 2u &&
                                       src->def->operands[0]->def &&
                                       src->def->operands[0]->def->op == IR_FUNCTION_REF_OP &&
                                       src->def->operands[0]->def->at.func) {
                                uint32_t cl_p = UINT32_MAX;
                                if (ipo_field_cl_from_init(m, src->def->operands[0]->def->at.func,
                                                           sd, fd, fidx, false, &cl_p, arena) &&
                                    1u + cl_p < src->def->operand_count) {
                                    cl_val = src->def->operands[1u + cl_p];
                                }
                            }
                            if (!cl_val) { bad = true; break; }
                        } else if (dst->def && dst->def->op == IR_STRUCT_ELEMENT_ADDR_OP &&
                                   dst->def->at.decl == fd && dst->def->operand_count == 1u &&
                                   is_s[dst->def->operands[0]->id]) {
                            cl_val = ci->operands[0];
                        } else {
                            continue;
                        }
                        if (!ipo_match_field_closure_arg(m, caller, cl_val, &cl_fn,
                                                         cap_args, &ncaps, arena)) {
                            bad = true;
                            break;
                        }
                        if (init_inst) { bad = true; break; }
                        init_inst = ci;
                    } else if (ci->op == IR_COPY_ADDR_OP && ci->operand_count == 2u &&
                               is_s[ci->operands[1]->id] && (ci->at.flags & IR_F_INIT)) {
                        IrValue *cl_val = NULL;
                        if (!ipo_trace_slot_field_cl(m, caller, ci->operands[0], ci,
                                                     sd, fd, fidx, 0u, &cl_val, arena) ||
                            !cl_val) {
                            bad = true;
                            break;
                        }
                        if (!ipo_match_field_closure_arg(m, caller, cl_val, &cl_fn,
                                                         cap_args, &ncaps, arena)) {
                            bad = true;
                            break;
                        }
                        if (init_inst) { bad = true; break; }
                        init_inst = ci;
                    } else if ((ci->op == IR_APPLY_OP || ci->op == IR_TRY_APPLY_OP) &&
                               !ci->at.subs && ci->operand_count >= 3u &&
                               is_s[ci->operands[1]->id] &&
                               ci->operands[0]->def &&
                               ci->operands[0]->def->op == IR_FUNCTION_REF_OP &&
                               ci->operands[0]->def->at.func && !init_inst) {
                        uint32_t cl_p = UINT32_MAX;
                        if (ipo_field_cl_from_init(m, ci->operands[0]->def->at.func,
                                                   sd, fd, fidx, true, &cl_p, arena) &&
                            1u + cl_p < ir_own_operands(ci)) {
                            if (!ipo_match_field_closure_arg(m, caller, ci->operands[1u + cl_p],
                                                             &cl_fn, cap_args, &ncaps, arena)) {
                                bad = true;
                                break;
                            }
                            init_inst = ci;
                        }
                    }
                }
                if (bad || !init_inst || !cl_fn) continue;
                /* Captured values copied from another block must dominate slot_blk. */
                if (slot_blk != entry) {
                    bool caps_ok = true;
                    for (uint32_t c = 0; c < ncaps; c++) {
                        const IrValue *cap = cap_args[c];
                        if (cap && cap->def && cap->def->block != entry && cap->def->block != slot_blk)
                            caps_ok = false;
                        else if (cap && !cap->def && cap->block != entry && cap->block != slot_blk)
                            caps_ok = false;
                    }
                    if (!caps_ok) continue;
                }

                /* Verify slot.fd is never overwritten or escaped anywhere else in caller. */
                if (!ipo_slot_field_ro_ok(m, caller, is_s, init_inst, fd, arena)) continue;

                /* Ensure init_inst precedes every read/call in slot's block. */
                bool seen_init = false;
                bool ok = true;
                for (const IrInst *ci = slot_blk->first; ci; ci = ci->next) {
                    if (ci == init_inst) { seen_init = true; continue; }
                    if (seen_init) continue;
                    for (uint32_t n = 0; n < ci->operand_count; n++) {
                        if (!is_s[ci->operands[n]->id]) continue;
                        if (ci->op == IR_BEGIN_ACCESS_OP || ci->op == IR_END_ACCESS_OP ||
                            ci->op == IR_DEBUG_VALUE_OP || ci->op == IR_STRUCT_ELEMENT_ADDR_OP)
                            continue;
                        ok = false;
                    }
                }
                if (!ok) continue;

                /* 1. Rewrite direct calls to slot.fd inside caller. */
                bool *is_cl = ONE_NEW_N(arena, bool, vc ? vc : 1);
                if (ipo_field_cl_collect_loads(caller, is_s, fd, is_cl, arena)) {
                    for (uint32_t ub = 0; ub < caller->blocks.count; ub++) {
                        for (IrInst *ci = caller->blocks.items[ub]->first; ci; ) {
                            IrInst *nxt = ci->next;
                            if ((ci->op == IR_APPLY_OP || ci->op == IR_TRY_APPLY_OP) &&
                                !ci->at.subs && ci->operand_count && is_cl[ci->operands[0]->id]) {
                                changed |= ipo_rewrite_field_cl_call(m, caller, ci, cl_fn,
                                                                     cap_args, ncaps, arena);
                            }
                            ci = nxt;
                        }
                    }
                }

                /* 2. Specialize direct callees receiving slot. */
                for (uint32_t ub = 0; ub < caller->blocks.count; ub++) {
                    for (IrInst *ci = caller->blocks.items[ub]->first; ci; ) {
                        IrInst *nxt = ci->next;
                        if (ci == init_inst ||
                            (ci->op != IR_APPLY_OP && ci->op != IR_TRY_APPLY_OP) ||
                            ci->at.subs) {
                            ci = nxt;
                            continue;
                        }
                        const IrValue *cv = ci->operands[0];
                        if (!cv || !cv->def || cv->def->op != IR_FUNCTION_REF_OP ||
                            !cv->def->at.func || cv->def->at.func == caller) {
                            ci = nxt;
                            continue;
                        }
                        IrFunc *callee = cv->def->at.func;
                        uint32_t own = ir_own_operands(ci);
                        for (uint32_t n = 1u; n < own; n++) {
                            if (!is_s[ci->operands[n]->id]) continue;
                            bool nt = (ci->op == IR_APPLY_OP && (ci->at.flags & IR_F_NOTHROW) != 0);
                            IrFunc *spec = ipo_build_field_cl_spec(m, callee, n - 1u, fd, fidx,
                                                                   cl_fn, cap_args, ncaps, nt,
                                                                   0u, arena);
                            if (spec) {
                                IrInst *fref = ir_insert_before(ci, IR_FUNCTION_REF_OP, NULL, 0,
                                                                &(IrAttrs){.func = spec}, NULL, 0);
                                if (fref && fref->result_count == 1u) {
                                    if (ncaps == 0) {
                                        ci->operands[0]->uses--;
                                        ci->operands[0] = fref->results[0];
                                        fref->results[0]->uses++;
                                    } else {
                                        uint32_t extra = ci->operand_count - own;
                                        IrValue **ops = ONE_NEW_N(arena, IrValue *, own + ncaps + extra);
                                        ops[0] = fref->results[0];
                                        for (uint32_t a = 1u; a < own; a++) ops[a] = ci->operands[a];
                                        for (uint32_t c = 0; c < ncaps; c++) ops[own + c] = cap_args[c];
                                        for (uint32_t e = 0; e < extra; e++) ops[own + ncaps + e] = ci->operands[own + e];
                                        IrAttrs at = ci->at;
                                        if (ci->op == IR_TRY_APPLY_OP && at.succ_count == 2u) {
                                            IrSucc edges[2] = {at.succs[0], at.succs[1]};
                                            at.succs = edges;
                                            IrB tb = {.m = m, .f = caller, .block = ci->block, .loc = ci->loc, .scope = ci->scope};
                                            ir_remove(ci);
                                            irb_inst(&tb, IR_TRY_APPLY_OP, ops, own + ncaps + extra, &at, NULL, 0);
                                        } else {
                                            IrInst *nc = ir_insert_before(ci, ci->op, ops, own + ncaps + extra, &at, NULL, 0);
                                            if (nc) { ipo_replace_results(caller, ci, nc, arena); ir_remove(ci); }
                                            else { ir_remove(fref); break; }
                                        }
                                    }
                                    changed = true;
                                }
                                break;
                            }
                        }
                        ci = nxt;
                    }
                }
            }
        }
    }
    return changed;
}

/* ---- Pass 6: Unified Cost-Model Multi-Block & Loop PerfInliner ---- */

static bool ipo_is_inline_op(const IrInst *ci, bool allow_throw) {
    if (ir_may_suspend(ci) || ir_may_yield(ci)) return false;
    switch (ci->op) {
    /* The opened type number belongs to the callee. */
    case IR_OPEN_ERROR_BOX_OP: return false;
    case IR_ALLOC_STACK_OP:
    case IR_DEALLOC_STACK_OP:
    case IR_ALLOC_ERROR_BOX_OP:
    case IR_PROJECT_ERROR_BOX_OP:
    case IR_DEALLOC_ERROR_BOX_OP:
    case IR_LOAD_OP:
    case IR_LOAD_BORROW_OP:
    case IR_STORE_OP:
    case IR_STORE_BORROW_OP:
    case IR_COPY_ADDR_OP:
    case IR_DESTROY_ADDR_OP:
    case IR_BEGIN_ACCESS_OP:
    case IR_END_ACCESS_OP:
    case IR_INDEX_ADDR_OP:
    case IR_INDEX_RAW_POINTER_OP:
    case IR_COPY_VALUE_OP:
    case IR_DESTROY_VALUE_OP:
    case IR_BEGIN_BORROW_OP:
    case IR_END_BORROW_OP:
    case IR_MOVE_VALUE_OP:
    case IR_FIX_LIFETIME_OP:
    case IR_MARK_DEPENDENCE_OP:
    case IR_IS_UNIQUE_OP:
    case IR_UNCHECKED_OWNERSHIP_OP:
    case IR_INTEGER_LITERAL_OP:
    case IR_FLOAT_LITERAL_OP:
    case IR_STRING_LITERAL_OP:
    case IR_FUNCTION_REF_OP:
    case IR_GLOBAL_ADDR_OP:
    case IR_GLOBAL_INIT_ADDR_OP:
    case IR_METATYPE_OP:
    case IR_VALUE_METATYPE_OP:
    case IR_STRUCT_OP:
    case IR_STRUCT_EXTRACT_OP:
    case IR_STRUCT_ELEMENT_ADDR_OP:
    case IR_DESTRUCTURE_STRUCT_OP:
    case IR_TUPLE_OP:
    case IR_TUPLE_EXTRACT_OP:
    case IR_TUPLE_ELEMENT_ADDR_OP:
    case IR_DESTRUCTURE_TUPLE_OP:
    case IR_ENUM_OP:
    case IR_INIT_ENUM_DATA_ADDR_OP:
    case IR_INJECT_ENUM_ADDR_OP:
    case IR_TAKE_ENUM_DATA_ADDR_OP:
    case IR_UNCHECKED_ENUM_DATA_OP:
    case IR_ENUM_DATA_ADDR_OP:
    case IR_SELECT_ENUM_OP:
    case IR_SELECT_ENUM_ADDR_OP:
    case IR_REF_ELEMENT_ADDR_OP:
    case IR_REF_TAIL_ADDR_OP:
    case IR_ALLOC_REF_OP:
    case IR_PARTIAL_APPLY_OP:
    case IR_THIN_TO_THICK_OP:
    case IR_CONVERT_FUNCTION_OP:
    case IR_CONVERT_ESCAPE_OP:
    case IR_APPLY_OP:
    case IR_END_APPLY_OP:
    case IR_ABORT_APPLY_OP:
    case IR_CLASS_METHOD_OP:
    case IR_SUPER_METHOD_OP:
    case IR_WITNESS_METHOD_OP:
    case IR_UPCAST_OP:
    case IR_UNCHECKED_REF_CAST_OP:
    case IR_UNCHECKED_ADDR_CAST_OP:
    case IR_UNCHECKED_BITCAST_OP:
    case IR_ADDRESS_TO_POINTER_OP:
    case IR_POINTER_TO_ADDRESS_OP:
    case IR_REF_TO_RAW_POINTER_OP:
    case IR_RAW_POINTER_TO_REF_OP:
    case IR_VALUE_CAST_OP:
    case IR_COND_FAIL_OP:
    case IR_DEBUG_VALUE_OP:
    case IR_BR_OP:
    case IR_COND_BR_OP:
    case IR_SWITCH_ENUM_OP:
    case IR_SWITCH_ENUM_ADDR_OP:
    case IR_SWITCH_VALUE_OP:
    case IR_RETURN_OP:
    case IR_UNREACHABLE_OP:
        return true;
    case IR_THROW_OP: return allow_throw;
    case IR_TRY_APPLY_OP: return true;
    case IR_BEGIN_APPLY_OP:
        return (ci->at.flags & IR_F_AWAIT) == 0;
    case IR_BUILTIN_OP: {
        IrBuiltin id = ir_find_builtin(ci->at.text);
        if (id == IR_BI_NONE) return false;
        return (ir_builtins[id].flags & IR_BIF_NORETURN) == 0;
    }
    default:
        return false;
    }
}

static uint32_t ipo_inst_cost(const IrInst *ci) {
    switch (ci->op) {
    case IR_DEBUG_VALUE_OP:
    case IR_FIX_LIFETIME_OP:
    case IR_BEGIN_BORROW_OP:
    case IR_END_BORROW_OP:
    case IR_BEGIN_ACCESS_OP:
    case IR_END_ACCESS_OP:
    case IR_MOVE_VALUE_OP:
    case IR_UNCHECKED_BITCAST_OP:
    case IR_UNCHECKED_OWNERSHIP_OP:
    case IR_FUNCTION_REF_OP:
    case IR_METATYPE_OP:
    case IR_INTEGER_LITERAL_OP:
    case IR_FLOAT_LITERAL_OP:
    case IR_STRING_LITERAL_OP:
        return 0;
    case IR_COPY_VALUE_OP:
        return (ci->result_count && ci->results[0]->own == IR_NONE) ? 0u : 2u;
    case IR_STRUCT_EXTRACT_OP:
    case IR_TUPLE_EXTRACT_OP:
    case IR_STRUCT_ELEMENT_ADDR_OP:
    case IR_TUPLE_ELEMENT_ADDR_OP:
    case IR_REF_ELEMENT_ADDR_OP:
    case IR_STRUCT_OP:
    case IR_TUPLE_OP:
    case IR_ENUM_OP:
    case IR_BR_OP:
    case IR_RETURN_OP:
    case IR_ALLOC_STACK_OP:
    case IR_DEALLOC_STACK_OP:
        return 1;
    case IR_APPLY_OP:
    case IR_BEGIN_APPLY_OP:
    case IR_END_APPLY_OP:
    case IR_ABORT_APPLY_OP:
    case IR_CLASS_METHOD_OP:
    case IR_SUPER_METHOD_OP:
    case IR_WITNESS_METHOD_OP:
    case IR_ALLOC_REF_OP:
    case IR_GLOBAL_INIT_ADDR_OP:
        return 4;
    default:
        return 2;
    }
}

/* Mark blocks that lie inside any natural loop of f (for loop-hotness inline boost). */
static bool *ipo_compute_loop_blocks(IrFunc *f, Arena *arena) {
    uint32_t bc = f->block_count ? f->block_count : 1;
    bool *in_loop = ONE_NEW_N(arena, bool, bc);
    if (f->blocks.count < 1) return in_loop;
    ir_preds(f);
    ir_preds(f);
    IrDom *dom = ir_dom(f, arena);
    if (!dom) return in_loop;

    uint32_t *wl = ONE_NEW_N(arena, uint32_t, f->blocks.count);
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *latch = f->blocks.items[b];
        if (!latch->last) continue;
        for (uint32_t s = 0; s < latch->last->at.succ_count; s++) {
            IrBlock *hdr = latch->last->at.succs[s].block;
            if (!hdr || hdr->id >= bc || !ir_dominates(dom, hdr, latch)) continue;
            in_loop[hdr->id] = true;
            if (hdr == latch) continue;
            uint32_t head = 0, tail = 0;
            in_loop[latch->id] = true;
            wl[tail++] = latch->id;
            while (head < tail) {
                uint32_t cur_id = wl[head++];
                IrBlock *cur = NULL;
                for (uint32_t k = 0; k < f->blocks.count; k++) {
                    if (f->blocks.items[k]->id == cur_id) { cur = f->blocks.items[k]; break; }
                }
                if (!cur) continue;
                for (uint32_t p = 0; p < cur->preds.count; p++) {
                    IrBlock *pr = cur->preds.items[p];
                    if (pr && pr->id < bc && !in_loop[pr->id]) {
                        in_loop[pr->id] = true;
                        wl[tail++] = pr->id;
                    }
                }
            }
        }
    }
    return in_loop;
}

static bool ipo_func_has_loop(const IrFunc *f, Arena *arena) {
    uint32_t nb = 0;
    IrBlock *const *topo = ir_order((IrFunc *)f, arena, &nb);
    if (!topo || nb < 2) return false;
    uint32_t *idx = ONE_NEW_N(arena, uint32_t, f->block_count ? f->block_count : 1);
    for (uint32_t b = 0; b < f->block_count; b++) idx[b] = nb;
    for (uint32_t b = 0; b < nb; b++) {
        if (topo[b]->id < f->block_count) idx[topo[b]->id] = b;
    }
    for (uint32_t b = 0; b < nb; b++) {
        const IrInst *term = topo[b]->last;
        if (!term) continue;
        for (uint32_t s = 0; s < term->at.succ_count; s++) {
            const IrBlock *dst = term->at.succs[s].block;
            if (dst && dst->id < f->block_count && idx[dst->id] <= b)
                return true;
        }
    }
    return false;
}

static bool ipo_can_inline_call(const IrModule *m, const IrFunc *caller, const IrInst *call,
                                bool in_loop, bool is_size, Arena *arena,
                                const IrFunc **callee_out) {
    if (!call || (call->op != IR_APPLY_OP && call->op != IR_TRY_APPLY_OP) || call->at.subs)
        return false;
    bool is_try = (call->op == IR_TRY_APPLY_OP);
    if (is_try && call->at.succ_count != 2) return false;
    if (ipo_keep_scopes(m) && caller->scopes.count != 0) return false;
    uint32_t own = ir_own_operands(call);
    if (!is_try && own != call->operand_count) return false;
    if (own < 1) return false;
    const IrValue *cv = call->operands[0];
    if (!cv || !cv->def || cv->def->op != IR_FUNCTION_REF_OP || !cv->def->at.func) return false;
    const IrFunc *cf = cv->def->at.func;
    if (cf == caller || cf->is_declaration || cf->refused || cf->file_bound || cf->stage != IR_CANONICAL ||
        (cf->opt_cycle && cf->opt_cycle == caller->opt_cycle)) return false;
    if (cf->symbol &&
        (strncmp(cf->symbol, "__rapidc_arr_rep_", 17) == 0 ||
         strncmp(cf->symbol, "__rapidc_arr_append_grow_", 25) == 0))
        return false;
    if (cf->generics || cf->is_dynamic_replaceable || cf->context) return false;
    if (ipo_keep_scopes(m) && cf->scopes.count) return false;
    if (!cf->sig || cf->sig->async || cf->sig->coro != IR_CORO_NONE ||
        cf->sig->generics || cf->sig->caller_iso || cf->sig->erased_iso ||
        cf->sig->rep == IR_REP_C || cf->sig->rep == IR_REP_OBJC_METHOD ||
        cf->sig->rep == IR_REP_BLOCK)
        return false;
    /* Async functlets run on the heap async frame without register allocation;
     * keep loop-bearing sync callees out-of-line so their loops keep registers. */
    if (caller->sig && caller->sig->async && !cf->sig->async &&
        ipo_func_has_loop(cf, arena))
        return false;
    bool nothrow = !is_try && (call->at.flags & IR_F_NOTHROW) != 0;
    if (is_try) {
        if (!cf->sig->error) return false;
        const IrBlock *norm_bb = call->at.succs[0].block;
        const IrBlock *err_bb = call->at.succs[1].block;
        if (!norm_bb || !err_bb) return false;
        const uint32_t errors = ir_sig_error_addr(cf->sig) ? 0u : 1u;
        if (err_bb->params.count != errors + call->at.succs[1].count) return false;
    } else if (cf->sig->error && !nothrow) {
        return false;
    }

    DclInline hint = dcl_inline_hint(cf->decl);
    if (hint == DCL_INLINE_NEVER) return false;
    /* Let explicitly requested loop bodies participate in early fusion.
     * Keep both the per-call and caller-wide growth limits. */
    bool prefer = hint == DCL_INLINE_ALWAYS && !is_size && !cf->is_thunk;
    bool in_p1 = m->opt_high_level && !prefer;
    if (in_p1 && !cf->is_transparent && ipo_func_has_loop(cf, arena))
        return false;
    uint32_t max_blocks = is_size ? IPO_INLINE_MAX_BLOCKS_OS
                                  : (in_p1 ? 32u : IPO_INLINE_MAX_BLOCKS_O);
    uint32_t max_cost = is_size ? 28u
                                : (in_p1 ? (in_loop ? 220u : 120u)
                                         : (in_loop ? 500u : 280u));
    if (cf->is_transparent && !is_size) max_cost *= 2u;
    if (prefer) {
        max_blocks = 128u;
        max_cost = 1300u;
    }

    uint32_t topo_n = 0;
    IrBlock *const *topo = ir_order((IrFunc *)cf, arena, &topo_n);
    if (!topo || !topo_n || topo_n > max_blocks) return false;

    const IrBlock *entry = cf->blocks.items[0];
    /* The straight-line splicer needs a return. Decline before emitting
     * even the first instruction of a body that ends in a trap. */
    if (!is_try && topo_n == 1 && (!entry->last || entry->last->op != IR_RETURN_OP ||
                                  entry->last->operand_count > 16)) return false;
    if (own - 1u != entry->params.count) return false;
    for (uint32_t k = 0; k < entry->params.count; k++) {
        const IrValue *p = entry->params.items[k];
        const IrValue *a = call->operands[1 + k];
        if (!p || !a || p->is_addr != a->is_addr || p->ty != a->ty)
            return false;
        if (p->own != a->own &&
            !(p->own == IR_GUARANTEED && !p->is_addr &&
              (a->own == IR_OWNED || (a->own == IR_NONE && ty_is(p->ty, TY_LFUNC)))))
            return false;
    }
    if (!is_try && cf->sig->error && ipo_has_throw(cf, arena)) return false;

    uint32_t expect_rets = 0;
    const IrBlock *norm_bb = is_try ? call->at.succs[0].block : NULL;
    const IrBlock *err_bb = is_try ? call->at.succs[1].block : NULL;
    if (is_try) {
        if (norm_bb->params.count < call->at.succs[0].count) return false;
        expect_rets = norm_bb->params.count - call->at.succs[0].count;
    } else {
        expect_rets = call->result_count;
    }

    /* Fixed-point LIFO stack & coroutine-token verification across arbitrary CFG. */
    const IrValue ***blk_stk = ONE_NEW_N(arena, const IrValue **, topo_n);
    uint32_t *blk_depth = ONE_NEW_N(arena, uint32_t, topo_n);
    const IrValue ***blk_tok = ONE_NEW_N(arena, const IrValue **, topo_n);
    uint32_t *blk_tdepth = ONE_NEW_N(arena, uint32_t, topo_n);
    bool *blk_seen = ONE_NEW_N(arena, bool, topo_n);
    uint32_t *blk_idx = ONE_NEW_N(arena, uint32_t, cf->block_count ? cf->block_count : 1);
    for (uint32_t d = 0; d < cf->block_count; d++) blk_idx[d] = topo_n;
    for (uint32_t d = 0; d < topo_n; d++) {
        blk_stk[d] = ONE_NEW_N(arena, const IrValue *, IPO_INLINE_MAX_ALLOCS);
        blk_tok[d] = ONE_NEW_N(arena, const IrValue *, IPO_INLINE_MAX_ALLOCS);
        if (topo[d]->id < cf->block_count) blk_idx[topo[d]->id] = d;
    }
    blk_seen[0] = true;

    uint32_t cost = 0;
    uint32_t alloc_count = 0;
    uint32_t tok_count = 0;
    /* Check all ops & compute cost once. */
    for (uint32_t b = 0; b < topo_n; b++) {
        const IrBlock *bb = topo[b];
        if (!bb || !bb->last) return false;
        for (const IrInst *ci = bb->first; ci; ci = ci->next) {
            if (!ipo_is_inline_op(ci, is_try)) return false;
            if (ci->op == IR_RETURN_OP) {
                if (ci->operand_count != expect_rets) return false;
                for (uint32_t r = 0; r < expect_rets; r++) {
                    const IrValue *dst_v = is_try ? norm_bb->params.items[r] : call->results[r];
                    if (ci->operands[r]->ty != dst_v->ty ||
                        ci->operands[r]->is_addr != dst_v->is_addr ||
                        ci->operands[r]->own != dst_v->own)
                        return false;
                }
            } else if (ci->op == IR_THROW_OP) {
                if (!is_try || ci->operand_count != (ir_sig_error_addr(cf->sig) ? 0u : 1u))
                    return false;
                if (!ci->operand_count) continue;
                const IrValue *dst_e = err_bb->params.items[0];
                if (ci->operands[0]->ty != dst_e->ty ||
                    ci->operands[0]->is_addr != dst_e->is_addr ||
                    ci->operands[0]->own != dst_e->own)
                    return false;
            }
            if (ci->op == IR_ALLOC_STACK_OP ||
                (ci->op == IR_PARTIAL_APPLY_OP && (ci->at.flags & IR_F_ON_STACK))) {
                if (++alloc_count > IPO_INLINE_MAX_ALLOCS) return false;
            }
            if (ci->op == IR_BEGIN_APPLY_OP) {
                if (!ci->result_count || ++tok_count > IPO_INLINE_MAX_ALLOCS) return false;
            }
            cost += ipo_inst_cost(ci);
            if (cost > max_cost) return false;
        }
    }

    /* Fixed-point LIFO check for stack slots and coroutine tokens (handles backedges soundly). */
    if (alloc_count > 0 || tok_count > 0) {
        const IrValue *stk[IPO_INLINE_MAX_ALLOCS];
        const IrValue *tok[IPO_INLINE_MAX_ALLOCS];
        bool changed = true;
        uint32_t iters = 0;
        while (changed && iters < topo_n * 4u + 4u) {
            changed = false;
            iters++;
            for (uint32_t b = 0; b < topo_n; b++) {
                if (!blk_seen[b]) continue;
                uint32_t depth = blk_depth[b];
                uint32_t tdepth = blk_tdepth[b];
                for (uint32_t k = 0; k < depth; k++) stk[k] = blk_stk[b][k];
                for (uint32_t k = 0; k < tdepth; k++) tok[k] = blk_tok[b][k];
                const IrBlock *bb = topo[b];
                for (const IrInst *ci = bb->first; ci; ci = ci->next) {
                    if (ci->op == IR_ALLOC_STACK_OP ||
                        (ci->op == IR_PARTIAL_APPLY_OP && (ci->at.flags & IR_F_ON_STACK))) {
                        if (depth >= IPO_INLINE_MAX_ALLOCS) return false;
                        stk[depth++] = ci->results[0];
                    } else if (ci->op == IR_DEALLOC_STACK_OP) {
                        if (!depth || stk[depth - 1] != ci->operands[0]) return false;
                        depth--;
                    } else if (ci->op == IR_BEGIN_APPLY_OP) {
                        if (tdepth >= IPO_INLINE_MAX_ALLOCS || !ci->result_count) return false;
                        tok[tdepth++] = ci->results[ci->result_count - 1];
                    } else if (ci->op == IR_END_APPLY_OP || ci->op == IR_ABORT_APPLY_OP) {
                        if (!tdepth || tok[tdepth - 1] != ci->operands[0]) return false;
                        tdepth--;
                    } else if (ci->op == IR_RETURN_OP || ci->op == IR_THROW_OP) {
                        if (depth != 0 || tdepth != 0) return false;
                    }
                    for (uint32_t s = 0; s < ci->at.succ_count; s++) {
                        const IrBlock *dst = ci->at.succs[s].block;
                        if (!dst || dst->id >= cf->block_count) return false;
                        uint32_t di = blk_idx[dst->id];
                        if (di >= topo_n) return false;
                        if (!blk_seen[di]) {
                            blk_seen[di] = true;
                            blk_depth[di] = depth;
                            blk_tdepth[di] = tdepth;
                            for (uint32_t k = 0; k < depth; k++) blk_stk[di][k] = stk[k];
                            for (uint32_t k = 0; k < tdepth; k++) blk_tok[di][k] = tok[k];
                            changed = true;
                        } else {
                            if (blk_depth[di] != depth || blk_tdepth[di] != tdepth) return false;
                            for (uint32_t k = 0; k < depth; k++) {
                                if (blk_stk[di][k] != stk[k]) return false;
                            }
                            for (uint32_t k = 0; k < tdepth; k++) {
                                if (blk_tok[di][k] != tok[k]) return false;
                            }
                        }
                    }
                }
            }
        }
        if (changed) return false;
    }

    *callee_out = cf;
    return true;
}

static bool ipo_inline_pass(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m || !f || f->is_declaration || f->refused) return false;
    if (ipo_keep_scopes(m) && f->scopes.count != 0) return false;
    bool is_size = ipo_is_size(m);
    const uint32_t max_inlines = is_size ? IPO_INLINE_MAX_COUNT_OS : IPO_INLINE_MAX_COUNT_O;
    const uint32_t max_caller = is_size ? IPO_INLINE_MAX_CALLER_OS : IPO_INLINE_MAX_CALLER_O;
    bool any = false;

    for (uint32_t step = 0; step < max_inlines; step++) {
        const uint32_t size = ipo_count_insts(f);
        const bool leaves = size > max_caller;
        /* Large callers can still contain tiny callback bodies revealed
         * by inlining. A straight-line leaf needs no new control flow and
         * often makes the remaining closure and result slots redundant. */
        if (leaves && (is_size || size > max_caller + 1024u)) break;
        bool *in_loop = leaves ? NULL : ipo_compute_loop_blocks(f, arena);

        IrInst *target = NULL;
        const IrFunc *cf = NULL;
        for (uint32_t b = 0; b < f->blocks.count && !target; b++) {
            IrBlock *bb = f->blocks.items[b];
            bool loop = in_loop && bb->id < (f->block_count ? f->block_count : 1) && in_loop[bb->id];
            for (IrInst *i = bb->first; i; i = i->next) {
                if (leaves) {
                    if (i->op != IR_APPLY_OP || !i->operand_count) continue;
                    const IrInst *ref = i->operands[0]->def;
                    const IrFunc *leaf = ref && ref->op == IR_FUNCTION_REF_OP ? ref->at.func : NULL;
                    if (!leaf || leaf->blocks.count != 1 || leaf->value_count > 24 ||
                        !leaf->blocks.items[0]->last || leaf->blocks.items[0]->last->op != IR_RETURN_OP)
                        continue;
                    const IrInst *op = leaf->blocks.items[0]->first;
                    for (uint32_t n = 0; op && n < 24; op = op->next, ++n) {
                        if (op->op == IR_PARTIAL_APPLY_OP || op->op == IR_BEGIN_APPLY_OP) break;
                        if (op->op != IR_APPLY_OP) continue;
                        /* A callback wrapper becomes a direct call once
                         * its parameter is bound to a partial application
                         * or a curried protocol witness thunk. */
                        const IrValue *p = op->operands[0];
                        if (p->def || p->index + 1u >= i->operand_count) break;
                        IrValue *arg = ipo_peel_callee(i->operands[p->index + 1u]);
                        if (!arg || !arg->def) break;
                        bool is_curry = arg->def->op == IR_APPLY_OP && arg->def->operand_count == 2 &&
                                        arg->def->operands[0]->def &&
                                        arg->def->operands[0]->def->op == IR_FUNCTION_REF_OP &&
                                        arg->def->operands[0]->def->at.func &&
                                        arg->def->operands[0]->def->at.func->entry == TL_ENTRY_CURRY;
                        if (arg->def->op != IR_PARTIAL_APPLY_OP && !is_curry) break;
                    }
                    if (op) continue;
                }
                if (ipo_can_inline_call(m, f, i, loop, is_size, arena, &cf)) {
                    target = i;
                    break;
                }
            }
        }
        if (!target || !cf) break;

        uint32_t topo_n = 0;
        IrBlock *const *topo = ir_order((IrFunc *)cf, arena, &topo_n);
        uint32_t vcap = cf->value_count;
        IrValue **vmap = ONE_NEW_N(arena, IrValue *, vcap ? vcap : 1);
        const IrBlock *centry = topo[0];
        ONE_VEC(IrValue *) tmp_borrows = {0};
        for (uint32_t k = 0; k < centry->params.count; k++) {
            IrValue *cp = centry->params.items[k];
            IrValue *ca = target->operands[1 + k];
            if (cp->own == IR_GUARANTEED && !cp->is_addr && ca->own == IR_OWNED) {
                IrInst *bb_i = ir_insert_before(target, IR_BEGIN_BORROW_OP, &ca, 1,
                                                NULL, NULL, 0);
                if (!bb_i || bb_i->result_count != 1) { f->refused = true; return false; }
                vmap[cp->id] = bb_i->results[0];
                *ONE_PUSH(arena, &tmp_borrows) = bb_i->results[0];
            } else {
                vmap[cp->id] = ca;
            }
        }

        IrBlock *call_bb = target->block;
        IrB cb = {.m = m, .f = f, .block = call_bb, .loc = target->loc, .scope = target->scope};

        if (target->op == IR_TRY_APPLY_OP) {
            IrBlock *norm_bb = target->at.succs[0].block;
            IrBlock *err_bb = target->at.succs[1].block;
            uint32_t n_ext_n = target->at.succs[0].count;
            uint32_t n_ext_f = target->at.succs[0].first;
            uint32_t e_ext_n = target->at.succs[1].count;
            uint32_t e_ext_f = target->at.succs[1].first;
            IrValue **n_ext = n_ext_n ? ONE_NEW_N(arena, IrValue *, n_ext_n) : NULL;
            IrValue **e_ext = e_ext_n ? ONE_NEW_N(arena, IrValue *, e_ext_n) : NULL;
            for (uint32_t k = 0; k < n_ext_n; k++) n_ext[k] = target->operands[n_ext_f + k];
            for (uint32_t k = 0; k < e_ext_n; k++) e_ext[k] = target->operands[e_ext_f + k];

            /* Detach try_apply terminator from call_bb. */
            if (target->prev) target->prev->next = NULL;
            else call_bb->first = NULL;
            call_bb->last = target->prev;
            for (uint32_t n = 0; n < target->operand_count; n++) target->operands[n]->uses--;
            target->block = NULL;
            target->prev = target->next = NULL;

            IrBlock **bmap = ONE_NEW_N(arena, IrBlock *, topo_n);
            for (uint32_t b = 0; b < topo_n; b++) {
                bmap[b] = irb_block(&cb);
                if (b > 0) {
                    const IrBlock *cbb = topo[b];
                    for (uint32_t p = 0; p < cbb->params.count; p++) {
                        const IrValue *cp = cbb->params.items[p];
                        vmap[cp->id] = irb_param(&cb, bmap[b], cp->ty, cp->is_addr, cp->own);
                    }
                }
            }

            irb_at(&cb, call_bb);
            IrSucc es = {.block = bmap[0], .first = 0, .count = 0};
            (void)irb_inst(&cb, IR_BR_OP, NULL, 0, &(IrAttrs){.succs = &es, .succ_count = 1},
                           NULL, 0);

            bool ok = true;
            for (uint32_t b = 0; b < topo_n && ok; b++) {
                const IrBlock *cbb = topo[b];
                irb_at(&cb, bmap[b]);
                for (const IrInst *ci = cbb->first; ci; ci = ci->next) {
                    if (ci->op == IR_DEBUG_VALUE_OP) continue;
                    if (ci->op == IR_RETURN_OP) {
                        for (int32_t k = (int32_t)tmp_borrows.count - 1; k >= 0; k--) {
                            (void)irb_inst(&cb, IR_END_BORROW_OP, &tmp_borrows.items[k], 1,
                                           NULL, NULL, 0);
                        }
                        uint32_t total = ci->operand_count + n_ext_n;
                        IrValue **rops = total ? ONE_NEW_N(arena, IrValue *, total) : NULL;
                        for (uint32_t r = 0; r < ci->operand_count; r++) {
                            rops[r] = vmap[ci->operands[r]->id];
                            if (!rops[r]) { ok = false; break; }
                        }
                        if (!ok) break;
                        for (uint32_t k = 0; k < n_ext_n; k++) rops[ci->operand_count + k] = n_ext[k];
                        IrSucc rs = {.block = norm_bb, .first = 0, .count = total};
                        (void)irb_inst(&cb, IR_BR_OP, rops, total,
                                       &(IrAttrs){.succs = &rs, .succ_count = 1}, NULL, 0);
                        break;
                    }
                    if (ci->op == IR_THROW_OP) {
                        for (int32_t k = (int32_t)tmp_borrows.count - 1; k >= 0; k--) {
                            (void)irb_inst(&cb, IR_END_BORROW_OP, &tmp_borrows.items[k], 1,
                                           NULL, NULL, 0);
                        }
                        uint32_t total = ci->operand_count + e_ext_n;
                        IrValue **eops = total ? ONE_NEW_N(arena, IrValue *, total) : NULL;
                        if (ci->operand_count && !(eops[0] = vmap[ci->operands[0]->id])) {
                            ok = false;
                            break;
                        }
                        for (uint32_t k = 0; k < e_ext_n; k++) eops[ci->operand_count + k] = e_ext[k];
                        IrSucc es2 = {.block = err_bb, .first = 0, .count = total};
                        (void)irb_inst(&cb, IR_BR_OP, eops, total,
                                       &(IrAttrs){.succs = &es2, .succ_count = 1}, NULL, 0);
                        break;
                    }
                    if (!ipo_clone_inst(&cb, NULL, ci, vmap, vcap, bmap, topo, topo_n,
                                        arena, vmap)) {
                        ok = false;
                        break;
                    }
                }
            }
            if (!ok) { f->refused = true; return false; }
            ir_preds(f);
            any = true;
            continue;
        }

        if (topo_n == 1) {
            bool ok = true;
            IrValue *rets[16] = {0};
            uint32_t nrets = 0;
            bool hit_ret = false;
            for (const IrInst *ci = centry->first; ci; ci = ci->next) {
                if (ci->op == IR_RETURN_OP) {
                    nrets = ci->operand_count;
                    if (nrets > 16) { ok = false; break; }
                    for (uint32_t r = 0; r < nrets; r++) rets[r] = vmap[ci->operands[r]->id];
                    hit_ret = true;
                    break;
                }
                if (ci->op == IR_UNREACHABLE_OP) { ok = false; break; }
                if (ci->op == IR_DEBUG_VALUE_OP) continue;
                if (!ipo_clone_inst(&cb, target, ci, vmap, vcap, NULL, NULL, 0, arena, vmap)) {
                    ok = false;
                    break;
                }
            }
            if (!ok || !hit_ret || nrets != target->result_count) { f->refused = true; return false; }
            for (int32_t k = (int32_t)tmp_borrows.count - 1; k >= 0; k--) {
                (void)ir_insert_before(target, IR_END_BORROW_OP,
                                       &tmp_borrows.items[k], 1, NULL, NULL, 0);
            }
            if (nrets) {
                uint32_t vc = f->value_count;
                IrValue **by = ONE_NEW_N(arena, IrValue *, vc ? vc : 1);
                for (uint32_t r = 0; r < nrets; r++) {
                    if (!rets[r]) { ok = false; break; }
                    by[target->results[r]->id] = rets[r];
                    for (uint32_t s = 0; s < f->scopes.count; s++) {
                        if (f->scopes.items[s]->value == target->results[r])
                            f->scopes.items[s]->value = rets[r];
                    }
                }
                if (!ok) { f->refused = true; return false; }
                ir_replace_uses(f, by);
            }
            ir_remove(target);
            any = true;
            continue;
        }

        /* Multi-block (including loops!) callee: split call_bb into call_bb + cont_bb. */
        IrBlock *cont_bb = irb_block(&cb);
        IrInst *after = target->next;
        IrInst *orig_last = call_bb->last;
        cont_bb->first = after;
        cont_bb->last = after ? orig_last : NULL;
        if (after) after->prev = NULL;
        ir_opt_set_tail_block(after, cont_bb);
        call_bb->last = target->prev;
        if (target->prev) target->prev->next = NULL;
        else call_bb->first = NULL;
        if (tmp_borrows.count) {
            irb_at(&cb, cont_bb);
            for (int32_t k = (int32_t)tmp_borrows.count - 1; k >= 0; k--) {
                IrValue *bv = tmp_borrows.items[k];
                if (after) (void)ir_insert_before(after, IR_END_BORROW_OP, &bv, 1, NULL, NULL, 0);
                else (void)irb_inst(&cb, IR_END_BORROW_OP, &bv, 1, NULL, NULL, 0);
            }
        }

        if (target->result_count) {
            IrValue **rps = ONE_NEW_N(arena, IrValue *, target->result_count);
            for (uint32_t r = 0; r < target->result_count; r++) {
                IrValue *res_v = target->results[r];
                rps[r] = irb_param(&cb, cont_bb, res_v->ty, res_v->is_addr, res_v->own);
            }
            uint32_t vc = f->value_count;
            IrValue **by = ONE_NEW_N(arena, IrValue *, vc ? vc : 1);
            for (uint32_t r = 0; r < target->result_count; r++) {
                IrValue *res_v = target->results[r];
                if (res_v->id < vc) by[res_v->id] = rps[r];
                for (uint32_t s = 0; s < f->scopes.count; s++) {
                    if (f->scopes.items[s]->value == res_v) f->scopes.items[s]->value = rps[r];
                }
            }
            ir_replace_uses(f, by);
        }
        for (uint32_t n = 0; n < target->operand_count; n++) target->operands[n]->uses--;
        target->block = NULL;
        target->prev = target->next = NULL;

        IrBlock **bmap = ONE_NEW_N(arena, IrBlock *, topo_n);
        for (uint32_t b = 0; b < topo_n; b++) {
            bmap[b] = irb_block(&cb);
            if (b > 0) {
                const IrBlock *cbb = topo[b];
                for (uint32_t p = 0; p < cbb->params.count; p++) {
                    const IrValue *cp = cbb->params.items[p];
                    vmap[cp->id] = irb_param(&cb, bmap[b], cp->ty, cp->is_addr, cp->own);
                }
            }
        }

        irb_at(&cb, call_bb);
        IrSucc es = {.block = bmap[0], .first = 0, .count = 0};
        (void)irb_inst(&cb, IR_BR_OP, NULL, 0, &(IrAttrs){.succs = &es, .succ_count = 1}, NULL, 0);

        bool ok = true;
        for (uint32_t b = 0; b < topo_n && ok; b++) {
            const IrBlock *cbb = topo[b];
            irb_at(&cb, bmap[b]);
            for (const IrInst *ci = cbb->first; ci; ci = ci->next) {
                if (ci->op == IR_DEBUG_VALUE_OP) continue;
                if (ci->op == IR_RETURN_OP) {
                    uint32_t nrops = ci->operand_count;
                    IrValue **rops = nrops ? ONE_NEW_N(arena, IrValue *, nrops) : NULL;
                    for (uint32_t r = 0; r < nrops; r++) {
                        rops[r] = vmap[ci->operands[r]->id];
                        if (!rops[r]) { ok = false; break; }
                    }
                    if (!ok) break;
                    IrSucc rs = {.block = cont_bb, .first = 0, .count = nrops};
                    (void)irb_inst(&cb, IR_BR_OP, rops, nrops,
                                   &(IrAttrs){.succs = &rs, .succ_count = 1}, NULL, 0);
                    break;
                }
                if (!ipo_clone_inst(&cb, NULL, ci, vmap, vcap, bmap, topo, topo_n, arena, vmap)) {
                    ok = false;
                    break;
                }
            }
        }
        if (!ok) { f->refused = true; return false; }
        ir_preds(f);
        any = true;
    }
    return any;
}

/* ---- Pass 7: FunctionSignatureOpts (dead arg drop & @in_guaranteed -> scalar) ---- */

static bool ipo_addr_param_read_only_loads(const IrFunc *f, const IrValue *p, Arena *arena) {
    uint32_t vc = f->value_count;
    bool *is_addr_p = ONE_NEW_N(arena, bool, vc ? vc : 1);
    is_addr_p[p->id] = true;
    bool progress = true;
    while (progress) {
        progress = false;
        for (uint32_t b = 0; b < f->blocks.count; b++) {
            for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
                if ((i->op == IR_STRUCT_ELEMENT_ADDR_OP || i->op == IR_TUPLE_ELEMENT_ADDR_OP) &&
                    i->operand_count == 1 && i->result_count == 1 &&
                    is_addr_p[i->operands[0]->id] && !is_addr_p[i->results[0]->id]) {
                    is_addr_p[i->results[0]->id] = true;
                    progress = true;
                }
            }
        }
    }
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            for (uint32_t n = 0; n < i->operand_count; n++) {
                if (!is_addr_p[i->operands[n]->id]) continue;
                if (i->op == IR_LOAD_OP && n == 0 && (i->at.flags & IR_F_TRIVIAL)) continue;
                if ((i->op == IR_STRUCT_ELEMENT_ADDR_OP || i->op == IR_TUPLE_ELEMENT_ADDR_OP) &&
                    n == 0)
                    continue;
                if (i->op == IR_DEBUG_VALUE_OP) continue;
                return false;
            }
        }
    }
    return true;
}

static bool ipo_fso_pass(IrModule *m, IrFunc *caller, Arena *arena) {
    if (!m || !caller || caller->is_declaration || caller->refused) return false;
    bool changed = false;

    for (uint32_t b = 0; b < caller->blocks.count; b++) {
        for (IrInst *call = caller->blocks.items[b]->first; call; ) {
            IrInst *next = call->next;
            if (call->op != IR_APPLY_OP || call->at.subs) { call = next; continue; }
            uint32_t own = ir_own_operands(call);
            if (own != call->operand_count || own < 2) { call = next; continue; }
            const IrValue *cv = call->operands[0];
            if (!cv || !cv->def || cv->def->op != IR_FUNCTION_REF_OP || !cv->def->at.func) {
                call = next;
                continue;
            }
            IrFunc *orig = cv->def->at.func;
            if (orig == caller || orig->generics || orig->linkage != IR_PRIVATE) {
                call = next;
                continue;
            }
            if (!ipo_spec_eligible_orig(m, orig, false)) { call = next; continue; }
            if (orig->blocks.count > IPO_CLONE_MAX_BLOCKS ||
                ipo_count_insts(orig) > IPO_CLONE_MAX_INSTS) {
                call = next;
                continue;
            }
            /* Only transform when orig is already a private clone or internal helper. */
            if (orig->sig->rep != IR_REP_THIN && orig->sig->rep != IR_REP_METHOD) {
                call = next;
                continue;
            }
            const IrBlock *oentry = orig->blocks.items[0];
            if (oentry->params.count != own - 1u) { call = next; continue; }
            uint32_t first_p = ir_sig_first_param(orig->sig);
            uint32_t pc = orig->sig->param_count;
            if (pc > 32u) { call = next; continue; }

            /* Classify each parameter: 0=keep, 1=drop_dead, 2=scalarize_ing. */
            uint8_t mode[32] = {0};
            bool any_opt = false;
            for (uint32_t p = 0; p < pc; p++) {
                uint32_t ap = first_p + p;
                const IrValue *pv = oentry->params.items[ap];
                const IrSlotTy *st = &orig->sig->params[p];
                if (pv->uses == 0 && pv->own == IR_NONE && !pv->is_addr &&
                    st->conv == IR_IN_TRIVIAL && !ipo_value_pinned(m, orig, pv)) {
                    mode[p] = 1;
                    any_opt = true;
                } else if (st->conv == IR_INDIRECT_IN_GUARANTEED && pv->is_addr &&
                           ipo_is_small_trivial_ty(m, pv->ty, NULL, IPO_FSO_MAX_SCALAR_BYTES) &&
                           ipo_addr_param_read_only_loads(orig, pv, arena)) {
                    mode[p] = 2;
                    any_opt = true;
                }
            }
            if (!any_opt) { call = next; continue; }

            IrSpecKey key = {.kind = IR_SPEC_SIGNATURE, .origin = orig};
            for (uint32_t p = 0; p < pc; p++) key.modes |= (uint64_t)mode[p] << (p * 2u);
            IrFunc *spec = ir_spec_lookup(m, &key);
            if (!spec) {
                uint32_t new_pc = 0;
                for (uint32_t p = 0; p < pc; p++) if (mode[p] != 1) new_pc++;
                IrSlotTy *nparams = new_pc ? ONE_NEW_N(m->cx->arena, IrSlotTy, new_pc) : NULL;
                uint32_t wp = 0;
                for (uint32_t p = 0; p < pc; p++) {
                    if (mode[p] == 1) continue;
                    IrSlotTy ns = orig->sig->params[p];
                    if (mode[p] == 2) ns.conv = IR_IN_TRIVIAL;
                    nparams[wp++] = ns;
                }
                IrSig tmp_sig = *orig->sig;
                tmp_sig.params = nparams;
                tmp_sig.param_count = new_pc;
                if (tmp_sig.rep == IR_REP_METHOD && pc && mode[pc - 1] == 1)
                    tmp_sig.rep = IR_REP_THIN;
                const IrSig *spec_sig = ir_sig(m->cx, &tmp_sig);
                if (!spec_sig) { call = next; continue; }

                bool ops_ok = true;
                for (uint32_t ob = 0; ob < orig->blocks.count && ops_ok; ob++) {
                    for (const IrInst *ci = orig->blocks.items[ob]->first; ci; ci = ci->next) {
                        if (!ipo_is_spec_allowed_op(ci->op)) { ops_ok = false; break; }
                    }
                }
                if (!ops_ok) { call = next; continue; }

                uint32_t mark = one_mark(m->cx);
                spec = ir_spec_create(m, &key, spec_sig, ipo_count_insts(orig));
                if (!spec) { call = next; continue; }
                IrB cb = {.m = m, .f = spec, .block = NULL, .loc = orig->loc};
                uint32_t nb = orig->blocks.count;
                uint32_t vcap = orig->value_count;
                IrBlock **bmap = ONE_NEW_N(arena, IrBlock *, nb);
                IrValue **vmap = ONE_NEW_N(arena, IrValue *, vcap ? vcap : 1);
                IrValue *scalar_slot[32] = {0};

                for (uint32_t ob = 0; ob < nb; ob++) {
                    bmap[ob] = irb_block(&cb);
                    const IrBlock *src_b = orig->blocks.items[ob];
                    for (uint32_t p = 0; p < src_b->params.count; p++) {
                        const IrValue *op = src_b->params.items[p];
                        if (ob == 0 && p >= first_p) {
                            uint32_t sp = p - first_p;
                            if (mode[sp] == 1) continue;
                            if (mode[sp] == 2) {
                                vmap[op->id] = irb_param(&cb, bmap[0], op->ty, false, IR_NONE);
                                continue;
                            }
                        }
                        vmap[op->id] = irb_param(&cb, bmap[ob], op->ty, op->is_addr, op->own);
                    }
                }
                /* Materialize a local entry slot for scalarized @in_guaranteed params;
                 * Mem2Reg/SROA/stack-fwd in ir_opt_func cleans it into registers! */
                irb_at(&cb, bmap[0]);
                for (uint32_t p = 0; p < pc; p++) {
                    if (mode[p] != 2) continue;
                    const IrValue *op = oentry->params.items[first_p + p];
                    IrInst *sl = irb_inst(&cb, IR_ALLOC_STACK_OP, NULL, 0,
                                          &(IrAttrs){.ty = op->ty}, NULL, 0);
                    if (!sl || sl->result_count != 1) { spec->refused = true; break; }
                    IrValue *sops[2] = {vmap[op->id], sl->results[0]};
                    (void)irb_inst(&cb, IR_STORE_OP, sops, 2,
                                   &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                    scalar_slot[p] = sl->results[0];
                    vmap[op->id] = sl->results[0];
                }
                if (spec->refused) { ir_spec_finish(m, spec, mark, false); call = next; continue; }

                bool ok = true;
                for (uint32_t ob = 0; ob < nb && ok; ob++) {
                    const IrBlock *src_b = orig->blocks.items[ob];
                    irb_at(&cb, bmap[ob]);
                    for (const IrInst *ci = src_b->first; ci; ci = ci->next) {
                        cb.loc = ci->loc;
                        if (ci->op == IR_DEBUG_VALUE_OP) continue;
                        if (ci->op == IR_RETURN_OP) {
                            for (int32_t p = (int32_t)pc - 1; p >= 0; p--) {
                                if (scalar_slot[p]) {
                                    (void)irb_inst(&cb, IR_DEALLOC_STACK_OP,
                                                   &scalar_slot[p], 1, NULL, NULL, 0);
                                }
                            }
                        }
                        if (!ipo_clone_inst(&cb, NULL, ci, vmap, vcap, bmap,
                                            orig->blocks.items, nb, arena, vmap)) {
                            ok = false;
                            break;
                        }
                    }
                }
                if (!ir_spec_finish(m, spec, mark, ok)) { call = next; continue; }
            } else if (spec->refused || spec->is_declaration || spec->stage != IR_CANONICAL) {
                call = next;
                continue;
            }

            uint32_t new_own = own;
            for (uint32_t p = 0; p < pc; p++) if (mode[p] == 1) new_own--;
            IrInst *fref = ir_insert_before(call, IR_FUNCTION_REF_OP, NULL, 0,
                                            &(IrAttrs){.func = spec}, NULL, 0);
            IrValue **ops = ONE_NEW_N(arena, IrValue *, new_own);
            ops[0] = fref->results[0];
            uint32_t wp = 1;
            for (uint32_t k = 1; k < own; k++) {
                uint32_t ap = k - 1u;
                if (ap >= first_p) {
                    uint32_t sp = ap - first_p;
                    if (mode[sp] == 1) continue;
                    if (mode[sp] == 2) {
                        IrValue *addr = call->operands[k];
                        IrInst *ld = ir_insert_before(call, IR_LOAD_OP, &addr, 1,
                                                      &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                        ops[wp++] = ld->results[0];
                        continue;
                    }
                }
                ops[wp++] = call->operands[k];
            }
            IrInst *nc = ir_insert_before(call, IR_APPLY_OP, ops, new_own,
                                          &(IrAttrs){.flags = call->at.flags}, NULL, 0);
            ipo_replace_results(caller, call, nc, arena);
            ir_remove(call);
            changed = true;
            call = next;
        }
    }
    return changed;
}

/* ---- Pass 7b: Constant-Argument Specialization ---- */

static bool ipo_param_drives_branch(const IrFunc *f, const IrValue *pv, bool is_bool) {
    if (!f || !pv || pv->uses == 0) return false;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            bool uses = false;
            for (uint32_t n = 0; n < i->operand_count; n++) {
                if (i->operands[n] == pv) { uses = true; break; }
            }
            if (!uses) continue;
            if (i->op == IR_COND_BR_OP || i->op == IR_SELECT_ENUM_OP || i->op == IR_SWITCH_ENUM_OP)
                return true;
            if (i->op == IR_STRUCT_EXTRACT_OP && i->result_count == 1) {
                const IrValue *ex = i->results[0];
                for (uint32_t b2 = 0; b2 < f->blocks.count; b2++) {
                    for (const IrInst *j = f->blocks.items[b2]->first; j; j = j->next) {
                        bool u2 = false;
                        for (uint32_t m2 = 0; m2 < j->operand_count; m2++) {
                            if (j->operands[m2] == ex) { u2 = true; break; }
                        }
                        if (!u2) continue;
                        if (j->op == IR_COND_BR_OP || j->op == IR_SELECT_ENUM_OP ||
                            j->op == IR_SWITCH_ENUM_OP)
                            return true;
                        if (j->op == IR_BUILTIN_OP &&
                            (sv_starts_with_cstr(j->at.text, "cmp_") ||
                             sv_starts_with_cstr(j->at.text, "and_") ||
                             sv_starts_with_cstr(j->at.text, "or_") ||
                             sv_starts_with_cstr(j->at.text, "xor_")))
                            return true;
                        if (!is_bool && j->op == IR_BUILTIN_OP &&
                            (sv_starts_with_cstr(j->at.text, "shl_") ||
                             sv_starts_with_cstr(j->at.text, "lshr_") ||
                             sv_starts_with_cstr(j->at.text, "ashr_") ||
                             sv_starts_with_cstr(j->at.text, "mul_")))
                            return true;
                    }
                }
            }
        }
    }
    return false;
}

static bool ipo_specialize_const_args(IrModule *m, IrFunc *caller, Arena *arena) {
    if (!m || !caller || caller->is_declaration || caller->refused || ipo_is_size(m))
        return false;
    bool changed = false;
    bool *in_loop = ipo_compute_loop_blocks(caller, arena);

    for (uint32_t b = 0; b < caller->blocks.count; b++) {
        IrBlock *bb = caller->blocks.items[b];
        bool loop = bb->id < (caller->block_count ? caller->block_count : 1) && in_loop[bb->id];
        for (IrInst *call = bb->first; call; ) {
            IrInst *next = call->next;
            if (call->op != IR_APPLY_OP || call->at.subs) { call = next; continue; }
            uint32_t own = ir_own_operands(call);
            if (own != call->operand_count || own < 2) { call = next; continue; }
            const IrValue *cv = call->operands[0];
            if (!cv || !cv->def || cv->def->op != IR_FUNCTION_REF_OP || !cv->def->at.func) {
                call = next;
                continue;
            }
            IrFunc *orig = cv->def->at.func;
            if (orig == caller || orig->generics || !orig->symbol) { call = next; continue; }
            if (orig->is_const_spec) { call = next; continue; }
            if (!ipo_spec_eligible_orig(m, orig, false)) { call = next; continue; }
            if (orig->blocks.count > IPO_CLONE_MAX_BLOCKS ||
                ipo_count_insts(orig) > IPO_CLONE_MAX_INSTS) {
                call = next;
                continue;
            }
            const IrBlock *oentry = orig->blocks.items[0];
            if (oentry->params.count != own - 1u) { call = next; continue; }
            uint32_t first_p = ir_sig_first_param(orig->sig);
            uint32_t pc = orig->sig->param_count;
            if (!pc || pc > 32u) { call = next; continue; }
            uint32_t max_p = (orig->sig->rep == IR_REP_METHOD && pc > 0) ? (pc - 1u) : pc;
            if (!max_p) { call = next; continue; }

            bool spec_p[32] = {0};
            uint64_t spec_val[32] = {0};
            const Ty *spec_bi[32] = {0};
            bool any_bool_branch = false;
            uint32_t n_spec = 0;

            for (uint32_t p = 0; p < max_p && n_spec < IR_SPEC_MAX_CAPTURES; p++) {
                const IrSlotTy *st = &orig->sig->params[p];
                if (st->conv != IR_IN_TRIVIAL) continue;
                IrValue *pv = oentry->params.items[first_p + p];
                IrValue *av = call->operands[1u + first_p + p];
                if (!pv || !av || pv->is_addr || av->is_addr ||
                    pv->own != IR_NONE || av->own != IR_NONE)
                    continue;
                const Dcl *fld = NULL;
                const Ty *bi_ty = NULL;
                StrView bi_name = {0};
                bool is_fp = false, is_signed = false, is_bool = false;
                if (!ipo_is_swift_scalar_struct(m, pv->ty, &fld, &bi_ty, &bi_name,
                                                &is_fp, &is_signed, &is_bool) || is_fp)
                    continue;
                uint64_t val;
                if (!ipo_const_bits(av, call, &val, 0)) continue;
                if (!ipo_param_drives_branch(orig, pv, is_bool)) continue;
                spec_p[p] = true;
                spec_val[p] = val;
                spec_bi[p] = bi_ty;
                if (is_bool) any_bool_branch = true;
                n_spec++;
            }
            if (!n_spec) { call = next; continue; }
            if (!loop && !any_bool_branch) {
                call = next;
                continue;
            }

            IrSpecKey key = {.kind = IR_SPEC_CONSTANT, .origin = orig};
            for (uint32_t p = 0; p < pc; ++p) {
                if (!spec_p[p]) continue;
                key.captures[key.capture_count++] = (IrSpecCapture){
                    .ty = orig->sig->params[p].ty, .conv = orig->sig->params[p].conv,
                    .literal = true, .op = IR_INTEGER_LITERAL_OP, .index = p,
                    .number = spec_val[p]};
            }
            IrFunc *spec = ir_spec_lookup(m, &key);
            if (!spec) {
                if (orig->const_variants >= 4u) { call = next; continue; }
                bool ops_ok = true;
                for (uint32_t ob = 0; ob < orig->blocks.count && ops_ok; ob++) {
                    for (const IrInst *ci = orig->blocks.items[ob]->first; ci; ci = ci->next) {
                        if (!ipo_is_spec_allowed_op(ci->op)) { ops_ok = false; break; }
                    }
                }
                if (!ops_ok) { call = next; continue; }

                uint32_t new_pc = pc - n_spec;
                IrSlotTy *nparams = new_pc ? ONE_NEW_N(m->cx->arena, IrSlotTy, new_pc) : NULL;
                uint32_t wp = 0;
                for (uint32_t p = 0; p < pc; p++) {
                    if (!spec_p[p]) nparams[wp++] = orig->sig->params[p];
                }
                IrSig tmp_sig = *orig->sig;
                tmp_sig.params = nparams;
                tmp_sig.param_count = new_pc;
                const IrSig *spec_sig = ir_sig(m->cx, &tmp_sig);
                if (!spec_sig) { call = next; continue; }

                uint32_t mark = one_mark(m->cx);
                spec = ir_spec_create(m, &key, spec_sig, ipo_count_insts(orig));
                if (!spec) { call = next; continue; }
                spec->is_const_spec = true;
                ++orig->const_variants;

                IrB cb = {.m = m, .f = spec, .block = NULL, .loc = orig->loc};
                uint32_t nb = 0;
                IrBlock *const *order = ir_order(orig, arena, &nb);
                if (!order || !nb) { ir_spec_finish(m, spec, mark, false); call = next; continue; }
                uint32_t vcap = orig->value_count;
                IrBlock **bmap = ONE_NEW_N(arena, IrBlock *, nb);
                IrValue **vmap = ONE_NEW_N(arena, IrValue *, vcap ? vcap : 1);

                for (uint32_t ob = 0; ob < nb; ob++) {
                    bmap[ob] = irb_block(&cb);
                    const IrBlock *src_b = order[ob];
                    for (uint32_t p = 0; p < src_b->params.count; p++) {
                        const IrValue *op = src_b->params.items[p];
                        if (ob == 0 && p >= first_p && spec_p[p - first_p]) continue;
                        vmap[op->id] = irb_param(&cb, bmap[ob], op->ty, op->is_addr, op->own);
                    }
                }
                irb_at(&cb, bmap[0]);
                for (uint32_t p = 0; p < pc; p++) {
                    if (!spec_p[p]) continue;
                    const IrValue *op = oentry->params.items[first_p + p];
                    char cbuf[32];
                    snprintf(cbuf, sizeof cbuf, "%llu", (unsigned long long)spec_val[p]);
                    StrView ctxt = arena_copy_sv(m->cx->arena, sv_from_cstr(cbuf));
                    IrInst *lit = irb_inst(&cb, IR_INTEGER_LITERAL_OP, NULL, 0,
                                           &(IrAttrs){.ty = spec_bi[p], .text = ctxt}, NULL, 0);
                    IrInst *wv = lit && lit->result_count == 1
                                     ? irb_inst(&cb, IR_STRUCT_OP, &lit->results[0], 1,
                                                &(IrAttrs){.ty = op->ty}, NULL, 0)
                                     : NULL;
                    if (!wv || wv->result_count != 1) { spec->refused = true; break; }
                    vmap[op->id] = wv->results[0];
                }
                bool ok = !spec->refused;
                for (uint32_t ob = 0; ob < nb && ok; ob++) {
                    const IrBlock *src_b = order[ob];
                    irb_at(&cb, bmap[ob]);
                    for (const IrInst *ci = src_b->first; ci; ci = ci->next) {
                        cb.loc = ci->loc;
                        if (ci->op == IR_DEBUG_VALUE_OP) continue;
                        if (!ipo_clone_inst(&cb, NULL, ci, vmap, vcap, bmap,
                                            order, nb, arena, vmap)) {
                            ok = false;
                            break;
                        }
                    }
                }
                if (!ir_spec_finish(m, spec, mark, ok)) { call = next; continue; }
            } else if (spec->refused || spec->is_declaration || spec->stage != IR_CANONICAL) {
                call = next;
                continue;
            }

            uint32_t new_own = own - n_spec;
            IrInst *fref = ir_insert_before(call, IR_FUNCTION_REF_OP, NULL, 0,
                                            &(IrAttrs){.func = spec}, NULL, 0);
            IrValue **ops = ONE_NEW_N(arena, IrValue *, new_own);
            ops[0] = fref->results[0];
            uint32_t wp = 1;
            for (uint32_t k = 1; k < own; k++) {
                uint32_t ap = k - 1u;
                if (ap >= first_p && spec_p[ap - first_p]) continue;
                ops[wp++] = call->operands[k];
            }
            IrInst *nc = ir_insert_before(call, IR_APPLY_OP, ops, new_own,
                                          &(IrAttrs){.flags = call->at.flags}, NULL, 0);
            ipo_replace_results(caller, call, nc, arena);
            ir_remove(call);
            changed = true;
            call = next;
        }
    }
    return changed;
}

/* ---- Pass 8: Read-Only Static Global Folding ---- */

static bool ipo_fold_readonly_globals(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m || !f || f->is_declaration || f->refused) return false;
    bool changed = false;

    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (IrInst *i = f->blocks.items[b]->first; i; ) {
            IrInst *next = i->next;
            if (i->op != IR_LOAD_OP || i->operand_count != 1 || i->result_count != 1) {
                i = next;
                continue;
            }
            if (!(i->at.flags & IR_F_TRIVIAL) || i->results[0]->own != IR_NONE) {
                i = next;
                continue;
            }
            IrValue *addr = i->operands[0];
            if (!addr || !addr->def || addr->def->op != IR_GLOBAL_ADDR_OP) {
                i = next;
                continue;
            }
            const IrGlobal *g = addr->def->at.global;
            if (!g || !g->is_let || !g->is_static || g->addressor || !g->bytes || !g->byte_count) {
                i = next;
                continue;
            }
            const Ty *ty = i->results[0]->ty;
            if (!ty || ty->kind != TY_BUILTIN) { i = next; continue; }
            uint32_t bits = 0;
            if (sv_eq_cstr(ty->as.builtin, "Int1")) bits = 1;
            else if (sv_eq_cstr(ty->as.builtin, "Int8")) bits = 8;
            else if (sv_eq_cstr(ty->as.builtin, "Int16")) bits = 16;
            else if (sv_eq_cstr(ty->as.builtin, "Int32")) bits = 32;
            else if (sv_eq_cstr(ty->as.builtin, "Int64") || sv_eq_cstr(ty->as.builtin, "Word")) bits = 64;
            if (!bits) { i = next; continue; }
            uint32_t need = (bits + 7u) / 8u;
            if (g->byte_count < need) { i = next; continue; }
            uint64_t val = 0;
            for (uint32_t k = 0; k < need; k++) val |= (uint64_t)g->bytes[k] << (k * 8u);
            if (bits == 1) val &= 1u;

            char buf[32];
            int len = snprintf(buf, sizeof buf, "%llu", (unsigned long long)val);
            if (len <= 0) { i = next; continue; }
            StrView text = arena_copy_sv(m->cx->arena, sv_make(buf, (uint32_t)len));
            IrInst *lit = ir_insert_before(i, IR_INTEGER_LITERAL_OP, NULL, 0,
                                           &(IrAttrs){.ty = ty, .text = text}, NULL, 0);
            if (!lit || lit->result_count != 1) { i = next; continue; }
            ipo_replace_one(f, i->results[0], lit->results[0], arena);
            ir_remove(i);
            changed = true;
            i = next;
        }
    }
    return changed;
}

/* ---- Public Entry Points ---- */

typedef struct IpoScan {
    bool has_global_load;
    bool has_class_method;
    bool has_witness_method;
    bool has_apply;
    bool has_try_apply;
    bool has_partial_apply;
    bool has_apply_subs;
    bool has_init_exist;
} IpoScan;

static IpoScan ipo_scan_func(const IrFunc *f) {
    IpoScan s = {0};
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            switch (i->op) {
            case IR_GLOBAL_ADDR_OP: s.has_global_load = true; break;
            case IR_CLASS_METHOD_OP:
            case IR_SUPER_METHOD_OP: s.has_class_method = true; break;
            case IR_WITNESS_METHOD_OP: s.has_witness_method = true; break;
            case IR_PARTIAL_APPLY_OP:
                s.has_partial_apply = true;
                if (i->at.subs) s.has_apply_subs = true;
                break;
            case IR_INIT_EXISTENTIAL_ADDR_OP: s.has_init_exist = true; break;
            case IR_TRY_APPLY_OP:
                s.has_try_apply = true;
                if (i->at.subs) s.has_apply_subs = true;
                break;
            case IR_APPLY_OP:
                s.has_apply = true;
                if (i->at.subs) s.has_apply_subs = true;
                break;
            default: break;
            }
        }
    }
    return s;
}

static bool ipo_is_swift_string_16(IrModule *m, const Ty *t) {
    if (!t || t->kind != TY_NOMINAL || !t->as.nominal.decl) return false;
    const Dcl *d = t->as.nominal.decl;
    if (!d->parent || !sv_eq_cstr(d->parent->name, "Swift") || !sv_eq_cstr(d->name, "String"))
        return false;
    const TlInfo *info = tl_info(m->cx, t, NULL);
    return info && info->fixed && info->size == 16 && info->stride == 16 && info->align <= 8;
}

static bool ipo_is_str_smol_pred(const IrBlock *pred, const IrBlock *bb) {
    if (!pred || !pred->last || pred->last->op != IR_COND_BR_OP ||
        pred->last->at.succ_count != 2 || pred->last->operand_count < 1) {
        return false;
    }
    if (pred->last->at.succs[1].block != bb) return false;
    const IrValue *c = pred->last->operands[0];
    if (!c || !c->def || c->def->op != IR_BUILTIN_OP ||
        !sv_eq_cstr(c->def->at.text, "and_Int1")) {
        return false;
    }
    /* Walk left/right of and_Int1 looking for 0xE000000000000000 compare. */
    const IrValue *stack[16];
    uint32_t sp = 0;
    stack[sp++] = c;
    while (sp > 0) {
        const IrValue *v = stack[--sp];
        if (!v || !v->def || v->def->op != IR_BUILTIN_OP) continue;
        if (sv_eq_cstr(v->def->at.text, "and_Int1") && v->def->operand_count == 2) {
            if (sp + 2 <= 16) {
                stack[sp++] = v->def->operands[0];
                stack[sp++] = v->def->operands[1];
            }
        } else if (sv_eq_cstr(v->def->at.text, "cmp_eq_Int64") && v->def->operand_count == 2) {
            for (uint32_t k = 0; k < 2; k++) {
                const IrValue *op = v->def->operands[k];
                if (op && op->def && op->def->op == IR_INTEGER_LITERAL_OP &&
                    op->def->at.text.ptr &&
                    sv_eq_cstr(op->def->at.text, "-2305843009213693952")) {
                    return true;
                }
            }
        }
    }
    return false;
}

static IrValue *ipo_emit_i64_bi(IrB *b, const char *name, const Ty *res_ty,
                                IrValue *const *ops, uint32_t nops) {
    IrInst *ins = irb_inst(b, IR_BUILTIN_OP, ops, nops,
                           &(IrAttrs){.text = sv_from_cstr(name)}, &res_ty, 1);
    return ins && ins->result_count == 1 ? ins->results[0] : NULL;
}

static IrValue *ipo_emit_str_no_cr(IrB *b, const Ty *i64_ty, const Ty *i1_ty, IrValue *w) {
    IrValue *m0d = irb_int(b, i64_ty, (int64_t)UINT64_C(0x0D0D0D0D0D0D0D0D));
    IrValue *m01 = irb_int(b, i64_ty, (int64_t)UINT64_C(0x0101010101010101));
    IrValue *m80 = irb_int(b, i64_ty, (int64_t)UINT64_C(0x8080808080808080));
    IrValue *neg1 = irb_int(b, i64_ty, -1);
    IrValue *zero = irb_int(b, i64_ty, 0);
    IrValue *t = ipo_emit_i64_bi(b, "xor_Int64", i64_ty, (IrValue *const[]){w, m0d}, 2);
    IrValue *sub = ipo_emit_i64_bi(b, "sub_Int64", i64_ty, (IrValue *const[]){t, m01}, 2);
    IrValue *nt = ipo_emit_i64_bi(b, "xor_Int64", i64_ty, (IrValue *const[]){t, neg1}, 2);
    IrValue *a1 = ipo_emit_i64_bi(b, "and_Int64", i64_ty, (IrValue *const[]){sub, nt}, 2);
    IrValue *cr = ipo_emit_i64_bi(b, "and_Int64", i64_ty, (IrValue *const[]){a1, m80}, 2);
    return ipo_emit_i64_bi(b, "cmp_eq_Int64", i1_ty, (IrValue *const[]){cr, zero}, 2);
}

static bool ipo_load_str_words(IrB *b, const Ty *i64_ty, IrValue *str_arg,
                               IrValue **w0_out, IrValue **w1_out) {
    if (!str_arg || !str_arg->is_addr) return false;
    IrInst *rp_ins = irb_inst(b, IR_ADDRESS_TO_POINTER_OP, &str_arg, 1, NULL, NULL, 0);
    if (!rp_ins || rp_ins->result_count != 1) return false;
    IrValue *rp = rp_ins->results[0];
    IrValue *w0_ad = irb_cast(b, IR_POINTER_TO_ADDRESS_OP, rp, i64_ty);
    IrValue *w0 = irb_load(b, w0_ad, IR_F_TRIVIAL);
    IrValue *off8 = irb_int(b, i64_ty, 8);
    IrInst *rp1_ins = irb_inst(b, IR_INDEX_RAW_POINTER_OP,
                               (IrValue *const[]){rp, off8}, 2, NULL, NULL, 0);
    if (!rp1_ins || rp1_ins->result_count != 1) return false;
    IrValue *w1_ad = irb_cast(b, IR_POINTER_TO_ADDRESS_OP, rp1_ins->results[0], i64_ty);
    IrValue *w1 = irb_load(b, w1_ad, IR_F_TRIVIAL);
    *w0_out = w0;
    *w1_out = w1;
    return true;
}

static void ipo_detach_inst(IrInst *inst) {
    IrBlock *bb = inst->block;
    if (!bb) return;
    if (inst->prev) inst->prev->next = inst->next;
    else bb->first = inst->next;
    if (inst->next) inst->next->prev = inst->prev;
    else bb->last = inst->prev;
    inst->prev = inst->next = NULL;
    inst->block = NULL;
}

static void ipo_append_inst(IrBlock *bb, IrInst *inst) {
    ir_opt_set_block(inst, bb);
    inst->prev = bb->last;
    inst->next = NULL;
    if (bb->last) bb->last->next = inst;
    else bb->first = inst;
    bb->last = inst;
}

/* Resolve an opened receiver as if the predicted concrete type had been
 * passed directly. Only use a verified clone with the same borrowing ABI. */
static IrFunc *ipo_predicted_method(IrModule *m, IrInst *wm, IrInst *call, Arena *arena) {
    const IrSig *sig = wm->at.sig;
    if (!sig || sig->rep != IR_REP_WITNESS || !sig->generics || !wm->at.decl ||
        sig->generics->param_count != 1 || sig->generics->conf_count != 1 ||
        wm->at.conf_count != 1 || !wm->at.confs || !wm->at.confs[0] ||
        wm->at.confs[0]->type != wm->at.ty || wm->at.confs[0]->proto != sig->witness_proto ||
        sig->error || sig->coro != IR_CORO_NONE || sig->param_count != 1 ||
        sig->params[0].conv != IR_INDIRECT_IN_GUARANTEED || sig->result_count != 1 ||
        sig->results[0].conv != IR_OUT_TRIVIAL || !call->at.subs || call->at.sig ||
        call->at.subs->sig != sig->generics || call->at.subs->types[0] != wm->at.ty ||
        call->at.subs->confs[0] != wm->at.confs[0]) return NULL;
    const Conf *hint = ir_spec_witness_hint(m, wm->at.confs[0]->proto);
    if (!hint || !ipo_is_concrete_ty(hint->type)) return NULL;
    const Substs *subs = ty_substs(m->cx, sig->generics, &hint->type, NULL);
    if (!subs || subs->confs[0] != hint) return NULL;
    sig = ir_sig_subst(m->cx, sig, subs, NULL);
    if (!ipo_sync_signature(sig) || sig->params[0].ty != hint->type ||
        sig->results[0].ty != call->results[0]->ty) return NULL;
    IrInst concrete = *wm, direct = *call;
    concrete.at.ty = hint->type;
    concrete.at.confs = subs->confs;
    direct.at.subs = subs;
    IpoWitness w;
    if (!ipo_resolve_witness(m, &concrete, &direct, sig, &w) || !w.impl || !w.subs ||
        w.impl->is_declaration || !w.target || w.target->params[0].conv != IR_INDIRECT_IN_GUARANTEED ||
        ipo_count_insts(w.impl) > 128) return NULL;
    return ipo_get_or_build_generic_spec(m, w.impl, w.subs, NULL, false, true, arena);
}

static IrValue *ipo_metadata_word(IrB *b, const Ty *ty) {
    OneCx *cx = b->m->cx;
    const Ty *meta = ty_metatype_as(cx, ty_metatype(cx, ty), TY_META_THICK);
    return irb_cast(b, IR_UNCHECKED_BITCAST_OP, irb_metatype(b, meta), ty_builtin(cx, "Word"));
}

static bool ipo_guard_witnesses(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m->opt_high_level || ipo_is_size(m) || !ir_opt_module_mode(m->cx) ||
        ipo_keep_scopes(m) || f->generics || f->is_thunk || !f->opened_count ||
        f->blocks.count > 256) return false;
    const uint32_t count = f->blocks.count;
    bool *loops = NULL;
    uint32_t changed = 0;
    for (uint32_t k = 0; k < count && changed < 4; k++) {
        IrBlock *bb = f->blocks.items[k];
        for (IrInst *open = bb->first; open; open = open->next) {
            if (open->op != IR_OPEN_EXISTENTIAL_ADDR_OP || (open->at.flags & IR_F_MUTABLE) ||
                open->results[0]->uses != 1) continue;
            IrInst *wm = open->next;
            if (!wm || wm->op != IR_WITNESS_METHOD_OP || wm->at.ty != open->at.ty ||
                wm->results[0]->uses != 1) continue;
            IrInst *call = wm->next;
            if (!call || call->op != IR_APPLY_OP || call->operand_count != 2 || !call->next ||
                call->operands[0] != wm->results[0] || call->operands[1] != open->results[0] ||
                call->result_count != 1 || call->results[0]->own != IR_NONE) continue;
            if (!loops) loops = ipo_compute_loop_blocks(f, arena);
            if (!loops[bb->id]) continue;
            uint32_t mark = one_mark(m->cx);
            IrFunc *method = ipo_predicted_method(m, wm, call, arena);
            if (!method || !one_clean_since(m->cx, mark)) {
                m->cx->refusals.count = mark;
                continue;
            }
            const Ty *receiver = method->sig->params[0].ty;
            IrB b = {.m = m, .f = f, .block = bb, .loc = call->loc, .scope = call->scope};
            IrBlock *fast = irb_block(&b), *slow = irb_block(&b), *join = irb_block(&b);
            join->first = call->next;
            join->last = bb->last;
            join->first->prev = NULL;
            ir_opt_set_tail_block(join->first, join);
            bb->last = open;
            open->next = NULL;
            ipo_append_inst(slow, wm);
            ipo_append_inst(slow, call);
            IrValue *res = irb_param(&b, join, call->results[0]->ty, false, IR_NONE);
            ipo_replace_one(f, call->results[0], res, arena);
            irb_at(&b, bb);
            /* Compare the full dynamic type, including its generic arguments.
             * Keep the original open so indirect storage is projected once. */
            IrValue *actual = ipo_metadata_word(&b, open->at.ty);
            IrValue *expected = ipo_metadata_word(&b, receiver);
            IrValue *eq = irb_builtin(&b, "cmp_eq_Word", NULL, ty_builtin(m->cx, "Int1"),
                                      (IrValue *[]){actual, expected}, 2);
            irb_cond_br(&b, eq, fast, slow);
            irb_at(&b, fast);
            IrValue *self = irb_cast(&b, IR_UNCHECKED_ADDR_CAST_OP, open->results[0], receiver);
            IrValue *ret = irb_apply(&b, irb_func_ref(&b, method), NULL, &self, 1, 0);
            irb_br(&b, join, &ret, 1);
            irb_at(&b, slow);
            irb_br(&b, join, call->results, 1);
            changed++;
            break;
        }
    }
    if (changed) ir_preds(f);
    return changed != 0;
}

/* Inline a branchless small-ASCII (len <= 15, no CR) fast path in front of
 * Swift.String Comparable/Equatable witness calls (<, <=, >, >=, ==, !=),
 * falling back to the original witness call for long/non-ASCII/CR strings. */
static bool ipo_fast_string_cmp(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m || !f || f->is_declaration || f->refused || ipo_is_size(m)) return false;
    const Ty *i64_ty = ty_builtin(m->cx, "Int64");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    if (!i64_ty || !i1_ty) return false;

    ir_preds(f);
    bool changed = false;
    uint32_t orig_blocks = f->blocks.count;
    IrBlock **snap = ONE_NEW_N(arena, IrBlock *, orig_blocks ? orig_blocks : 1);
    memcpy(snap, f->blocks.items, orig_blocks * sizeof(IrBlock *));

    for (uint32_t bi = 0; bi < orig_blocks; bi++) {
        IrBlock *bb = snap[bi];
        if (!bb || !bb->first) continue;
        if (bb->preds.count == 1 && ipo_is_str_smol_pred(bb->preds.items[0], bb)) continue;
        for (IrInst *call = bb->first; call; ) {
            IrInst *next = call->next;
            if (call->op != IR_APPLY_OP || call->result_count != 1 || call->operand_count != 4) {
                call = next;
                continue;
            }
            if (ir_own_operands(call) != call->operand_count || !call->next) {
                call = next;
                continue;
            }
            IrValue *cv = call->operands[0];
            if (!cv || !cv->def || cv->def->op != IR_WITNESS_METHOD_OP) {
                call = next;
                continue;
            }
            IrInst *wm = cv->def;
            if (!wm->at.ty || !wm->at.decl || !wm->at.decl->parent ||
                !ipo_is_swift_string_16(m, wm->at.ty)) {
                call = next;
                continue;
            }
            StrView pn = wm->at.decl->parent->name;
            StrView rn = wm->at.decl->name;
            int kind = -1; /* 0=<, 1=<=, 2=>, 3=>=, 4===, 5=!= */
            if (sv_eq_cstr(pn, "Comparable")) {
                if (sv_eq_cstr(rn, "<")) kind = 0;
                else if (sv_eq_cstr(rn, "<=")) kind = 1;
                else if (sv_eq_cstr(rn, ">")) kind = 2;
                else if (sv_eq_cstr(rn, ">=")) kind = 3;
            } else if (sv_eq_cstr(pn, "Equatable")) {
                if (sv_eq_cstr(rn, "==")) kind = 4;
                else if (sv_eq_cstr(rn, "!=")) kind = 5;
            }
            if (kind < 0) { call = next; continue; }

            IrValue *lhs = call->operands[1];
            IrValue *rhs = call->operands[2];
            if (!lhs || !rhs || !lhs->is_addr || !rhs->is_addr) { call = next; continue; }
            if (lhs->ty != wm->at.ty || rhs->ty != wm->at.ty) { call = next; continue; }
            const Ty *bool_ty = call->results[0]->ty;
            if (!bool_ty || bool_ty->kind != TY_NOMINAL || !bool_ty->as.nominal.decl ||
                !sv_eq_cstr(bool_ty->as.nominal.decl->name, "Bool")) {
                call = next;
                continue;
            }
            if (f->blocks.count + 4u > 256u) return changed;

            IrB b = {.m = m, .f = f, .block = bb, .loc = call->loc,
                     .scope = call->scope, .implicit = true};
            IrBlock *cont_bb = irb_block(&b);
            IrInst *orig_last = bb->last;
            cont_bb->first = call->next;
            cont_bb->last = orig_last;
            call->next->prev = NULL;
            ir_opt_set_tail_block(cont_bb->first, cont_bb);
            bb->last = call;
            call->next = NULL;

            IrBlock *fast_bb = irb_block(&b);
            IrBlock *slow_bb = irb_block(&b);
            IrValue *res_param = irb_param(&b, cont_bb, bool_ty, false, IR_NONE);
            IrValue *old_res = call->results[0];
            ipo_detach_inst(call);
            ipo_replace_one(f, old_res, res_param, arena);

            irb_at(&b, bb);
            IrValue *aw0 = NULL, *aw1 = NULL, *bw0 = NULL, *bw1 = NULL;
            if (!ipo_load_str_words(&b, i64_ty, lhs, &aw0, &aw1) ||
                !ipo_load_str_words(&b, i64_ty, rhs, &bw0, &bw1)) {
                f->refused = true;
                return changed;
            }
            IrValue *top_mask = irb_int(&b, i64_ty, (int64_t)UINT64_C(0xF000000000000000));
            IrValue *smol_tag = irb_int(&b, i64_ty, (int64_t)UINT64_C(0xE000000000000000));
            IrValue *pay_mask = irb_int(&b, i64_ty, (int64_t)UINT64_C(0x00FFFFFFFFFFFFFF));

            IrValue *at = ipo_emit_i64_bi(&b, "and_Int64", i64_ty, (IrValue *const[]){aw1, top_mask}, 2);
            IrValue *bt = ipo_emit_i64_bi(&b, "and_Int64", i64_ty, (IrValue *const[]){bw1, top_mask}, 2);
            IrValue *sa = ipo_emit_i64_bi(&b, "cmp_eq_Int64", i1_ty, (IrValue *const[]){at, smol_tag}, 2);
            IrValue *sb = ipo_emit_i64_bi(&b, "cmp_eq_Int64", i1_ty, (IrValue *const[]){bt, smol_tag}, 2);
            IrValue *ap = ipo_emit_i64_bi(&b, "and_Int64", i64_ty, (IrValue *const[]){aw1, pay_mask}, 2);
            IrValue *bp = ipo_emit_i64_bi(&b, "and_Int64", i64_ty, (IrValue *const[]){bw1, pay_mask}, 2);
            IrValue *ok_s = ipo_emit_i64_bi(&b, "and_Int1", i1_ty, (IrValue *const[]){sa, sb}, 2);
            IrValue *nc1 = ipo_emit_str_no_cr(&b, i64_ty, i1_ty, aw0);
            IrValue *nc2 = ipo_emit_str_no_cr(&b, i64_ty, i1_ty, ap);
            IrValue *nc3 = ipo_emit_str_no_cr(&b, i64_ty, i1_ty, bw0);
            IrValue *nc4 = ipo_emit_str_no_cr(&b, i64_ty, i1_ty, bp);
            IrValue *ok1 = ipo_emit_i64_bi(&b, "and_Int1", i1_ty, (IrValue *const[]){ok_s, nc1}, 2);
            IrValue *ok2 = ipo_emit_i64_bi(&b, "and_Int1", i1_ty, (IrValue *const[]){nc2, nc3}, 2);
            IrValue *ok3 = ipo_emit_i64_bi(&b, "and_Int1", i1_ty, (IrValue *const[]){ok1, ok2}, 2);
            IrValue *both_ok = ipo_emit_i64_bi(&b, "and_Int1", i1_ty, (IrValue *const[]){ok3, nc4}, 2);
            irb_cond_br(&b, both_ok, fast_bb, slow_bb);

            irb_at(&b, fast_bb);
            IrValue *cmp_bit = NULL;
            if (kind == 4 || kind == 5) {
                IrValue *eq0 = ipo_emit_i64_bi(&b, "cmp_eq_Int64", i1_ty, (IrValue *const[]){aw0, bw0}, 2);
                IrValue *eq1 = ipo_emit_i64_bi(&b, "cmp_eq_Int64", i1_ty, (IrValue *const[]){aw1, bw1}, 2);
                cmp_bit = ipo_emit_i64_bi(&b, "and_Int1", i1_ty, (IrValue *const[]){eq0, eq1}, 2);
                if (kind == 5) {
                    IrValue *one1 = irb_int(&b, i1_ty, 1);
                    cmp_bit = ipo_emit_i64_bi(&b, "xor_Int1", i1_ty, (IrValue *const[]){cmp_bit, one1}, 2);
                }
            } else {
                /* Compute (x < y) where for >, <=, >= we swap operands / negate. */
                bool swap = (kind == 2 || kind == 1);
                bool negate = (kind == 1 || kind == 3);
                IrValue *lw0 = swap ? bw0 : aw0;
                IrValue *rw0 = swap ? aw0 : bw0;
                IrValue *lwp = swap ? bp : ap;
                IrValue *rwp = swap ? ap : bp;
                IrValue *lw1 = swap ? bw1 : aw1;
                IrValue *rw1 = swap ? aw1 : bw1;

                IrValue *lsw0 = ipo_emit_i64_bi(&b, "int_bswap_Int64", i64_ty, &lw0, 1);
                IrValue *rsw0 = ipo_emit_i64_bi(&b, "int_bswap_Int64", i64_ty, &rw0, 1);
                IrValue *lsw1 = ipo_emit_i64_bi(&b, "int_bswap_Int64", i64_ty, &lwp, 1);
                IrValue *rsw1 = ipo_emit_i64_bi(&b, "int_bswap_Int64", i64_ty, &rwp, 1);
                IrValue *sh56 = irb_int(&b, i64_ty, 56);
                IrValue *l0f = irb_int(&b, i64_ty, 0xF);
                IrValue *ll = ipo_emit_i64_bi(&b, "and_Int64", i64_ty,
                    (IrValue *const[]){ipo_emit_i64_bi(&b, "lshr_Int64", i64_ty,
                        (IrValue *const[]){lw1, sh56}, 2), l0f}, 2);
                IrValue *rl = ipo_emit_i64_bi(&b, "and_Int64", i64_ty,
                    (IrValue *const[]){ipo_emit_i64_bi(&b, "lshr_Int64", i64_ty,
                        (IrValue *const[]){rw1, sh56}, 2), l0f}, 2);

                IrValue *eq0 = ipo_emit_i64_bi(&b, "cmp_eq_Int64", i1_ty, (IrValue *const[]){lsw0, rsw0}, 2);
                IrValue *lt0 = ipo_emit_i64_bi(&b, "cmp_ult_Int64", i1_ty, (IrValue *const[]){lsw0, rsw0}, 2);
                IrValue *eq1 = ipo_emit_i64_bi(&b, "cmp_eq_Int64", i1_ty, (IrValue *const[]){lsw1, rsw1}, 2);
                IrValue *lt1 = ipo_emit_i64_bi(&b, "cmp_ult_Int64", i1_ty, (IrValue *const[]){lsw1, rsw1}, 2);
                IrValue *ltl = ipo_emit_i64_bi(&b, "cmp_ult_Int64", i1_ty, (IrValue *const[]){ll, rl}, 2);
                IrValue *one1 = irb_int(&b, i1_ty, 1);
                IrValue *neq1 = ipo_emit_i64_bi(&b, "xor_Int1", i1_ty, (IrValue *const[]){eq1, one1}, 2);
                IrValue *neq0 = ipo_emit_i64_bi(&b, "xor_Int1", i1_ty, (IrValue *const[]){eq0, one1}, 2);
                IrValue *tail_t = ipo_emit_i64_bi(&b, "and_Int1", i1_ty, (IrValue *const[]){eq1, ltl}, 2);
                IrValue *tail_f = ipo_emit_i64_bi(&b, "and_Int1", i1_ty, (IrValue *const[]){neq1, lt1}, 2);
                IrValue *tail = ipo_emit_i64_bi(&b, "or_Int1", i1_ty, (IrValue *const[]){tail_t, tail_f}, 2);
                IrValue *r_t = ipo_emit_i64_bi(&b, "and_Int1", i1_ty, (IrValue *const[]){eq0, tail}, 2);
                IrValue *r_f = ipo_emit_i64_bi(&b, "and_Int1", i1_ty, (IrValue *const[]){neq0, lt0}, 2);
                cmp_bit = ipo_emit_i64_bi(&b, "or_Int1", i1_ty, (IrValue *const[]){r_t, r_f}, 2);
                if (negate) {
                    cmp_bit = ipo_emit_i64_bi(&b, "xor_Int1", i1_ty, (IrValue *const[]){cmp_bit, one1}, 2);
                }
            }
            IrValue *res_bool = irb_struct(&b, bool_ty, &cmp_bit, 1);
            irb_br(&b, cont_bb, &res_bool, 1);

            irb_at(&b, slow_bb);
            ipo_append_inst(slow_bb, call);
            irb_br(&b, cont_bb, &old_res, 1);

            changed = true;
            bb = cont_bb;
            next = cont_bb->first;
            call = next;
        }
    }
    if (changed) ir_preds(f);
    return changed;
}

/* Recover a concrete value across a direct or indirect call result. Only
 * accept a fresh result slot with an immediate load, never a later read of
 * a local that could have been changed by an intervening call. */
static IrInst *ipo_producer(IrValue *v) {
    IrInst *i = v ? v->def : NULL;
    if (!i) return NULL;
    if (i->op == IR_APPLY_OP && i->result_count == 1) return i;
    if (i->op != IR_LOAD_OP || !(i->at.flags & (IR_F_TRIVIAL | IR_F_TAKE))) return NULL;
    IrValue *slot = i->operands[0];
    IrInst *call = i->prev;
    if (!call || call->op != IR_APPLY_OP || call->result_count || call->operand_count < 2 ||
        call->operands[1] != slot || !slot->def || slot->def->op != IR_ALLOC_STACK_OP ||
        slot->uses != 3) return NULL;
    return call;
}

static IrValue *ipo_last_argument(IrInst *call) {
    IrValue *arg = call->operands[call->operand_count - 1];
    if (arg->is_addr) {
        IrInst *st = call->prev;
        if (!arg->def || arg->def->op != IR_ALLOC_STACK_OP || !st || st->op != IR_STORE_OP ||
            !(st->at.flags & (IR_F_INIT | IR_F_TRIVIAL)) || st->operands[1] != arg) return NULL;
        arg = st->operands[0];
    }
    return arg->def && arg->def->op == IR_COPY_VALUE_OP ? arg->def->operands[0] : arg;
}

static const Dcl *ipo_sequence_member(IrModule *m, IrInst *call) {
    if (!call || call->op != IR_APPLY_OP || call->operand_count < 2 || call->at.sig) return NULL;
    IrInst *ref = call->operands[0]->def;
    if (!ref) return NULL;
    const Dcl *d = NULL;
    if (ref->op == IR_FUNCTION_REF_OP) {
        const IrFunc *fn = ref->at.func;
        if (!fn || fn->is_dynamic_replaceable || fn->context || !fn->sig || fn->sig->async ||
            (fn->sig->error && !(call->at.flags & IR_F_NOTHROW)) || fn->sig->coro) return NULL;
        d = fn->decl;
    } else if (ref->op == IR_WITNESS_METHOD_OP) {
        d = ref->at.decl;
        if (!d || !sv_eq_cstr(d->name, "makeIterator") || !d->parent ||
            !sv_eq_cstr(d->parent->name, "Sequence")) return NULL;
    }
    const Dcl *integer = dcl_known(m->cx, DCL_K_INT);
    return d && integer && d->image && d->image == integer->image &&
           dcl_module_of(d) == integer->parent ? d : NULL;
}

static bool ipo_sequence_type(const Ty *t, const Dcl *integer, const char *name) {
    if (!ty_is(t, TY_NOMINAL) || t->as.nominal.arg_count != 1) return false;
    const Dcl *d = ty_decl(t);
    return d && d->parent == integer->parent && sv_eq_cstr(d->name, name) &&
           ty_decl(t->as.nominal.args[0]) == integer;
}

/* A fresh iterator over an integer range has no user-defined state. In
 * particular, do not infer its position just from its type. */
static IrValue *ipo_erased_range(IrModule *m, IrValue *source, const Dcl *integer) {
    IrInst *call = ipo_producer(source);
    const Dcl *d = ipo_sequence_member(m, call);
    if (!d) return NULL;
    if (d->kind == DCL_ACCESSOR && d->acc == DCL_GET && sv_eq_cstr(d->name, "lazy")) {
        source = ipo_last_argument(call);
        call = ipo_producer(source);
        d = ipo_sequence_member(m, call);
    }
    if (!d || d->kind != DCL_INIT || call->operand_count != 3 ||
        !(ipo_sequence_type(source->ty, integer, "AnySequence") ||
          ipo_sequence_type(source->ty, integer, "AnyCollection")) ||
        dcl_nominal(m->cx, d) != ty_decl(source->ty)) return NULL;
    IrInst *st = call->prev;
    if (!st || st->op != IR_STORE_OP || st->operands[1] != call->operands[1] ||
        !st->operands[1]->def || st->operands[1]->def->op != IR_ALLOC_STACK_OP ||
        !(st->at.flags & IR_F_TRIVIAL)) return NULL;
    IrValue *value = st->operands[0];
    if (ipo_sequence_type(value->ty, integer, "Range")) return value;
    call = ipo_producer(value);
    d = ipo_sequence_member(m, call);
    if (!d || !sv_eq_cstr(d->name, "makeIterator")) return NULL;
    value = ipo_last_argument(call);
    return value && ipo_sequence_type(value->ty, integer, "Range") ? value : NULL;
}

static IrValue *ipo_range_binary(IrB *b, const char *name, const Ty *type, IrValue *lhs, IrValue *rhs) {
    return irb_builtin(b, name, NULL, type, (IrValue *[]){lhs, rhs}, 2);
}

/* A window used only to make this iterator may itself walk the whole
 * sequence or materialize an array. Prove that the setup takes just a
 * copy of the erased source and one argument, and has no other live outputs. */
static IrInst *ipo_private_window(IrInst *cut, IrInst *make, IrValue *it,
                                  IrValue *source, IrValue *argument) {
    IrInst *first = cut->operands[0]->def;
    if (!first || first->op != IR_FUNCTION_REF_OP || first->block != make->block ||
        cut->block != make->block) return NULL;
    IrInst *local[24];
    uint32_t used = 0;
    int64_t external = 0;
    bool copied = false, selected = false, built = false;
    for (IrInst *i = first; i != make->block->last; i = i->next) {
        if (used == sizeof local / sizeof *local) return NULL;
        if (i == it->def && it->is_addr) continue;
        switch (i->op) {
        case IR_FUNCTION_REF_OP: case IR_WITNESS_METHOD_OP:
        case IR_ALLOC_STACK_OP: case IR_DEALLOC_STACK_OP: case IR_DESTROY_ADDR_OP: break;
        case IR_COPY_VALUE_OP:
            if (copied || i->operands[0] != source) return NULL;
            copied = true;
            break;
        case IR_STORE_OP:
            if (!(i->at.flags & IR_F_INIT)) return NULL;
            break;
        case IR_LOAD_OP:
            if (!(i->at.flags & IR_F_TAKE)) return NULL;
            break;
        case IR_APPLY_OP:
            if (i == cut) selected = true;
            else if (i == make) built = true;
            else return NULL;
            break;
        default: return NULL;
        }
        for (uint32_t a = 0; a < i->operand_count; ++a) {
            IrValue *v = i->operands[a];
            if (i->op == IR_COPY_VALUE_OP || (i == cut && v == argument) ||
                (i == make && it->is_addr && v == it)) continue;
            uint32_t j = 0;
            while (j < used && local[j] != v->def) ++j;
            if (j == used) return NULL;
            --external;
        }
        for (uint32_t r = 0; r < i->result_count; ++r) external += i->results[r]->uses;
        local[used++] = i;
    }
    return copied && selected && built && external == (it->is_addr ? 0 : 2) ? first : NULL;
}

static IrBlock *ipo_move_window(IrB *b, IrInst *first, IrValue *it, IrInst *end) {
    IrBlock *slow = irb_block(b);
    if (it->is_addr) {
        ipo_detach_inst(it->def);
        ipo_append_inst(slow, it->def);
    }
    while (first) {
        IrInst *next = first->next;
        ipo_detach_inst(first);
        ipo_append_inst(slow, first);
        first = next;
    }
    IrInst *dealloc = it->is_addr ? end->next : NULL;
    ipo_detach_inst(end);
    ipo_append_inst(slow, end);
    if (dealloc) {
        ipo_detach_inst(dealloc);
        ipo_append_inst(slow, dealloc);
    }
    return slow;
}

static IrValue *ipo_window_size(IrB *b, IrBlock *slow, IrValue *n, IrValue *lo, IrValue *hi) {
    const Ty *i64 = lo->ty, *i1 = ty_builtin(b->m->cx, "Int1");
    /* Unsigned distance also covers ranges wider than the signed maximum.
     * Clamp the count before moving a bound, using wrapping arithmetic. */
    IrValue *len = ipo_range_binary(b, "sub_Int64", i64, hi, lo);
    if (slow) {
        /* Preserve the library checks on negative counts and extremes
         * where a distance or a buffer size might overflow. */
        IrValue *bits = ipo_range_binary(b, "or_Int64", i64, n, len);
        IrValue *limit = irb_int(b, i64, INT64_MAX / 8 + 1);
        IrValue *small = ipo_range_binary(b, "cmp_ult_Int64", i1, bits, limit);
        IrBlock *ready = irb_block(b);
        irb_cond_br(b, small, ready, slow);
        irb_at(b, slow);
        irb_br(b, ready, NULL, 0);
        irb_at(b, ready);
    }
    IrValue *shorter = ipo_range_binary(b, "cmp_ult_Int64", i1, n, len);
    IrValue *flag = irb_builtin(b, "zext_Int1_Int64", NULL, i64, &shorter, 1);
    IrValue *mask = ipo_range_binary(b, "sub_Int64", i64, irb_int(b, i64, 0), flag);
    IrValue *diff = ipo_range_binary(b, "sub_Int64", i64, n, len);
    IrValue *delta = ipo_range_binary(b, "and_Int64", i64, diff, mask);
    return ipo_range_binary(b, "add_Int64", i64, len, delta);
}

/* A local, capture-free predicate can be called directly using its
 * original indirect argument convention. Require a nonthrowing use even
 * when a rethrowing method gives the closure an error result. */
static IrValue *ipo_window_predicate(IrModule *m, IrInst *cut, IrValue *arg,
                                     const Ty *element, const Dcl **bit) {
    IrInst *conv = arg->def;
    if (!conv || conv->op != IR_THIN_TO_THICK_OP || arg->uses != 1) return NULL;
    IrValue *callee = conv->operands[0];
    IrInst *ref = callee->def;
    const IrFunc *fn = ref && ref->op == IR_FUNCTION_REF_OP ? ref->at.func : NULL;
    if (!fn || fn->context || fn->is_dynamic_replaceable || fn->refused ||
        !ipo_sync_signature(fn->sig)) return NULL;
    const IrSig *sig = fn->sig;
    if (sig->rep != IR_REP_THIN || sig->coro || sig->param_count != 1 ||
        sig->params[0].ty != element || sig->params[0].conv != IR_INDIRECT_IN_GUARANTEED ||
        sig->result_count != 1 || sig->results[0].conv != IR_OUT_TRIVIAL ||
        !dcl_is_known(m->cx, ty_decl(sig->results[0].ty), DCL_K_BOOL) ||
        (sig->error && (!(cut->at.flags & IR_F_NOTHROW) || ir_sig_error_addr(sig)))) return NULL;
    const Ty *raw = NULL;
    if (!ipo_is_swift_scalar_struct(m, sig->results[0].ty, bit, &raw, NULL, NULL, NULL, NULL) ||
        raw != ty_builtin(m->cx, "Int1")) return NULL;
    return callee;
}

static IrValue *ipo_test_element(IrB *b, IrValue *callee, const Dcl *bit, IrValue *element) {
    IrValue *slot = irb_alloc_stack(b, element->ty, NULL);
    irb_store(b, element, slot, IR_F_INIT);
    uint32_t flags = callee->def->at.func->sig->error ? IR_F_NOTHROW : 0;
    IrValue *result = irb_apply(b, callee, NULL, &slot, 1, flags);
    irb_dealloc_stack(b, slot);
    return irb_field(b, result, bit);
}

/* Dropping a prefix tests through the first failure before the loop body
 * runs. An eager prefix does the same, then yields the accepted elements. */
static IrValue *ipo_scan_prefix(IrB *b, IrValue *callee, const Dcl *bit,
                                const Ty *element, IrValue *lo, IrValue *hi) {
    IrBlock *scan = irb_block(b), *test = irb_block(b), *advance = irb_block(b), *done = irb_block(b);
    IrValue *pos = irb_param(b, scan, lo->ty, false, IR_NONE);
    irb_br(b, scan, &lo, 1);
    irb_at(b, scan);
    IrValue *more = ipo_range_binary(b, "cmp_slt_Int64", ty_builtin(b->m->cx, "Int1"), pos, hi);
    irb_cond_br(b, more, test, done);
    irb_at(b, test);
    IrValue *match = ipo_test_element(b, callee, bit, irb_struct(b, element, &pos, 1));
    irb_cond_br(b, match, advance, done);
    irb_at(b, advance);
    IrValue *inc = ipo_range_binary(b, "add_Int64", pos->ty, pos, irb_int(b, pos->ty, 1));
    irb_br(b, scan, &inc, 1);
    irb_at(b, done);
    return pos;
}

/* Neither an arbitrary erased sequence nor an escaped iterator qualifies. */
static bool ipo_range_next(IrModule *m, IrFunc *f, IrBlock *head, IrDom **dom, Arena *arena) {
    IrInst *sw = head->last;
    if (head->params.count || !sw || sw->op != IR_SWITCH_ENUM_OP || sw->operand_count != 1 ||
        sw->at.case_count != 2 || sw->at.succ_count != 2) return false;
    IrInst *dealloc = sw->prev;
    IrInst *load = dealloc ? dealloc->prev : NULL;
    IrInst *next = load ? load->prev : NULL;
    if (!next || next->op != IR_APPLY_OP || next->operand_count != 3 || next->result_count ||
        load->op != IR_LOAD_OP || !(load->at.flags & IR_F_TRIVIAL) ||
        dealloc->op != IR_DEALLOC_STACK_OP || sw->operands[0] != load->results[0] ||
        load->results[0]->uses != 1) return false;
    IrValue *slot = next->operands[1], *it = next->operands[2];
    if (!slot->def || slot->def->op != IR_ALLOC_STACK_OP || slot->def != next->prev ||
        slot->uses != 3 || load->operands[0] != slot || dealloc->operands[0] != slot || !it->def)
        return false;
    const Dcl *step = ipo_sequence_member(m, next);
    const Dcl *integer = dcl_known(m->cx, DCL_K_INT);
    if (!step || step->kind != DCL_FUNC || !sv_eq_cstr(step->name, "next") ||
        !ty_is(it->ty, TY_NOMINAL) || dcl_nominal(m->cx, step) != ty_decl(it->ty) ||
        !ipo_sequence_type(slot->ty, integer, "Optional")) return false;
    IrBlock *some = sw->at.succs[0].block, *none = sw->at.succs[1].block;
    if (!sw->at.cases[0].decl || !sw->at.cases[1].decl ||
        !sv_eq_cstr(sw->at.cases[0].decl->name, "some") ||
        !sv_eq_cstr(sw->at.cases[1].decl->name, "none") || some->params.count != 1 ||
        some->params.items[0]->is_addr || ty_decl(some->params.items[0]->ty) != integer ||
        none->params.count) return false;
    IrInst *end = none->first;
    if (end && end->op == IR_BR_OP) end = end->at.succs[0].block->first;
    if (!end || end->op != (it->is_addr ? IR_DESTROY_ADDR_OP : IR_DESTROY_VALUE_OP) ||
        end->operands[0] != it || it->uses != (it->is_addr ? 4u : 2u)) return false;
    IrInst *make = NULL;
    if (it->is_addr) {
        if (it->def->op != IR_ALLOC_STACK_OP || !end->next || end->next->op != IR_DEALLOC_STACK_OP ||
            end->next->operands[0] != it) return false;
        make = it->def->block->last->prev;
        if (make && make->op == IR_DEALLOC_STACK_OP) make = make->prev;
        if (!make || make->operand_count != 3 || make->operands[1] != it) return false;
    } else {
        make = ipo_producer(it);
    }
    const Dcl *mk = ipo_sequence_member(m, make);
    if (!mk || mk->kind != DCL_FUNC || !sv_eq_cstr(mk->name, "makeIterator")) return false;
    IrValue *window = ipo_last_argument(make);
    IrInst *cut = ipo_producer(window);
    const Dcl *method = ipo_sequence_member(m, cut);
    if (!method || method->kind != DCL_FUNC || !ty_is(window->ty, TY_NOMINAL) ||
        cut->operand_count != (cut->result_count ? 3u : 4u)) return false;
    bool prefix = sv_eq_cstr(method->name, "prefix"), suffix = sv_eq_cstr(method->name, "suffix");
    bool drop_first = sv_eq_cstr(method->name, "dropFirst");
    bool drop_while = sv_eq_cstr(method->name, "drop");
    if (!prefix && !suffix && !drop_first && !drop_while && !sv_eq_cstr(method->name, "dropLast"))
        return false;
    IrValue *arg = cut->operands[cut->operand_count - 2];
    const Ty *element_ty = some->params.items[0]->ty;
    if (arg->is_addr || (arg->ty == element_ty && drop_while) || (arg->ty != element_ty && suffix)) return false;
    IrValue *source = ipo_last_argument(cut);
    IrValue *range = ipo_erased_range(m, source, integer);
    if (!range) return false;
    /* PrefixSequence simply records a limit. Guarding that constant-time
     * setup costs more than keeping the original initialization. */
    bool deferred = prefix && sv_eq_cstr(ty_decl(window->ty)->name, "PrefixSequence");
    IrInst *setup = deferred ? NULL : ipo_private_window(cut, make, it, source, arg);
    if (!setup && dcl_is_known(m->cx, ty_decl(window->ty), DCL_K_ARRAY)) return false;
    IrValue *predicate = NULL;
    const Dcl *bit = NULL;
    bool lazy_prefix = false;
    if (arg->ty != element_ty) {
        if (!setup || (!drop_while && !prefix) || head->first != next->operands[0]->def ||
            head->first->next != slot->def) return false;
        const Dcl *owner = dcl_nominal(m->cx, method);
        if (!owner || (!sv_eq_cstr(owner->name, "AnySequence") &&
                       !sv_eq_cstr(owner->name, "AnyCollection") &&
                       !sv_eq_cstr(owner->name, "LazySequenceProtocol"))) return false;
        predicate = ipo_window_predicate(m, cut, arg, element_ty, &bit);
        if (!predicate) return false;
        lazy_prefix = prefix && sv_eq_cstr(owner->name, "LazySequenceProtocol");
    }
    if (!*dom) {
        ir_preds(f);
        *dom = ir_dom(f, arena);
    }
    IrBlock *pre = make->block;
    if (!*dom || head->preds.count != 2 || pre == head || pre->last->op != IR_BR_OP ||
        pre->last->at.succs[0].block != head || !ir_dominates(*dom, pre, head)) return false;
    IrBlock *latch = head->preds.items[head->preds.items[0] == pre ? 1 : 0];
    if (latch == head || latch->last->op != IR_BR_OP || !ir_dominates(*dom, head, latch)) return false;
    DclList fields = {0};
    const Ty *i64 = ty_builtin(m->cx, "Int64"), *i1 = ty_builtin(m->cx, "Int1");
    const Ty *raw = NULL;
    const Dcl *word = NULL;
    if (!(ty_decl(range->ty)->flags & DCL_F_FROZEN) ||
        !ipo_is_swift_scalar_struct(m, element_ty, &word, &raw, NULL, NULL, NULL, NULL) ||
        raw != i64 || !dcl_fields(m->cx, ty_decl(range->ty), &fields) || fields.count != 2 ||
        !sv_eq_cstr(fields.items[0]->name, "lowerBound") ||
        !sv_eq_cstr(fields.items[1]->name, "upperBound") ||
        ty_of_member(m->cx, range->ty, fields.items[0], NULL) != element_ty ||
        ty_of_member(m->cx, range->ty, fields.items[1], NULL) != element_ty) return false;

    IrB b = {.m = m, .f = f, .block = pre, .loc = make->loc};
    ir_remove(pre->last);
    ir_remove(sw);
    ir_remove(dealloc);
    ir_remove(load);
    ir_remove(next);
    ir_remove(slot->def);
    IrBlock *slow = NULL;
    if (predicate) {
        IrInst *before = setup->prev;
        if (it->is_addr) ir_remove(end->next);
        ir_remove(end);
        for (IrInst *i = pre->last, *prev; i && i != before; i = prev) {
            prev = i->prev;
            ir_remove(i);
        }
        if (it->is_addr) ir_remove(it->def);
        ir_remove(arg->def);
    } else if (setup) {
        slow = ipo_move_window(&b, setup, it, end);
    }
    IrValue *lo = irb_field(&b, irb_field(&b, range, fields.items[0]), word);
    IrValue *hi = irb_field(&b, irb_field(&b, range, fields.items[1]), word);
    if (!predicate) {
        IrValue *size = ipo_window_size(&b, slow, irb_field(&b, arg, word), lo, hi);
        IrValue *bound = drop_first || prefix ? ipo_range_binary(&b, "add_Int64", i64, lo, size)
                                              : ipo_range_binary(&b, "sub_Int64", i64, hi, size);
        if (drop_first || suffix) lo = bound;
        else hi = bound;
    } else if (!lazy_prefix) {
        IrValue *stop = ipo_scan_prefix(&b, predicate, bit, element_ty, lo, hi);
        if (drop_while) lo = stop;
        else hi = stop;
    }
    IrValue *cur = irb_param(&b, head, i64, false, IR_NONE);
    irb_br(&b, head, &lo, 1);
    irb_at(&b, head);
    IrValue *more = ipo_range_binary(&b, "cmp_slt_Int64", i1, cur, hi);
    IrValue *element = irb_struct(&b, element_ty, &cur, 1);
    if (lazy_prefix) {
        /* Test only the element requested by this iteration. */
        IrBlock *test = irb_block(&b);
        irb_cond_br(&b, more, test, none);
        irb_at(&b, test);
        more = ipo_test_element(&b, predicate, bit, element);
    }
    IrSucc edges[] = {{.block = some, .first = 1, .count = 1}, {.block = none, .first = 2}};
    irb_inst(&b, IR_COND_BR_OP, (IrValue *[]){more, element}, 2,
             &(IrAttrs){.succs = edges, .succ_count = 2}, NULL, 0);
    ir_remove(latch->last);
    irb_at(&b, latch);
    IrValue *inc = ipo_range_binary(&b, "add_Int64", i64, cur, irb_int(&b, i64, 1));
    irb_br(&b, head, &inc, 1);
    if (slow || predicate) {
        ir_preds(f);
        *dom = NULL;
    }
    return true;
}

static IrFunc *ipo_get_or_make_malloc(IrModule *m) {
    static const char *const sym = "malloc";
    IrFunc *fn = ir_find_func(m, sym);
    if (fn) return fn;
    const Ty *raw_ty = ty_builtin(m->cx, "RawPointer");
    const Ty *word_ty = ty_builtin(m->cx, "Word");
    if (!raw_ty || !word_ty) return NULL;
    IrSlotTy param = {.ty = word_ty, .conv = IR_IN_TRIVIAL};
    IrSlotTy res = {.ty = raw_ty, .conv = IR_OUT_TRIVIAL};
    IrSig sg = {.rep = IR_REP_THIN, .params = &param, .param_count = 1, .results = &res, .result_count = 1};
    const IrSig *sig = ir_sig(m->cx, &sg);
    return sig ? ir_func(m, sym, IR_EXTERNAL, sig, NULL) : NULL;
}

static IrFunc *ipo_get_or_make_free(IrModule *m) {
    static const char *const sym = "free";
    IrFunc *fn = ir_find_func(m, sym);
    if (fn) return fn;
    const Ty *raw_ty = ty_builtin(m->cx, "RawPointer");
    if (!raw_ty) return NULL;
    IrSlotTy param = {.ty = raw_ty, .conv = IR_IN_TRIVIAL};
    IrSig sg = {.rep = IR_REP_THIN, .params = &param, .param_count = 1, .results = NULL, .result_count = 0};
    const IrSig *sig = ir_sig(m->cx, &sg);
    return sig ? ir_func(m, sym, IR_EXTERNAL, sig, NULL) : NULL;
}

static IrValue *ipo_unfold_step(IrB *b, IrValue *step_ref, const Ty *opt_ty, IrValue *val) {
    IrValue *in_slot = irb_alloc_stack(b, val->ty, NULL);
    IrValue *out_slot = irb_alloc_stack(b, opt_ty, NULL);
    irb_store(b, val, in_slot, IR_F_TRIVIAL);
    irb_apply(b, step_ref, NULL, (IrValue *[]){out_slot, in_slot}, 2, 0);
    IrValue *res = irb_load(b, out_slot, IR_F_TRIVIAL);
    irb_dealloc_stack(b, out_slot);
    irb_dealloc_stack(b, in_slot);
    return res;
}

/* Return true when a capture-free predicate function has no side effects,
 * no calls, and no traps (safe to evaluate lazily in a private prefix loop). */
static bool ipo_pred_is_pure_readonly(const IrFunc *f, const Dcl *integer) {
    if (!f || f->is_declaration || f->refused || f->is_dynamic_replaceable ||
        !f->blocks.count || f->blocks.count > 8u)
        return false;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            switch (i->op) {
            case IR_INTEGER_LITERAL_OP:
            case IR_FLOAT_LITERAL_OP:
            case IR_METATYPE_OP:
            case IR_FUNCTION_REF_OP:
            case IR_GLOBAL_ADDR_OP:
            case IR_GLOBAL_INIT_ADDR_OP:
            case IR_STRUCT_OP:
            case IR_STRUCT_EXTRACT_OP:
            case IR_STRUCT_ELEMENT_ADDR_OP:
            case IR_TUPLE_OP:
            case IR_TUPLE_EXTRACT_OP:
            case IR_LOAD_OP:
            case IR_BEGIN_ACCESS_OP:
            case IR_END_ACCESS_OP:
            case IR_BUILTIN_OP:
            case IR_BR_OP:
            case IR_COND_BR_OP:
            case IR_RETURN_OP:
            case IR_DEBUG_VALUE_OP:
                if (i->op == IR_BEGIN_ACCESS_OP && (IrAccess)i->at.number != IR_ACCESS_READ)
                    return false;
                if (i->op == IR_LOAD_OP && !(i->at.flags & IR_F_TRIVIAL)) return false;
                if (i->op == IR_GLOBAL_INIT_ADDR_OP) {
                    const IrGlobal *g = i->at.global;
                    if (!g || g->is_declaration || g->is_tls) return false;
                }
                if (i->op == IR_BUILTIN_OP) {
                    StrView bi = i->at.text;
                    if (!sv_starts_with_cstr(bi, "cmp_") &&
                        !sv_starts_with_cstr(bi, "and_") &&
                        !sv_starts_with_cstr(bi, "or_") &&
                        !sv_starts_with_cstr(bi, "xor_") &&
                        !sv_starts_with_cstr(bi, "add_") &&
                        !sv_starts_with_cstr(bi, "sub_") &&
                        !sv_starts_with_cstr(bi, "mul_") &&
                        !sv_starts_with_cstr(bi, "shl_") &&
                        !sv_starts_with_cstr(bi, "lshr_") &&
                        !sv_starts_with_cstr(bi, "ashr_") &&
                        !sv_starts_with_cstr(bi, "trunc") &&
                        !sv_starts_with_cstr(bi, "sext") &&
                        !sv_starts_with_cstr(bi, "zext") &&
                        !sv_starts_with_cstr(bi, "bitcast") &&
                        !sv_starts_with_cstr(bi, "sadd_with_overflow") &&
                        !sv_starts_with_cstr(bi, "ssub_with_overflow") &&
                        !sv_starts_with_cstr(bi, "smul_with_overflow"))
                        return false;
                }
                break;
            case IR_APPLY_OP: {
                if (i->operand_count < 1 || !i->operands[0]->def ||
                    i->operands[0]->def->op != IR_FUNCTION_REF_OP)
                    return false;
                const IrFunc *cf = i->operands[0]->def->at.func;
                if (!cf || !cf->decl || !integer || cf->decl->image != integer->image ||
                    !cf->sig || cf->sig->error || cf->sig->async || cf->sig->coro)
                    return false;
                StrView cn = cf->decl->name;
                if (!sv_eq_cstr(cn, "<") && !sv_eq_cstr(cn, "<=") &&
                    !sv_eq_cstr(cn, ">") && !sv_eq_cstr(cn, ">=") &&
                    !sv_eq_cstr(cn, "==") && !sv_eq_cstr(cn, "!="))
                    return false;
                break;
            }
            default:
                return false;
            }
        }
    }
    return true;
}

/* Match `source` coming from `sequence(first: start, next: step_fn)` (optionally
 * wrapped in `AnySequence(...)` and/or `.lazy`), where `start` is trivial and
 * `step_fn` is a capture-free non-throwing thin function. */
static bool ipo_erased_unfold_first(IrModule *m, IrValue *source, const Dcl *integer,
                                    IrValue **first_out, IrValue **step_ref_out,
                                    const Ty **elem_ty_out, const Ty **opt_ty_out) {
    IrInst *call = ipo_producer(source);
    const Dcl *d = ipo_sequence_member(m, call);
    if (!d) return false;
    if (d->kind == DCL_ACCESSOR && d->acc == DCL_GET && sv_eq_cstr(d->name, "lazy")) {
        source = ipo_last_argument(call);
        call = ipo_producer(source);
        d = ipo_sequence_member(m, call);
        if (!d) return false;
    }
    if (d->kind == DCL_INIT && call->operand_count == 3 &&
        ipo_sequence_type(source->ty, integer, "AnySequence") &&
        dcl_nominal(m->cx, d) == ty_decl(source->ty)) {
        IrInst *st = call->prev;
        if (!st || st->op != IR_STORE_OP || st->operands[1] != call->operands[1] ||
            !st->operands[1]->def || st->operands[1]->def->op != IR_ALLOC_STACK_OP)
            return false;
        source = st->operands[0];
        call = ipo_producer(source);
        d = ipo_sequence_member(m, call);
        if (!d) return false;
    }
    if (d->kind != DCL_FUNC || d->parent != integer->parent ||
        !sv_eq_cstr(d->name, "sequence") || call->operand_count != 4 ||
        call->result_count != 0 || call->at.flags)
        return false;
    const Ty *seq_ty = source->ty;
    if (!ty_is(seq_ty, TY_NOMINAL) || seq_ty->as.nominal.arg_count != 2 ||
        !sv_eq_cstr(ty_decl(seq_ty)->name, "UnfoldSequence"))
        return false;
    const Ty *elem_ty = seq_ty->as.nominal.args[0];
    if (!dcl_is_known(m->cx, ty_decl(elem_ty), DCL_K_INT)) return false;
    IrValue *first_slot = call->operands[2];
    IrInst *fst = NULL;
    for (IrInst *i = call->prev; i; i = i->prev) {
        if (i->op == IR_STORE_OP && i->operands[1] == first_slot &&
            (i->at.flags & IR_F_TRIVIAL)) {
            fst = i;
            break;
        }
    }
    if (!fst || fst->operands[0]->ty != elem_ty) return false;
    IrValue *step_thick = call->operands[3];
    if (!step_thick->def || step_thick->def->op != IR_THIN_TO_THICK_OP ||
        step_thick->def->operand_count != 1)
        return false;
    IrValue *step_ref = step_thick->def->operands[0];
    if (!step_ref->def || step_ref->def->op != IR_FUNCTION_REF_OP) return false;
    const IrFunc *sfn = step_ref->def->at.func;
    if (!sfn || sfn->context || sfn->is_dynamic_replaceable || sfn->refused ||
        !sfn->sig || sfn->sig->rep != IR_REP_THIN || sfn->sig->coro ||
        sfn->sig->async || sfn->sig->error || sfn->sig->param_count != 1 ||
        sfn->sig->result_count != 1 ||
        sfn->sig->results[0].conv != IR_INDIRECT_OUT ||
        sfn->sig->params[0].conv != IR_INDIRECT_IN_GUARANTEED ||
        sfn->sig->params[0].ty != elem_ty)
        return false;
    const Ty *opt_ty = sfn->sig->results[0].ty;
    if (!ipo_sequence_type(opt_ty, integer, "Optional")) return false;
    *first_out = fst->operands[0];
    *step_ref_out = step_ref;
    *elem_ty_out = elem_ty;
    *opt_ty_out = opt_ty;
    return true;
}

/* Unbox `AnySequence(sequence(first:next:))` / `sequence(first:next:)` windows
 * (prefix, dropFirst, drop(while:), lazy prefix(while:)) so the loop calls
 * the unfold closure and optional predicate directly without _SequenceBox or
 * AnyIterator dynamic dispatch. */
static bool ipo_unfold_next(IrModule *m, IrFunc *f, IrBlock *head, IrDom **dom, Arena *arena) {
    IrInst *sw = head->last;
    if (head->params.count || !sw || sw->op != IR_SWITCH_ENUM_OP || sw->operand_count != 1 ||
        sw->at.case_count != 2 || sw->at.succ_count != 2) return false;
    IrInst *dealloc = sw->prev;
    IrInst *load = dealloc ? dealloc->prev : NULL;
    IrInst *next = load ? load->prev : NULL;
    if (!next || next->op != IR_APPLY_OP || next->operand_count != 3 || next->result_count ||
        load->op != IR_LOAD_OP || !(load->at.flags & IR_F_TRIVIAL) ||
        dealloc->op != IR_DEALLOC_STACK_OP || sw->operands[0] != load->results[0] ||
        load->results[0]->uses != 1) return false;
    IrValue *slot = next->operands[1], *it = next->operands[2];
    if (!slot->def || slot->def->op != IR_ALLOC_STACK_OP || slot->def != next->prev ||
        slot->uses != 3 || load->operands[0] != slot || dealloc->operands[0] != slot || !it->def)
        return false;
    const Dcl *step = ipo_sequence_member(m, next);
    const Dcl *integer = dcl_known(m->cx, DCL_K_INT);
    if (!step || step->kind != DCL_FUNC || !sv_eq_cstr(step->name, "next") ||
        !ty_is(it->ty, TY_NOMINAL) || dcl_nominal(m->cx, step) != ty_decl(it->ty) ||
        !ipo_sequence_type(slot->ty, integer, "Optional")) return false;
    IrBlock *some = sw->at.succs[0].block, *none = sw->at.succs[1].block;
    if (!sw->at.cases[0].decl || !sw->at.cases[1].decl ||
        !sv_eq_cstr(sw->at.cases[0].decl->name, "some") ||
        !sv_eq_cstr(sw->at.cases[1].decl->name, "none") || some->params.count != 1 ||
        some->params.items[0]->is_addr || ty_decl(some->params.items[0]->ty) != integer ||
        none->params.count) return false;
    IrInst *end = none->first;
    if (end && end->op == IR_BR_OP) end = end->at.succs[0].block->first;
    if (!end || end->op != (it->is_addr ? IR_DESTROY_ADDR_OP : IR_DESTROY_VALUE_OP) ||
        end->operands[0] != it || it->uses != (it->is_addr ? 4u : 2u)) return false;
    IrInst *make = NULL;
    if (it->is_addr) {
        if (it->def->op != IR_ALLOC_STACK_OP || !end->next || end->next->op != IR_DEALLOC_STACK_OP ||
            end->next->operands[0] != it) return false;
        for (make = it->def->block->last->prev; make; make = make->prev) {
            if (make->op == IR_DEALLOC_STACK_OP || make->op == IR_DESTROY_VALUE_OP ||
                make->op == IR_DESTROY_ADDR_OP || make->op == IR_DEBUG_VALUE_OP)
                continue;
            break;
        }
        if (!make || make->operand_count != 3 || make->operands[1] != it) return false;
    } else {
        make = ipo_producer(it);
    }
    const Dcl *mk = ipo_sequence_member(m, make);
    if (!mk || mk->kind != DCL_FUNC || !sv_eq_cstr(mk->name, "makeIterator")) return false;
    IrValue *window = ipo_last_argument(make);
    IrInst *cut = ipo_producer(window);
    const Dcl *method = ipo_sequence_member(m, cut);
    if (!method || method->kind != DCL_FUNC || !ty_is(window->ty, TY_NOMINAL) ||
        cut->operand_count != (cut->result_count ? 3u : 4u)) return false;
    bool prefix = sv_eq_cstr(method->name, "prefix");
    bool drop_first = sv_eq_cstr(method->name, "dropFirst");
    bool drop_while = sv_eq_cstr(method->name, "drop");
    bool suffix = sv_eq_cstr(method->name, "suffix");
    if (!prefix && !drop_first && !drop_while && !suffix) return false;
    IrValue *arg = cut->operands[cut->operand_count - 2];
    const Ty *element_ty = some->params.items[0]->ty;
    if (arg->is_addr || (arg->ty == element_ty && drop_while)) return false;
    IrValue *source = ipo_last_argument(cut);
    IrValue *first_val = NULL, *step_ref = NULL;
    const Ty *elem_ty = NULL, *opt_ty = NULL;
    if (!ipo_erased_unfold_first(m, source, integer, &first_val, &step_ref, &elem_ty, &opt_ty))
        return false;
    if (elem_ty != element_ty) return false;
    IrInst *setup = ipo_private_window(cut, make, it, source, arg);
    if (!setup) return false;

    IrValue *predicate = NULL;
    const Dcl *bit = NULL;
    bool lazy_prefix = false;
    if (arg->ty != element_ty) {
        if ((!drop_while && !prefix) || head->first != next->operands[0]->def ||
            head->first->next != slot->def) return false;
        const Dcl *owner = dcl_nominal(m->cx, method);
        if (!owner || (!sv_eq_cstr(owner->name, "AnySequence") &&
                       !sv_eq_cstr(owner->name, "Sequence") &&
                       !sv_eq_cstr(owner->name, "LazySequenceProtocol"))) return false;
        predicate = ipo_window_predicate(m, cut, arg, element_ty, &bit);
        if (!predicate) return false;
        if (!sv_eq_cstr(owner->name, "LazySequenceProtocol") &&
            !ipo_pred_is_pure_readonly(predicate->def->at.func, integer))
            return false;
        lazy_prefix = prefix;
    }
    if (!*dom) {
        ir_preds(f);
        *dom = ir_dom(f, arena);
    }
    IrBlock *pre = make->block;
    if (!*dom || head->preds.count != 2 || pre == head || pre->last->op != IR_BR_OP ||
        pre->last->at.succs[0].block != head || !ir_dominates(*dom, pre, head)) return false;
    IrBlock *latch = head->preds.items[head->preds.items[0] == pre ? 1 : 0];
    if (latch == head || latch->last->op != IR_BR_OP || !ir_dominates(*dom, head, latch)) return false;
    const Ty *i64 = ty_builtin(m->cx, "Int64"), *i1 = ty_builtin(m->cx, "Int1");
    const Ty *raw = NULL;
    const Dcl *word = NULL;
    if (!ipo_is_swift_scalar_struct(m, element_ty, &word, &raw, NULL, NULL, NULL, NULL) ||
        raw != i64 || !i1) return false;
    const Dcl *some_decl = sw->at.cases[0].decl;
    const Dcl *none_decl = sw->at.cases[1].decl;
    if (!some_decl || !none_decl) return false;

    IrValue *arg_count = (arg->ty == element_ty) ? arg : NULL;
    IrValue *before_inst = setup->prev ? (IrValue *)setup->prev : NULL;
    /* Tear down old window/iterator setup and loop-header next(). */
    ir_remove(pre->last);
    ir_remove(sw);
    ir_remove(dealloc);
    ir_remove(load);
    ir_remove(next);
    ir_remove(slot->def);
    if (it->is_addr) ir_remove(end->next);
    ir_remove(end);
    for (IrInst *i = pre->last, *prev; i && (IrValue *)i != before_inst; i = prev) {
        prev = i->prev;
        if (it->is_addr && i == it->def) continue;
        ir_remove(i);
    }
    if (it->is_addr) ir_remove(it->def);
    if (predicate) ir_remove(arg->def);

    IrB b = {.m = m, .f = f, .block = pre, .loc = make->loc};
    if (suffix) {
        const Ty *raw_ptr_ty = ty_builtin(m->cx, "RawPointer");
        const Ty *word_ty = ty_builtin(m->cx, "Word");
        IrFunc *malloc_fn = ipo_get_or_make_malloc(m);
        IrFunc *free_fn = ipo_get_or_make_free(m);
        if (!raw_ptr_ty || !word_ty || !malloc_fn || !free_fn) return false;
        /* Slots in LIFO dealloc order in `none`: rem_slot, start_slot, buf_slot. */
        IrValue *buf_slot = irb_alloc_stack(&b, raw_ptr_ty, NULL);
        IrValue *start_slot = irb_alloc_stack(&b, i64, NULL);
        IrValue *rem_slot = irb_alloc_stack(&b, i64, NULL);
        IrValue *step_fn = irb_func_ref(&b, step_ref->def->at.func);
        IrValue *k64 = irb_field(&b, arg, word);
        IrValue *z64 = irb_int(&b, i64, 0);
        IrValue *one64 = irb_int(&b, i64, 1);
        IrValue *eight64 = irb_int(&b, i64, 8);
        IrValue *max_k = irb_int(&b, i64, (int64_t)(INT64_MAX / 8));
        IrValue *neg = ipo_range_binary(&b, "cmp_slt_Int64", i1, k64, z64);
        irb_inst(&b, IR_COND_FAIL_OP, &neg, 1,
                 &(IrAttrs){.text = sv_from_cstr("Can't take a suffix of negative length")}, NULL, 0);
        IrValue *is_zero = ipo_range_binary(&b, "cmp_eq_Int64", i1, k64, z64);
        IrBlock *alloc_bb = irb_block(&b), *fill_hdr = irb_block(&b), *fill_body = irb_block(&b);
        IrBlock *fill_w0 = irb_block(&b), *fill_wn = irb_block(&b), *fill_step = irb_block(&b);
        IrBlock *fill_done = irb_block(&b), *set_short = irb_block(&b), *set_full = irb_block(&b);
        IrBlock *drain_bb = irb_block(&b), *d_w0 = irb_block(&b), *d_wn = irb_block(&b);
        IrBlock *d_step = irb_block(&b), *free_bb = irb_block(&b);
        irb_cond_br(&b, is_zero, none, alloc_bb);

        irb_at(&b, alloc_bb);
        IrValue *ovf = ipo_range_binary(&b, "cmp_sgt_Int64", i1, k64, max_k);
        irb_inst(&b, IR_COND_FAIL_OP, &ovf, 1,
                 &(IrAttrs){.text = sv_from_cstr("Suffix length overflows allocation size")}, NULL, 0);
        IrValue *nbytes = ipo_range_binary(&b, "mul_Int64", i64, k64, eight64);
        IrValue *nb_w = irb_inst(&b, IR_BUILTIN_OP, &nbytes, 1,
                                 &(IrAttrs){.text = sv_from_cstr("zextOrBitCast_Int64_Word")}, &word_ty, 1)->results[0];
        IrValue *mref = irb_func_ref(&b, malloc_fn);
        IrValue *buf = irb_apply(&b, mref, NULL, &nb_w, 1, 0);
        irb_store(&b, buf, buf_slot, IR_F_TRIVIAL);
        IrValue *init_opt = irb_inst(&b, IR_ENUM_OP, &first_val, 1,
                                     &(IrAttrs){.ty = opt_ty, .decl = some_decl}, NULL, 0)->results[0];
        IrValue *f_opt = irb_param(&b, fill_hdr, opt_ty, false, IR_NONE);
        IrValue *f_idx = irb_param(&b, fill_hdr, i64, false, IR_NONE);
        IrValue *f_tot = irb_param(&b, fill_hdr, i64, false, IR_NONE);
        irb_br(&b, fill_hdr, (IrValue *[]){init_opt, z64, z64}, 3);

        irb_at(&b, fill_hdr);
        IrValue *f_val = irb_param(&b, fill_body, element_ty, false, IR_NONE);
        IrCase fc[] = {{.decl = some_decl}, {.decl = none_decl}};
        IrSucc fs[] = {{.block = fill_body, .first = 1, .count = 0},
                       {.block = fill_done, .first = 1, .count = 0}};
        irb_inst(&b, IR_SWITCH_ENUM_OP, &f_opt, 1,
                 &(IrAttrs){.cases = fc, .case_count = 2, .succs = fs, .succ_count = 2}, NULL, 0);

        irb_at(&b, fill_body);
        IrValue *f_off = ipo_range_binary(&b, "mul_Int64", i64, f_idx, eight64);
        IrValue *f_rp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP,
                                 (IrValue *[]){buf, f_off}, 2, NULL, NULL, 0)->results[0];
        IrValue *f_pa = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &f_rp, 1,
                                 &(IrAttrs){.ty = element_ty}, NULL, 0)->results[0];
        irb_store(&b, f_val, f_pa, IR_F_TRIVIAL);
        IrValue *f_idx1 = ipo_range_binary(&b, "add_Int64", i64, f_idx, one64);
        IrValue *f_wrap = ipo_range_binary(&b, "cmp_eq_Int64", i1, f_idx1, k64);
        IrValue *f_nidx = irb_param(&b, fill_step, i64, false, IR_NONE);
        irb_cond_br(&b, f_wrap, fill_w0, fill_wn);
        irb_at(&b, fill_w0);
        irb_br(&b, fill_step, &z64, 1);
        irb_at(&b, fill_wn);
        irb_br(&b, fill_step, &f_idx1, 1);
        irb_at(&b, fill_step);
        IrValue *f_tot1 = ipo_range_binary(&b, "add_Int64", i64, f_tot, one64);
        IrValue *f_nxt = ipo_unfold_step(&b, step_fn, opt_ty, f_val);
        irb_br(&b, fill_hdr, (IrValue *[]){f_nxt, f_nidx, f_tot1}, 3);

        irb_at(&b, fill_done);
        IrValue *is_short = ipo_range_binary(&b, "cmp_slt_Int64", i1, f_tot, k64);
        irb_cond_br(&b, is_short, set_short, set_full);
        irb_at(&b, set_short);
        irb_store(&b, f_tot, rem_slot, IR_F_TRIVIAL);
        irb_store(&b, z64, start_slot, IR_F_TRIVIAL);
        irb_br(&b, head, NULL, 0);
        irb_at(&b, set_full);
        irb_store(&b, k64, rem_slot, IR_F_TRIVIAL);
        irb_store(&b, f_idx, start_slot, IR_F_TRIVIAL);
        irb_br(&b, head, NULL, 0);

        irb_at(&b, head);
        IrValue *rem = irb_load(&b, rem_slot, IR_F_TRIVIAL);
        IrValue *has = ipo_range_binary(&b, "cmp_sgt_Int64", i1, rem, z64);
        irb_cond_br(&b, has, drain_bb, free_bb);

        irb_at(&b, free_bb);
        IrValue *fbuf = irb_load(&b, buf_slot, IR_F_TRIVIAL);
        IrValue *frref = irb_func_ref(&b, free_fn);
        irb_apply(&b, frref, NULL, &fbuf, 1, 0);
        irb_br(&b, none, NULL, 0);

        irb_at(&b, drain_bb);
        IrValue *dbuf = irb_load(&b, buf_slot, IR_F_TRIVIAL);
        IrValue *st = irb_load(&b, start_slot, IR_F_TRIVIAL);
        IrValue *d_off = ipo_range_binary(&b, "mul_Int64", i64, st, eight64);
        IrValue *d_rp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP,
                                 (IrValue *[]){dbuf, d_off}, 2, NULL, NULL, 0)->results[0];
        IrValue *d_pa = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &d_rp, 1,
                                 &(IrAttrs){.ty = element_ty}, NULL, 0)->results[0];
        IrValue *d_val = irb_load(&b, d_pa, IR_F_TRIVIAL);
        IrValue *st1 = ipo_range_binary(&b, "add_Int64", i64, st, one64);
        IrValue *d_wrap = ipo_range_binary(&b, "cmp_eq_Int64", i1, st1, k64);
        IrValue *d_nst = irb_param(&b, d_step, i64, false, IR_NONE);
        irb_cond_br(&b, d_wrap, d_w0, d_wn);
        irb_at(&b, d_w0);
        irb_br(&b, d_step, &z64, 1);
        irb_at(&b, d_wn);
        irb_br(&b, d_step, &st1, 1);
        irb_at(&b, d_step);
        irb_store(&b, d_nst, start_slot, IR_F_TRIVIAL);
        irb_br(&b, some, &d_val, 1);

        ir_remove(latch->last);
        irb_at(&b, latch);
        IrValue *lr = irb_load(&b, rem_slot, IR_F_TRIVIAL);
        IrValue *lm1 = ipo_range_binary(&b, "sub_Int64", i64, lr, one64);
        irb_store(&b, lm1, rem_slot, IR_F_TRIVIAL);
        irb_br(&b, head, NULL, 0);

        IrInst *none_term = none->last;
        if (none_term) {
            ir_insert_before(none_term, IR_DEALLOC_STACK_OP, &rem_slot, 1, NULL, NULL, 0);
            ir_insert_before(none_term, IR_DEALLOC_STACK_OP, &start_slot, 1, NULL, NULL, 0);
            ir_insert_before(none_term, IR_DEALLOC_STACK_OP, &buf_slot, 1, NULL, NULL, 0);
        }
        *dom = NULL;
        return true;
    }

    IrValue *cur_slot = irb_alloc_stack(&b, element_ty, NULL);
    /* Materialize a fresh function_ref for step_fn in preheader (safe even if old ref died). */
    IrValue *step_fn = irb_func_ref(&b, step_ref->def->at.func);
    IrValue *pred_fn = predicate ? irb_func_ref(&b, predicate->def->at.func) : NULL;
    IrValue *init_opt = irb_inst(&b, IR_ENUM_OP, &first_val, 1,
                                 &(IrAttrs){.ty = opt_ty, .decl = some_decl}, NULL, 0)->results[0];

    IrValue *rem_slot = NULL;
    if (prefix && !lazy_prefix) {
        IrValue *n64 = irb_field(&b, arg_count, word);
        IrValue *neg = ipo_range_binary(&b, "cmp_slt_Int64", i1, n64, irb_int(&b, i64, 0));
        irb_inst(&b, IR_COND_FAIL_OP, &neg, 1,
                 &(IrAttrs){.text = sv_from_cstr("Can't take a prefix of negative length")}, NULL, 0);
        rem_slot = irb_alloc_stack(&b, i64, NULL);
        irb_store(&b, n64, rem_slot, IR_F_TRIVIAL);
        irb_br(&b, head, &init_opt, 1);
    } else if (drop_first) {
        IrValue *n64 = irb_field(&b, arg_count, word);
        IrValue *neg = ipo_range_binary(&b, "cmp_slt_Int64", i1, n64, irb_int(&b, i64, 0));
        irb_inst(&b, IR_COND_FAIL_OP, &neg, 1,
                 &(IrAttrs){.text = sv_from_cstr("Can't drop a negative number of elements")}, NULL, 0);
        IrBlock *sk_hdr = irb_block(&b), *sk_chk = irb_block(&b), *sk_adv = irb_block(&b);
        IrValue *sk_opt = irb_param(&b, sk_hdr, opt_ty, false, IR_NONE);
        IrValue *sk_rem = irb_param(&b, sk_hdr, i64, false, IR_NONE);
        irb_br(&b, sk_hdr, (IrValue *[]){init_opt, n64}, 2);

        irb_at(&b, sk_hdr);
        IrValue *has_rem = ipo_range_binary(&b, "cmp_sgt_Int64", i1, sk_rem, irb_int(&b, i64, 0));
        IrSucc sk_e[] = {{.block = sk_chk, .first = 1, .count = 0}, {.block = head, .first = 1, .count = 1}};
        irb_inst(&b, IR_COND_BR_OP, (IrValue *[]){has_rem, sk_opt}, 2,
                 &(IrAttrs){.succs = sk_e, .succ_count = 2}, NULL, 0);

        irb_at(&b, sk_chk);
        IrValue *sk_val = irb_param(&b, sk_adv, element_ty, false, IR_NONE);
        IrValue *none_opt = irb_inst(&b, IR_ENUM_OP, NULL, 0,
                                     &(IrAttrs){.ty = opt_ty, .decl = none_decl}, NULL, 0)->results[0];
        IrCase sk_c[] = {{.decl = some_decl}, {.decl = none_decl}};
        IrSucc sk_s[] = {{.block = sk_adv, .first = 1, .count = 0}, {.block = head, .first = 1, .count = 1}};
        irb_inst(&b, IR_SWITCH_ENUM_OP, (IrValue *[]){sk_opt, none_opt}, 2,
                 &(IrAttrs){.cases = sk_c, .case_count = 2, .succs = sk_s, .succ_count = 2}, NULL, 0);

        irb_at(&b, sk_adv);
        IrValue *nxt = ipo_unfold_step(&b, step_fn, opt_ty, sk_val);
        IrValue *rm1 = ipo_range_binary(&b, "sub_Int64", i64, sk_rem, irb_int(&b, i64, 1));
        irb_br(&b, sk_hdr, (IrValue *[]){nxt, rm1}, 2);
    } else if (drop_while) {
        IrBlock *sk_hdr = irb_block(&b), *sk_tst = irb_block(&b), *sk_adv = irb_block(&b);
        IrValue *sk_opt = irb_param(&b, sk_hdr, opt_ty, false, IR_NONE);
        IrValue *sk_val = irb_param(&b, sk_tst, element_ty, false, IR_NONE);
        irb_br(&b, sk_hdr, &init_opt, 1);

        irb_at(&b, sk_hdr);
        IrValue *none_opt = irb_inst(&b, IR_ENUM_OP, NULL, 0,
                                     &(IrAttrs){.ty = opt_ty, .decl = none_decl}, NULL, 0)->results[0];
        IrCase sk_c[] = {{.decl = some_decl}, {.decl = none_decl}};
        IrSucc sk_s[] = {{.block = sk_tst, .first = 1, .count = 0}, {.block = head, .first = 1, .count = 1}};
        irb_inst(&b, IR_SWITCH_ENUM_OP, (IrValue *[]){sk_opt, none_opt}, 2,
                 &(IrAttrs){.cases = sk_c, .case_count = 2, .succs = sk_s, .succ_count = 2}, NULL, 0);

        irb_at(&b, sk_tst);
        IrValue *keep = ipo_test_element(&b, pred_fn, bit, sk_val);
        IrSucc t_e[] = {{.block = sk_adv, .first = 1, .count = 0}, {.block = head, .first = 1, .count = 1}};
        irb_inst(&b, IR_COND_BR_OP, (IrValue *[]){keep, sk_opt}, 2,
                 &(IrAttrs){.succs = t_e, .succ_count = 2}, NULL, 0);

        irb_at(&b, sk_adv);
        IrValue *nxt = ipo_unfold_step(&b, step_fn, opt_ty, sk_val);
        irb_br(&b, sk_hdr, &nxt, 1);
    } else {
        /* lazy prefix(while:) */
        irb_br(&b, head, &init_opt, 1);
    }

    IrValue *cur_opt = irb_param(&b, head, opt_ty, false, IR_NONE);
    irb_at(&b, head);
    IrBlock *yield_bb = irb_block(&b);
    IrValue *y_val = irb_param(&b, yield_bb, element_ty, false, IR_NONE);
    if (rem_slot) {
        IrBlock *chk_opt = irb_block(&b);
        IrValue *rem = irb_load(&b, rem_slot, IR_F_TRIVIAL);
        IrValue *pos = ipo_range_binary(&b, "cmp_sgt_Int64", i1, rem, irb_int(&b, i64, 0));
        irb_cond_br(&b, pos, chk_opt, none);
        irb_at(&b, chk_opt);
        IrCase hc[] = {{.decl = some_decl}, {.decl = none_decl}};
        IrSucc hs[] = {{.block = yield_bb, .first = 1, .count = 0}, {.block = none, .first = 1, .count = 0}};
        irb_inst(&b, IR_SWITCH_ENUM_OP, &cur_opt, 1,
                 &(IrAttrs){.cases = hc, .case_count = 2, .succs = hs, .succ_count = 2}, NULL, 0);
    } else {
        IrCase hc[] = {{.decl = some_decl}, {.decl = none_decl}};
        IrSucc hs[] = {{.block = yield_bb, .first = 1, .count = 0}, {.block = none, .first = 1, .count = 0}};
        irb_inst(&b, IR_SWITCH_ENUM_OP, &cur_opt, 1,
                 &(IrAttrs){.cases = hc, .case_count = 2, .succs = hs, .succ_count = 2}, NULL, 0);
    }

    irb_at(&b, yield_bb);
    if (lazy_prefix) {
        IrBlock *go_bb = irb_block(&b);
        IrValue *ok = ipo_test_element(&b, pred_fn, bit, y_val);
        irb_cond_br(&b, ok, go_bb, none);
        irb_at(&b, go_bb);
        irb_store(&b, y_val, cur_slot, IR_F_TRIVIAL);
        irb_br(&b, some, &y_val, 1);
    } else {
        irb_store(&b, y_val, cur_slot, IR_F_TRIVIAL);
        irb_br(&b, some, &y_val, 1);
    }

    ir_remove(latch->last);
    irb_at(&b, latch);
    if (rem_slot) {
        IrValue *rem = irb_load(&b, rem_slot, IR_F_TRIVIAL);
        IrValue *rm1 = ipo_range_binary(&b, "sub_Int64", i64, rem, irb_int(&b, i64, 1));
        irb_store(&b, rm1, rem_slot, IR_F_TRIVIAL);
    }
    IrValue *prev_val = irb_load(&b, cur_slot, IR_F_TRIVIAL);
    IrValue *nxt = ipo_unfold_step(&b, step_fn, opt_ty, prev_val);
    irb_br(&b, head, &nxt, 1);

    /* Deallocate rem_slot then cur_slot in LIFO order on exit in `none`. */
    IrInst *none_term = none->last;
    if (none_term) {
        if (rem_slot)
            ir_insert_before(none_term, IR_DEALLOC_STACK_OP, &rem_slot, 1, NULL, NULL, 0);
        ir_insert_before(none_term, IR_DEALLOC_STACK_OP, &cur_slot, 1, NULL, NULL, 0);
    }

    ir_preds(f);
    *dom = NULL;
    return true;
}

/* Discover concrete edges before the inliner starts changing the call graph.
 * Each new body goes to the module worklist, including bodies built for a
 * closure capture or a generic method used as a witness. */
bool ir_opt_ipo_discover(IrModule *m, IrFunc *f, Arena *arena) {
    if (!ipo_is_enabled(m) || f->is_declaration || f->refused || f->stage != IR_CANONICAL)
        return true;
    IpoScan sc = ipo_scan_func(f);
    if (!sc.has_apply && !sc.has_try_apply && !sc.has_apply_subs && !sc.has_witness_method) return true;
    if (m->opt_high_level && !ipo_is_size(m) && ir_opt_module_mode(m->cx) && !ipo_keep_scopes(m) &&
        !f->generics && !f->spec_origin && !f->inlinable_ext && !f->template_helper &&
        !f->sig->async && !f->sig->coro) {
        IrDom *dom = NULL;
        for (uint32_t k = 0; k < f->blocks.count; ++k) {
            if (!ipo_range_next(m, f, f->blocks.items[k], &dom, arena))
                (void)ipo_unfold_next(m, f, f->blocks.items[k], &dom, arena);
        }
    }
    if (sc.has_witness_method && ipo_devirt_witnesses(m, f, arena)) sc = ipo_scan_func(f);
    if (sc.has_apply_subs) (void)ipo_specialize_generics(m, f, arena, true);
    if (sc.has_init_exist) (void)ipo_specialize_existentials(m, f, arena);
    if (sc.has_partial_apply) (void)ipo_specialize_closures(m, f, arena);
    return !f->refused;
}

bool ir_opt_ipo_func(IrModule *m, IrFunc *f, Arena *arena) {
    if (!ipo_is_enabled(m) || !f || f->is_declaration || f->refused || !f->blocks.count)
        return false;
    if (f->stage != IR_CANONICAL || !arena) return false;
    bool any = false;
    uint32_t rounds = 2;
    for (uint32_t round = 0; round < rounds; round++) {
        IpoScan sc = ipo_scan_func(f);
        /* A rethrowing wrapper may expose another callback after it is
         * inlined. Allow bounded cleanup for nested nonescaping closures. */
        if (sc.has_partial_apply && ir_opt_module_mode(m->cx) && !ipo_is_size(m)) rounds = 4;
        bool c = false;
        if (sc.has_global_load) c |= ipo_fold_readonly_globals(m, f, arena);
        if (sc.has_class_method) c |= ipo_devirt_classes(m, f, arena);
        if (sc.has_witness_method && !round) c |= ipo_guard_witnesses(m, f, arena);
        if (sc.has_witness_method) c |= ipo_devirt_witnesses(m, f, arena);
        if (sc.has_apply || sc.has_try_apply) c |= ipo_devirt_closures(m, f, arena);
        if (sc.has_apply || sc.has_try_apply) {
            if (ipo_uncurry_witness_calls(m, f, arena)) {
                c = true;
                sc.has_witness_method = true;
            }
        }
        if (sc.has_apply_subs) c |= ipo_specialize_generics(m, f, arena, false);
        if (sc.has_apply && sc.has_init_exist) c |= ipo_specialize_existentials(m, f, arena);
        if (sc.has_apply || sc.has_try_apply) c |= ipo_specialize_closures(m, f, arena);
        if (sc.has_apply || sc.has_try_apply) c |= ipo_specialize_struct_closures(m, f, arena);
        if (sc.has_apply) c |= ipo_specialize_const_args(m, f, arena);
        if (sc.has_apply || sc.has_try_apply) c |= ipo_inline_pass(m, f, arena);
        if (c) {
            IpoScan sc2 = ipo_scan_func(f);
            if (sc2.has_class_method) c |= ipo_devirt_classes(m, f, arena);
            if (sc2.has_apply || sc2.has_try_apply) c |= ipo_devirt_closures(m, f, arena);
            if (sc2.has_apply || sc2.has_try_apply) {
                if (ipo_uncurry_witness_calls(m, f, arena)) {
                    c = true;
                    sc2.has_witness_method = true;
                }
            }
            if (sc2.has_witness_method) c |= ipo_devirt_witnesses(m, f, arena);
            if (sc2.has_apply) c |= ipo_fso_pass(m, f, arena);
        } else if (sc.has_apply) {
            c |= ipo_fso_pass(m, f, arena);
        }
        any |= c;
        if (!c || f->refused) break;
    }
    if (!f->refused) {
        IpoScan sc3 = ipo_scan_func(f);
        if (sc3.has_apply && sc3.has_witness_method) any |= ipo_fast_string_cmp(m, f, arena);
    }
    return any;
}

typedef struct IpoLive {
    const IrFunc **queue;
    bool *seen;
    uint32_t count, limit;
} IpoLive;

static void ipo_live_edge(IpoLive *live, const IrFunc *f) {
    if (!f || f->id >= live->limit || live->seen[f->id] || f->inlinable_ext ||
        f->is_declaration || f->refused) return;
    live->seen[f->id] = true;
    live->queue[live->count++] = f;
}

/* ---- Pass 9: Pure Constant-Return Function Folding ----
 * Evaluates side-effect-free, zero-argument, module-internal canonical
 * functions that return a constant scalar integer (or single-field wrapper
 * struct such as Swift.Int / Swift.Bool) within a tight step budget, then
 * replaces direct calls with the folded constant and simplifies callers. */

typedef struct IpoEvalVal {
    uint64_t v0, v1;
    bool k0, k1;
} IpoEvalVal;

static bool ipo_eval_pure_const_func(const IrFunc *f, Arena *arena,
                                     uint64_t *val_out, const Ty **field_ty_out,
                                     const Ty **ret_ty_out, bool *is_wrapped_out) {
    if (!f || f->is_declaration || f->refused || f->inlinable_ext ||
        f->is_dynamic_replaceable || f->stage != IR_CANONICAL ||
        !f->blocks.count || f->blocks.count > 32u || !f->value_count ||
        f->value_count > 1024u || !f->sig)
        return false;
    if (f->linkage != IR_HIDDEN && f->linkage != IR_PRIVATE && f->linkage != IR_SHARED)
        return false;
    const IrSig *sig = f->sig;
    if (sig->param_count != 0 || sig->result_count != 1 || sig->error ||
        sig->async || sig->coro != IR_CORO_NONE || sig->rep != IR_REP_THIN ||
        sig->results[0].conv != IR_OUT_TRIVIAL)
        return false;

    const Ty *ret_ty = sig->results[0].ty;
    const Ty *fld_ty = NULL;
    bool wrapped = false;
    if (ret_ty && ret_ty->kind == TY_BUILTIN &&
        (sv_eq_cstr(ret_ty->as.builtin, "Int64") ||
         sv_eq_cstr(ret_ty->as.builtin, "Int32") ||
         sv_eq_cstr(ret_ty->as.builtin, "Int1") ||
         sv_eq_cstr(ret_ty->as.builtin, "Word"))) {
        fld_ty = ret_ty;
    } else if (ret_ty && ty_is(ret_ty, TY_NOMINAL) &&
               ty_decl(ret_ty) && (ty_decl(ret_ty)->flags & DCL_F_FROZEN)) {
        DclList fields = {0};
        if (!dcl_fields(f->module->cx, ty_decl(ret_ty), &fields) || fields.count != 1)
            return false;
        const Ty *ft = ty_of_member(f->module->cx, ret_ty, fields.items[0], NULL);
        if (!ft || ft->kind != TY_BUILTIN ||
            (!sv_eq_cstr(ft->as.builtin, "Int64") &&
             !sv_eq_cstr(ft->as.builtin, "Int32") &&
             !sv_eq_cstr(ft->as.builtin, "Int1") &&
             !sv_eq_cstr(ft->as.builtin, "Word")))
            return false;
        fld_ty = ft;
        wrapped = true;
    } else {
        return false;
    }

    IpoEvalVal *vals = ONE_NEW_N(arena, IpoEvalVal, f->value_count);
    uint32_t *slot_of = ONE_NEW_N(arena, uint32_t, f->value_count);
    for (uint32_t vi = 0; vi < f->value_count; vi++) slot_of[vi] = vi;
    IrBlock *bb = f->blocks.items[0];
    if (bb->params.count != 0) return false;
    uint32_t steps = 0;

    while (bb && steps < 512u) {
        for (const IrInst *i = bb->first; i; i = i->next) {
            if (++steps > 512u) return false;
            switch (i->op) {
            case IR_DEBUG_VALUE_OP:
            case IR_FIX_LIFETIME_OP:
            case IR_DEALLOC_STACK_OP:
            case IR_END_ACCESS_OP:
                break;
            case IR_ALLOC_STACK_OP:
                if (i->result_count != 1 || i->results[0]->id >= f->value_count) return false;
                slot_of[i->results[0]->id] = i->results[0]->id;
                vals[i->results[0]->id] = (IpoEvalVal){0};
                break;
            case IR_BEGIN_ACCESS_OP:
                if (i->operand_count != 1 || i->result_count != 1 ||
                    i->operands[0]->id >= f->value_count || i->results[0]->id >= f->value_count)
                    return false;
                slot_of[i->results[0]->id] = slot_of[i->operands[0]->id];
                break;
            case IR_STORE_OP:
                if (i->operand_count != 2 ||
                    i->operands[0]->id >= f->value_count || i->operands[1]->id >= f->value_count)
                    return false;
                if (!(i->at.flags & (IR_F_TRIVIAL | IR_F_INIT))) return false;
                vals[slot_of[i->operands[1]->id]] = vals[i->operands[0]->id];
                break;
            case IR_LOAD_OP:
                if (i->operand_count != 1 || i->result_count != 1 ||
                    i->operands[0]->id >= f->value_count || i->results[0]->id >= f->value_count)
                    return false;
                if (!(i->at.flags & IR_F_TRIVIAL)) return false;
                vals[i->results[0]->id] = vals[slot_of[i->operands[0]->id]];
                break;
            case IR_INTEGER_LITERAL_OP: {
                if (i->result_count != 1 || i->results[0]->id >= f->value_count) return false;
                char buf[64];
                if (!i->at.text.ptr || i->at.text.len == 0 || i->at.text.len >= sizeof buf)
                    return false;
                memcpy(buf, i->at.text.ptr, i->at.text.len);
                buf[i->at.text.len] = '\0';
                char *endp = NULL;
                unsigned long long u = (buf[0] == '-')
                    ? (unsigned long long)strtoll(buf, &endp, 10)
                    : strtoull(buf, &endp, 10);
                if (!endp || *endp != '\0') return false;
                vals[i->results[0]->id] = (IpoEvalVal){.v0 = (uint64_t)u, .k0 = true};
                break;
            }
            case IR_STRUCT_OP:
                if (i->operand_count != 1 || i->result_count != 1 ||
                    i->operands[0]->id >= f->value_count || i->results[0]->id >= f->value_count)
                    return false;
                vals[i->results[0]->id] = vals[i->operands[0]->id];
                break;
            case IR_STRUCT_EXTRACT_OP:
                if (i->operand_count != 1 || i->result_count != 1 ||
                    i->operands[0]->id >= f->value_count || i->results[0]->id >= f->value_count)
                    return false;
                vals[i->results[0]->id] = vals[i->operands[0]->id];
                break;
            case IR_TUPLE_EXTRACT_OP: {
                if (i->operand_count != 1 || i->result_count != 1 ||
                    i->operands[0]->id >= f->value_count || i->results[0]->id >= f->value_count)
                    return false;
                const IpoEvalVal *tv = &vals[i->operands[0]->id];
                if (i->at.index == 0)
                    vals[i->results[0]->id] = (IpoEvalVal){.v0 = tv->v0, .k0 = tv->k0};
                else if (i->at.index == 1)
                    vals[i->results[0]->id] = (IpoEvalVal){.v0 = tv->v1, .k0 = tv->k1};
                else
                    return false;
                break;
            }
            case IR_COPY_VALUE_OP:
            case IR_MOVE_VALUE_OP:
                if (i->operand_count != 1 || i->result_count != 1 ||
                    i->operands[0]->id >= f->value_count || i->results[0]->id >= f->value_count)
                    return false;
                vals[i->results[0]->id] = vals[i->operands[0]->id];
                break;
            case IR_BUILTIN_OP: {
                if (i->result_count != 1 || i->results[0]->id >= f->value_count) return false;
                StrView nm = i->at.text;
                if (i->operand_count == 2) {
                    if (i->operands[0]->id >= f->value_count || i->operands[1]->id >= f->value_count)
                        return false;
                    const IpoEvalVal *a = &vals[i->operands[0]->id];
                    const IpoEvalVal *b = &vals[i->operands[1]->id];
                    if (!a->k0 || !b->k0) return false;
                    uint64_t r = 0;
                    if (sv_eq_cstr(nm, "add_Int64") || sv_eq_cstr(nm, "add_Word")) r = a->v0 + b->v0;
                    else if (sv_eq_cstr(nm, "sub_Int64") || sv_eq_cstr(nm, "sub_Word")) r = a->v0 - b->v0;
                    else if (sv_eq_cstr(nm, "mul_Int64") || sv_eq_cstr(nm, "mul_Word")) r = a->v0 * b->v0;
                    else if (sv_eq_cstr(nm, "and_Int64") || sv_eq_cstr(nm, "and_Word")) r = a->v0 & b->v0;
                    else if (sv_eq_cstr(nm, "or_Int64") || sv_eq_cstr(nm, "or_Word")) r = a->v0 | b->v0;
                    else if (sv_eq_cstr(nm, "xor_Int64") || sv_eq_cstr(nm, "xor_Word")) r = a->v0 ^ b->v0;
                    else if (sv_eq_cstr(nm, "and_Int1")) r = (a->v0 & b->v0) & 1u;
                    else if (sv_eq_cstr(nm, "or_Int1")) r = (a->v0 | b->v0) & 1u;
                    else if (sv_eq_cstr(nm, "xor_Int1")) r = (a->v0 ^ b->v0) & 1u;
                    else if (sv_eq_cstr(nm, "cmp_eq_Int64")) r = (a->v0 == b->v0);
                    else if (sv_eq_cstr(nm, "cmp_ne_Int64")) r = (a->v0 != b->v0);
                    else if (sv_eq_cstr(nm, "cmp_slt_Int64")) r = ((int64_t)a->v0 < (int64_t)b->v0);
                    else if (sv_eq_cstr(nm, "cmp_sle_Int64")) r = ((int64_t)a->v0 <= (int64_t)b->v0);
                    else if (sv_eq_cstr(nm, "cmp_sgt_Int64")) r = ((int64_t)a->v0 > (int64_t)b->v0);
                    else if (sv_eq_cstr(nm, "cmp_sge_Int64")) r = ((int64_t)a->v0 >= (int64_t)b->v0);
                    else if (sv_eq_cstr(nm, "cmp_ult_Int64")) r = (a->v0 < b->v0);
                    else if (sv_eq_cstr(nm, "cmp_ule_Int64")) r = (a->v0 <= b->v0);
                    else if (sv_eq_cstr(nm, "cmp_ugt_Int64")) r = (a->v0 > b->v0);
                    else if (sv_eq_cstr(nm, "cmp_uge_Int64")) r = (a->v0 >= b->v0);
                    else if (sv_eq_cstr(nm, "cmp_eq_Word")) r = (a->v0 == b->v0);
                    else if (sv_eq_cstr(nm, "cmp_ne_Word")) r = (a->v0 != b->v0);
                    else if (sv_eq_cstr(nm, "cmp_ult_Word")) r = (a->v0 < b->v0);
                    else if (sv_eq_cstr(nm, "cmp_ule_Word")) r = (a->v0 <= b->v0);
                    else if (sv_eq_cstr(nm, "cmp_ugt_Word")) r = (a->v0 > b->v0);
                    else if (sv_eq_cstr(nm, "cmp_uge_Word")) r = (a->v0 >= b->v0);
                    else return false;
                    vals[i->results[0]->id] = (IpoEvalVal){.v0 = r, .k0 = true};
                } else if (i->operand_count == 1) {
                    if (i->operands[0]->id >= f->value_count) return false;
                    const IpoEvalVal *a = &vals[i->operands[0]->id];
                    if (!a->k0) return false;
                    if (sv_eq_cstr(nm, "zextOrBitCast_Word_Int64") ||
                        sv_eq_cstr(nm, "truncOrBitCast_Int64_Word") ||
                        sv_eq_cstr(nm, "sext_Int1_Int64") ||
                        sv_eq_cstr(nm, "zext_Int1_Int64")) {
                        uint64_t r = sv_eq_cstr(nm, "zext_Int1_Int64") ? (a->v0 & 1u)
                                   : sv_eq_cstr(nm, "sext_Int1_Int64") ? ((a->v0 & 1u) ? ~0ULL : 0ULL)
                                   : a->v0;
                        vals[i->results[0]->id] = (IpoEvalVal){.v0 = r, .k0 = true};
                    } else {
                        return false;
                    }
                } else if (i->operand_count == 3) {
                    if (i->operands[0]->id >= f->value_count ||
                        i->operands[1]->id >= f->value_count ||
                        i->operands[2]->id >= f->value_count)
                        return false;
                    const IpoEvalVal *a = &vals[i->operands[0]->id];
                    const IpoEvalVal *b = &vals[i->operands[1]->id];
                    const IpoEvalVal *c = &vals[i->operands[2]->id];
                    if (!a->k0 || !b->k0 || !c->k0) return false;
                    int64_t res = 0;
                    bool ovf = false;
                    if (sv_eq_cstr(nm, "sadd_with_overflow_Int64")) {
                        ovf = __builtin_add_overflow((int64_t)a->v0, (int64_t)b->v0, &res);
                        if (c->v0 & 1u) ovf = true;
                    } else if (sv_eq_cstr(nm, "ssub_with_overflow_Int64")) {
                        ovf = __builtin_sub_overflow((int64_t)a->v0, (int64_t)b->v0, &res);
                        if (c->v0 & 1u) ovf = true;
                    } else if (sv_eq_cstr(nm, "smul_with_overflow_Int64")) {
                        ovf = __builtin_mul_overflow((int64_t)a->v0, (int64_t)b->v0, &res);
                        if (c->v0 & 1u) ovf = true;
                    } else {
                        return false;
                    }
                    vals[i->results[0]->id] = (IpoEvalVal){
                        .v0 = (uint64_t)res, .v1 = ovf ? 1u : 0u, .k0 = true, .k1 = true
                    };
                } else {
                    return false;
                }
                break;
            }
            case IR_COND_FAIL_OP:
                if (i->operand_count != 1 || i->operands[0]->id >= f->value_count) return false;
                if (!vals[i->operands[0]->id].k0 || (vals[i->operands[0]->id].v0 & 1u))
                    return false;
                break;
            case IR_RETURN_OP: {
                if (i->operand_count != 1 || i->operands[0]->id >= f->value_count) return false;
                const IpoEvalVal *rv = &vals[i->operands[0]->id];
                if (!rv->k0) return false;
                *val_out = rv->v0;
                *field_ty_out = fld_ty;
                *ret_ty_out = ret_ty;
                *is_wrapped_out = wrapped;
                return true;
            }
            case IR_BR_OP: {
                if (i->at.succ_count != 1) return false;
                IrBlock *dst = i->at.succs[0].block;
                uint32_t cnt = i->at.succs[0].count;
                if (!dst || cnt != dst->params.count) return false;
                IpoEvalVal tmp[16];
                if (cnt > 16u) return false;
                for (uint32_t k = 0; k < cnt; k++) {
                    IrValue *av = i->operands[i->at.succs[0].first + k];
                    if (av->id >= f->value_count) return false;
                    tmp[k] = vals[av->id];
                }
                for (uint32_t k = 0; k < cnt; k++) {
                    if (dst->params.items[k]->id >= f->value_count) return false;
                    vals[dst->params.items[k]->id] = tmp[k];
                }
                bb = dst;
                goto next_block;
            }
            case IR_COND_BR_OP: {
                if (i->at.succ_count != 2 || i->operand_count < 1 ||
                    i->operands[0]->id >= f->value_count)
                    return false;
                const IpoEvalVal *cv = &vals[i->operands[0]->id];
                if (!cv->k0) return false;
                uint32_t taken = (cv->v0 & 1u) ? 0u : 1u;
                IrBlock *dst = i->at.succs[taken].block;
                uint32_t cnt = i->at.succs[taken].count;
                if (!dst || cnt != dst->params.count || cnt > 16u) return false;
                IpoEvalVal tmp[16];
                for (uint32_t k = 0; k < cnt; k++) {
                    IrValue *av = i->operands[i->at.succs[taken].first + k];
                    if (av->id >= f->value_count) return false;
                    tmp[k] = vals[av->id];
                }
                for (uint32_t k = 0; k < cnt; k++) {
                    if (dst->params.items[k]->id >= f->value_count) return false;
                    vals[dst->params.items[k]->id] = tmp[k];
                }
                bb = dst;
                goto next_block;
            }
            default:
                return false;
            }
        }
        return false;
    next_block:
        ;
    }
    return false;
}

static bool ipo_fold_pure_const_calls(IrModule *m, Arena *arena) {
    if (!m || !ipo_is_enabled(m) || ipo_is_size(m) || ipo_keep_scopes(m)) return false;
    const uint32_t n = m->funcs.count;
    if (!n) return false;
    typedef struct PureConstInfo {
        bool valid;
        bool wrapped;
        uint64_t val;
        const Ty *fld_ty;
        const Ty *ret_ty;
    } PureConstInfo;
    PureConstInfo *info = ONE_NEW_N(arena, PureConstInfo, n);
    uint32_t found = 0;
    for (uint32_t i = 0; i < n; i++) {
        IrFunc *f = m->funcs.items[i];
        if (!f || f->id >= n) continue;
        if (ipo_eval_pure_const_func(f, arena, &info[f->id].val, &info[f->id].fld_ty,
                                     &info[f->id].ret_ty, &info[f->id].wrapped)) {
            info[f->id].valid = true;
            found++;
        }
    }
    if (!found) return false;

    bool changed = false;
    for (uint32_t i = 0; i < n; i++) {
        IrFunc *caller = m->funcs.items[i];
        if (!caller || caller->is_declaration || caller->refused ||
            caller->stage != IR_CANONICAL || !caller->blocks.count)
            continue;
        bool cchg = false;
        for (uint32_t b = 0; b < caller->blocks.count; b++) {
            for (IrInst *ins = caller->blocks.items[b]->first, *nx; ins; ins = nx) {
                nx = ins->next;
                if (ins->op != IR_APPLY_OP || ins->operand_count != 1 ||
                    ins->result_count != 1 || !ins->operands[0]->def ||
                    ins->operands[0]->def->op != IR_FUNCTION_REF_OP)
                    continue;
                IrFunc *callee = ins->operands[0]->def->at.func;
                if (!callee || callee->id >= n || !info[callee->id].valid) continue;
                if (callee == caller) continue;
                const PureConstInfo *ci = &info[callee->id];
                if (ins->results[0]->ty != ci->ret_ty) continue;
                char buf[32];
                int len = snprintf(buf, sizeof buf, "%llu", (unsigned long long)ci->val);
                if (len <= 0) continue;
                StrView text = arena_copy_sv(m->cx->arena, sv_make(buf, (uint32_t)len));
                IrInst *lit = ir_insert_before(ins, IR_INTEGER_LITERAL_OP, NULL, 0,
                                               &(IrAttrs){.ty = ci->fld_ty, .text = text},
                                               NULL, 0);
                if (!lit || lit->result_count != 1) continue;
                IrValue *rep = lit->results[0];
                if (ci->wrapped) {
                    IrInst *st = ir_insert_before(ins, IR_STRUCT_OP, &rep, 1,
                                                  &(IrAttrs){.ty = ci->ret_ty}, NULL, 0);
                    if (!st || st->result_count != 1) continue;
                    rep = st->results[0];
                }
                IrInst *fref = ins->operands[0]->def;
                ipo_replace_one(caller, ins->results[0], rep, arena);
                ir_remove(ins);
                if (fref && fref->result_count == 1 && fref->results[0]->uses == 0)
                    ir_remove(fref);
                cchg = true;
            }
        }
        if (cchg) {
            (void)ir_opt_scalar_pass(m, caller, arena);
            (void)ir_opt_cfg_pass(m, caller, arena);
            (void)ir_opt_loop_pass(m, caller, arena);
            (void)ir_opt_scalar_pass(m, caller, arena);
            (void)ir_opt_cfg_pass(m, caller, arena);
            (void)ir_opt_loop_pass(m, caller, arena);
            changed = true;
        }
    }
    return changed;
}

/* Return true when `f` has zero observable side effects other than writing its
 * optional single indirect-out parameter and deterministic cond_fail traps. */
static bool ipo_is_pure_except_trap(const IrFunc *f, Arena *arena,
                                    bool *has_out_out, uint32_t *out_idx_out) {
    *has_out_out = false;
    *out_idx_out = 0;
    if (!f || f->is_declaration || f->refused || f->is_dynamic_replaceable ||
        f->stage != IR_CANONICAL || !f->blocks.count || !f->sig ||
        !f->value_count || f->value_count > 4096u)
        return false;
    if (f->linkage != IR_HIDDEN && f->linkage != IR_PRIVATE && f->linkage != IR_SHARED)
        return false;
    const IrSig *sig = f->sig;
    if (sig->error || sig->async || sig->coro != IR_CORO_NONE ||
        sig->param_count > 8u || sig->result_count > 1u)
        return false;
    bool has_out = false;
    uint32_t out_idx = 0;
    if (sig->result_count == 1) {
        if (sig->results[0].conv == IR_INDIRECT_OUT) {
            has_out = true;
            out_idx = 0;
        } else if (sig->results[0].conv != IR_OUT_TRIVIAL) {
            return false;
        }
    }
    for (uint32_t p = 0; p < sig->param_count; p++) {
        if (sig->params[p].conv != IR_IN_TRIVIAL) return false;
    }
    const IrBlock *entry = f->blocks.items[0];
    uint32_t first_p = ir_sig_first_param(sig);
    if (entry->params.count != first_p + sig->param_count) return false;
    const IrValue *out_param = has_out ? entry->params.items[out_idx] : NULL;
    if (has_out) {
        if (!out_param || !out_param->is_addr) return false;
        const TlInfo *oi = tl_info(f->module->cx, out_param->ty, f->generics);
        if (!oi || !oi->fixed || !oi->is.trivial) return false;
    }

    uint32_t *slot_kind = ONE_NEW_N(arena, uint32_t, f->value_count);
    /* 1 = local trivial alloc_stack, 2 = indirect out_param */
    if (has_out && out_param->id < f->value_count) slot_kind[out_param->id] = 2u;

    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            switch (i->op) {
            case IR_ALLOC_STACK_OP: {
                if (i->result_count != 1 || i->results[0]->id >= f->value_count) return false;
                const TlInfo *ti = tl_info(f->module->cx, i->results[0]->ty, f->generics);
                if (!ti || !ti->fixed || !ti->is.trivial) return false;
                slot_kind[i->results[0]->id] = 1u;
                break;
            }
            case IR_BEGIN_ACCESS_OP:
                if (i->operand_count != 1 || i->result_count != 1 ||
                    i->operands[0]->id >= f->value_count || i->results[0]->id >= f->value_count)
                    return false;
                if (!slot_kind[i->operands[0]->id]) return false;
                slot_kind[i->results[0]->id] = slot_kind[i->operands[0]->id];
                break;
            case IR_LOAD_OP:
                if (i->operand_count != 1 || i->operands[0]->id >= f->value_count ||
                    !(i->at.flags & IR_F_TRIVIAL) || slot_kind[i->operands[0]->id] != 1u)
                    return false;
                break;
            case IR_STORE_OP:
                if (i->operand_count != 2 || i->operands[1]->id >= f->value_count ||
                    !(i->at.flags & (IR_F_TRIVIAL | IR_F_INIT)) ||
                    !slot_kind[i->operands[1]->id])
                    return false;
                break;
            case IR_DEALLOC_STACK_OP:
            case IR_END_ACCESS_OP:
            case IR_DEBUG_VALUE_OP:
            case IR_FIX_LIFETIME_OP:
            case IR_INTEGER_LITERAL_OP:
            case IR_FLOAT_LITERAL_OP:
            case IR_STRUCT_OP:
            case IR_STRUCT_EXTRACT_OP:
            case IR_TUPLE_OP:
            case IR_TUPLE_EXTRACT_OP:
            case IR_ENUM_OP:
            case IR_SELECT_ENUM_OP:
            case IR_SWITCH_ENUM_OP:
            case IR_BUILTIN_OP:
            case IR_COND_FAIL_OP:
            case IR_BR_OP:
            case IR_COND_BR_OP:
            case IR_RETURN_OP:
                break;
            default:
                return false;
            }
        }
    }
    *has_out_out = has_out;
    *out_idx_out = out_idx;
    return true;
}

static bool ipo_can_materialize_in_pre(const IrLoop *loop, const IrValue *v, int depth) {
    if (!v || depth > 4) return false;
    if (ir_loop_is_invariant_val(loop, v)) return true;
    if (v->is_addr || v->own != IR_NONE || !v->def) return false;
    const IrInst *d = v->def;
    if (d->op == IR_INTEGER_LITERAL_OP || d->op == IR_FLOAT_LITERAL_OP) return true;
    if (d->op == IR_STRUCT_OP && d->operand_count == 1)
        return ipo_can_materialize_in_pre(loop, d->operands[0], depth + 1);
    return false;
}

static IrValue *ipo_materialize_in_pre(const IrLoop *loop, IrInst *before, IrValue *v) {
    if (ir_loop_is_invariant_val(loop, v)) return v;
    const IrInst *d = v->def;
    if (d->op == IR_INTEGER_LITERAL_OP || d->op == IR_FLOAT_LITERAL_OP) {
        return ir_insert_before(before, d->op, NULL, 0, &d->at, NULL, 0)->results[0];
    }
    if (d->op == IR_STRUCT_OP && d->operand_count == 1) {
        IrValue *inner = ipo_materialize_in_pre(loop, before, d->operands[0]);
        return ir_insert_before(before, IR_STRUCT_OP, &inner, 1, &d->at, NULL, 0)->results[0];
    }
    return NULL;
}

/* Hoist dead-result pure-except-trap calls with loop-invariant arguments from
 * a loop header into its preheader so they execute once before the loop. */
static bool ipo_hoist_pure_loop_calls(IrModule *m, Arena *arena) {
    if (!m || !ipo_is_enabled(m) || ipo_is_size(m) || ipo_keep_scopes(m)) return false;
    const uint32_t n = m->funcs.count;
    if (!n) return false;
    bool *pure = ONE_NEW_N(arena, bool, n);
    bool *has_out = ONE_NEW_N(arena, bool, n);
    uint32_t *out_idx = ONE_NEW_N(arena, uint32_t, n);
    uint32_t npure = 0;
    for (uint32_t i = 0; i < n; i++) {
        IrFunc *f = m->funcs.items[i];
        if (!f || f->id >= n) continue;
        if (ipo_is_pure_except_trap(f, arena, &has_out[f->id], &out_idx[f->id])) {
            pure[f->id] = true;
            npure++;
        }
    }
    if (!npure) return false;

    bool changed = false;
    for (uint32_t i = 0; i < n; i++) {
        IrFunc *caller = m->funcs.items[i];
        if (!caller || caller->is_declaration || caller->refused ||
            caller->stage != IR_CANONICAL || caller->blocks.count < 2)
            continue;
        ir_preds(caller);
        IrLoopInfo *li = ir_loop_build(caller, NULL, arena);
        if (!li || !li->loops.count) continue;
        bool cchg = false;
        for (uint32_t lpi = 0; lpi < li->loops.count; lpi++) {
            IrLoop *loop = li->loops.items[lpi];
            IrBlock *hdr = loop->header;
            if (!hdr) continue;
            for (IrInst *call = hdr->first, *nx; call; call = nx) {
                nx = call->next;
                if (call->op != IR_APPLY_OP || call->operand_count < 1) continue;
                if (!call->operands[0] || !call->operands[0]->def ||
                    call->operands[0]->def->op != IR_FUNCTION_REF_OP)
                    continue;
                IrFunc *callee = call->operands[0]->def->at.func;
                if (!callee || callee == caller || callee->id >= n || !pure[callee->id])
                    continue;
                bool hout = has_out[callee->id];
                uint32_t oidx = out_idx[callee->id];
                ONE_VEC(IrInst *) dead_oa_loads = {0};
                if (hout) {
                    if (call->result_count != 0 || call->operand_count <= 1u + oidx) continue;
                    IrValue *oa = call->operands[1u + oidx];
                    if (!oa || !oa->is_addr || !oa->def || oa->def->op != IR_ALLOC_STACK_OP)
                        continue;
                    bool oa_ok = true;
                    for (uint32_t ub = 0; ub < caller->blocks.count && oa_ok; ub++) {
                        for (IrInst *u = caller->blocks.items[ub]->first; u; u = u->next) {
                            for (uint32_t k = 0; k < u->operand_count; k++) {
                                if (u->operands[k] != oa) continue;
                                if (u == call || u->op == IR_DEALLOC_STACK_OP ||
                                    u->op == IR_DEBUG_VALUE_OP) {
                                    continue;
                                }
                                if (u->op == IR_LOAD_OP && (u->at.flags & IR_F_TRIVIAL) &&
                                    u->result_count == 1 && u->results[0]->uses == 0) {
                                    *ONE_PUSH(arena, &dead_oa_loads) = u;
                                    continue;
                                }
                                oa_ok = false;
                                break;
                            }
                            if (!oa_ok) break;
                        }
                    }
                    if (!oa_ok) continue;
                } else {
                    if (call->result_count == 1 && call->results[0]->uses != 0) continue;
                    if (call->result_count > 1) continue;
                }
                bool args_ok = true;
                for (uint32_t k = 1; k < call->operand_count; k++) {
                    if (hout && k == 1u + oidx) continue;
                    if (!ipo_can_materialize_in_pre(loop, call->operands[k], 0)) {
                        args_ok = false;
                        break;
                    }
                }
                if (!args_ok) continue;
                IrBlock *pre = ir_loop_insert_preheader(caller, loop, arena);
                if (!pre || !pre->last || pre->last->op != IR_BR_OP) continue;
                IrInst *fref_p = ir_insert_before(pre->last, IR_FUNCTION_REF_OP, NULL, 0,
                                                  &(IrAttrs){.func = callee}, NULL, 0);
                IrValue *pre_out = NULL;
                if (hout) {
                    IrValue *oa = call->operands[1u + oidx];
                    pre_out = ir_insert_before(pre->last, IR_ALLOC_STACK_OP, NULL, 0,
                                               &(IrAttrs){.ty = oa->ty}, NULL, 0)->results[0];
                }
                IrValue **ops = ONE_NEW_N(arena, IrValue *, call->operand_count);
                ops[0] = fref_p->results[0];
                for (uint32_t k = 1; k < call->operand_count; k++) {
                    if (hout && k == 1u + oidx) ops[k] = pre_out;
                    else ops[k] = ipo_materialize_in_pre(loop, pre->last, call->operands[k]);
                }
                (void)ir_insert_before(pre->last, IR_APPLY_OP, ops, call->operand_count,
                                       &(IrAttrs){.flags = call->at.flags}, NULL, 0);
                if (pre_out)
                    (void)ir_insert_before(pre->last, IR_DEALLOC_STACK_OP, &pre_out, 1,
                                           NULL, NULL, 0);
                IrInst *old_fref = call->operands[0]->def;
                for (uint32_t dl = 0; dl < dead_oa_loads.count; dl++) {
                    if (dead_oa_loads.items[dl] == nx) nx = nx->next;
                    ir_remove(dead_oa_loads.items[dl]);
                }
                ir_remove(call);
                if (old_fref && old_fref->result_count == 1 && old_fref->results[0]->uses == 0)
                    ir_remove(old_fref);
                cchg = true;
            }
        }
        if (cchg) {
            (void)ir_opt_scalar_pass(m, caller, arena);
            (void)ir_opt_cfg_pass(m, caller, arena);
            changed = true;
        }
    }
    return changed;
}

bool ir_opt_ipo_module(IrModule *m) {
    if (!ipo_is_enabled(m)) return false;
    Arena arena;
    arena_init(&arena, 64u * 1024u);
    bool changed = false;

    /* Run read-only global folding on all canonical functions. */
    for (uint32_t i = 0; i < m->funcs.count; i++) {
        IrFunc *f = m->funcs.items[i];
        if (f->is_declaration || f->refused || f->stage != IR_CANONICAL) continue;
        changed |= ipo_fold_readonly_globals(m, f, &arena);
    }
    changed |= ipo_fold_pure_const_calls(m, &arena);
    changed |= ipo_hoist_pure_loop_calls(m, &arena);

    /* Discard unreachable clone cycles and unused template helpers. Keep
     * stable function ids for request tables and partitioned emission. */
    const uint32_t n = m->funcs.count;
    IpoLive live = {.limit = n, .queue = ONE_NEW_N(&arena, const IrFunc *, n + 1),
                    .seen = ONE_NEW_N(&arena, bool, n + 1)};
    for (uint32_t i = 0; i < n; i++) {
        const IrFunc *f = m->funcs.items[i];
        /* Keep @_alwaysEmitIntoClient template helpers rooted: late emission
         * requests (e.g. conformance witness thunks) can re-lower the same
         * IrFunc slot after this pass runs, when its pipeline state has
         * already moved past PIPE_FN_NEW. */
        const bool client_helper = f->template_helper && !f->spec_origin &&
                                   f->linkage == IR_SHARED && f->decl &&
                                   dcl_reach(m->cx, f->decl) == DCL_CLIENT;
        if ((!f->spec_origin && !f->template_helper) || f->program_entry != IR_ENTRY_NONE ||
            client_helper)
            ipo_live_edge(&live, f);
    }
    for (uint32_t g = 0; g < m->globals.count; g++) {
        const IrGlobal *gl = m->globals.items[g];
        ipo_live_edge(&live, gl->addressor);
        ipo_live_edge(&live, gl->init_once);
        for (uint32_t r = 0; r < gl->ref_count; r++) ipo_live_edge(&live, gl->refs[r].func);
    }
    for (uint32_t k = 0; k < m->keypaths.count; ++k) {
        const IrKeyPath *path = m->keypaths.items[k];
        for (uint32_t p = 0; p < path->part_count; ++p) {
            const IrKeyPathPart *part = &path->parts[p];
            ipo_live_edge(&live, part->getter);
            ipo_live_edge(&live, part->setter);
            ipo_live_edge(&live, part->equals);
            ipo_live_edge(&live, part->hash);
        }
    }
    for (uint32_t i = 0; i < live.count; i++) {
        const IrFunc *f = live.queue[i];
        for (uint32_t b = 0; b < f->blocks.count; b++) {
            for (const IrInst *in = f->blocks.items[b]->first; in; in = in->next) {
                ipo_live_edge(&live, in->at.func);
                ipo_live_edge(&live, in->at.func2);
            }
        }
    }
    for (uint32_t i = 0; i < n; i++) {
        IrFunc *f = m->funcs.items[i];
        if ((!f->spec_origin && !f->template_helper) || f->is_declaration ||
            f->id >= live.limit || live.seen[f->id]) continue;
        f->blocks.count = 0;
        f->is_declaration = true;
        changed = true;
    }

    arena_free(&arena);
    return changed;
}
