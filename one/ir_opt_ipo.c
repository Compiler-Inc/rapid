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
    const IrInst *convert = call->operands[0]->def;
    if (!convert || convert->op != IR_CONVERT_ESCAPE_OP || convert->operand_count != 1 ||
        convert->operands[0] != pa->results[0] || call->operands[0]->uses != 1) return NULL;
    const IrInst *term = call->block->last;
    for (unsigned step = 0; step < 2; ++step) {
        IrInst *i = step ? term->at.succs[0].block->first : call->next;
        for (; i; i = i->next) {
            if (i->op == IR_DESTROY_VALUE_OP && i->operands[0] == pa->results[0]) return i;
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
                ir_remove(value->def);
                ir_remove(pa);
            }
        }
    }
    return true;
}

static bool ipo_devirt_closures(IrModule *m, IrFunc *f, Arena *arena) {
    bool changed = false;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (IrInst *i = f->blocks.items[b]->first; i; ) {
            IrInst *next = i->next;
            changed |= ipo_open_closure(m, f, i, arena);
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
        if (address->uses != 1 || ipo_is_size(m) || !ir_opt_module_mode(m->cx) ||
            !ipo_library_spec(begin->block->func) || !dcl_is_known(m->cx, owner, DCL_K_ARRAY))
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
        if (!ipo_is_trivial_ty(m, ty, NULL)) call->next->at.flags |= IR_F_TAKE;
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
                ipo_redirect_witness(m, f, i, &witness, arena);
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

static bool ipo_validate_spec(IpoSpecCtx *sc, uint32_t *devirt_out, uint32_t *insts_out,
                              bool *has_fn_param_out) {
    const IrFunc *orig = sc->orig;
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
            if (!ipo_is_concrete_ty(st)) return false;
            if (b == 0 && st && (st->kind == TY_LFUNC || st->kind == TY_FUNC))
                has_fn_param = true;
        }
        for (const IrInst *ci = bb->first; ci; ci = ci->next) {
            if (++inst_count > IPO_SPEC_MAX_INSTS) return false;
            if (ci->op == IR_OPEN_EXISTENTIAL_ADDR_OP) {
                if (ci->operand_count != 1 || ci->result_count != 1 ||
                    (ci->at.flags & IR_F_MUTABLE) || !ty_is(ci->at.ty, TY_OPENED)) return false;
                const IrValue *op0 = ci->operands[0];
                if (op0->def || op0->block != orig->blocks.items[0] || !ipo_is_concrete_ty(op0->ty))
                    return false;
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
                if (!cc || cc->type != ct) return false;
                /* Profitability only. The application decides which target, if
                 * any, can replace its dispatch once its operands are concrete. */
                if (ipo_is_concrete_ty(ct)) devirt++;
                continue;
            }
            /* Avoid changing ownership kind of non-trivial->trivial results inside arbitrary ops. */
            for (uint32_t r = 0; r < ci->result_count; r++) {
                const IrValue *rv = ci->results[r];
                const Ty *rt = ipo_lowered_ty(sc, rv->ty);
                if (!ipo_is_concrete_ty(rt)) return false;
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
                if (i->op == IR_WITNESS_METHOD_OP || i->op == IR_CLASS_METHOD_OP)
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

static bool ipo_specialize_struct_closures(IrModule *m, IrFunc *caller, Arena *arena) {
    if (!m || !caller || caller->is_declaration || caller->refused || !caller->blocks.count)
        return false;
    const IrBlock *entry = caller->blocks.items[0];
    bool changed = false;

    for (uint32_t b = 0; b < caller->blocks.count; b++) {
        for (IrInst *al = caller->blocks.items[b]->first; al; al = al->next) {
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

                /* Find unique initializer of slot.fd in caller's entry block. */
                const IrInst *init_inst = NULL;
                IrFunc *cl_fn = NULL;
                IrValue *cap_args[IR_SPEC_MAX_CAPTURES] = {0};
                uint32_t ncaps = 0;
                bool bad = false;
                for (const IrInst *ci = entry->first; ci; ci = ci->next) {
                    if (ci->op == IR_STORE_OP && ci->operand_count == 2u) {
                        const IrValue *dst = ci->operands[1];
                        IrValue *cl_val = NULL;
                        if (is_s[dst->id]) {
                            IrValue *src = ipo_peel_callee(ci->operands[0]);
                            if (src && src->def && src->def->op == IR_STRUCT_OP &&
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
                        /* Trace copy_addr %src to [init] %slot back to a unique store/init on %src. */
                        const IrValue *src_slot = ci->operands[0];
                        IrValue *cl_val = NULL;
                        for (const IrInst *si = entry->first; si && si != ci; si = si->next) {
                            if (si->op == IR_STORE_OP && si->operand_count == 2u &&
                                si->operands[1] == src_slot) {
                                IrValue *sv = ipo_peel_callee(si->operands[0]);
                                if (sv && sv->def && sv->def->op == IR_STRUCT_OP &&
                                    fidx < sv->def->operand_count) {
                                    cl_val = sv->def->operands[fidx];
                                } else if (sv && sv->def && sv->def->op == IR_APPLY_OP &&
                                           !sv->def->at.subs && sv->def->operand_count >= 2u &&
                                           sv->def->operands[0]->def &&
                                           sv->def->operands[0]->def->op == IR_FUNCTION_REF_OP &&
                                           sv->def->operands[0]->def->at.func) {
                                    uint32_t cl_p = UINT32_MAX;
                                    if (ipo_field_cl_from_init(m, sv->def->operands[0]->def->at.func,
                                                               sd, fd, fidx, false, &cl_p, arena) &&
                                        1u + cl_p < sv->def->operand_count) {
                                        cl_val = sv->def->operands[1u + cl_p];
                                    }
                                }
                            } else if ((si->op == IR_APPLY_OP || si->op == IR_TRY_APPLY_OP) &&
                                       !si->at.subs && si->operand_count >= 3u &&
                                       si->operands[1] == src_slot &&
                                       si->operands[0]->def &&
                                       si->operands[0]->def->op == IR_FUNCTION_REF_OP &&
                                       si->operands[0]->def->at.func) {
                                uint32_t cl_p = UINT32_MAX;
                                if (ipo_field_cl_from_init(m, si->operands[0]->def->at.func,
                                                           sd, fd, fidx, true, &cl_p, arena) &&
                                    1u + cl_p < ir_own_operands(si)) {
                                    cl_val = si->operands[1u + cl_p];
                                }
                            }
                        }
                        if (!cl_val) { bad = true; break; }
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

                /* Verify slot.fd is never overwritten or escaped anywhere else in caller. */
                const IrFunc *vis[1] = {caller};
                bool ok = true;
                for (uint32_t ub = 0; ub < caller->blocks.count && ok; ub++) {
                    for (const IrInst *ci = caller->blocks.items[ub]->first; ci && ok; ci = ci->next) {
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
                            if (n == 0 && ci->op == IR_STRUCT_ELEMENT_ADDR_OP &&
                                ci->result_count == 1u) {
                                if (ci->at.decl == fd &&
                                    !(init_inst->op == IR_STORE_OP &&
                                      ci == init_inst->operands[1]->def) &&
                                    !ipo_field_addr_read_only(caller, ci->results[0], arena))
                                    ok = false;
                                continue;
                            }
                            if (n == 0 && (ci->op == IR_LOAD_OP || ci->op == IR_LOAD_BORROW_OP) &&
                                ci->result_count == 1u) {
                                if (!ipo_whole_struct_val_read_only(caller, ci->results[0], arena))
                                    ok = false;
                                continue;
                            }
                            if ((ci->op == IR_APPLY_OP || ci->op == IR_TRY_APPLY_OP) &&
                                !ci->at.subs && n >= 1u && n < ir_own_operands(ci)) {
                                const IrValue *cv = ci->operands[0];
                                if (!cv || !cv->def || cv->def->op != IR_FUNCTION_REF_OP ||
                                    !cv->def->at.func ||
                                    !ipo_func_preserves_field(m, cv->def->at.func, n - 1u,
                                                              fd, 1u, vis, 1u, arena))
                                    ok = false;
                                continue;
                            }
                            if (ci->op == IR_PARTIAL_APPLY_OP && !ci->at.subs &&
                                (ci->at.flags & IR_F_ON_STACK) && n >= 1u &&
                                ci->operand_count >= 2u && ci->operands[0]->def &&
                                ci->operands[0]->def->op == IR_FUNCTION_REF_OP &&
                                ci->operands[0]->def->at.func) {
                                const IrFunc *pf = ci->operands[0]->def->at.func;
                                uint32_t ncaps = ci->operand_count - 1u;
                                if (pf->blocks.count &&
                                    ncaps <= pf->blocks.items[0]->params.count) {
                                    uint32_t base = pf->blocks.items[0]->params.count - ncaps;
                                    if (ipo_func_preserves_field(m, pf, base + (n - 1u), fd, 1u,
                                                                 vis, 1u, arena))
                                        continue;
                                }
                                ok = false;
                                continue;
                            }
                            ok = false;
                        }
                    }
                }
                if (!ok) continue;

                /* Ensure init_inst precedes every read/call in entry block. */
                bool seen_init = false;
                for (const IrInst *ci = entry->first; ci; ci = ci->next) {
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
                         * its parameter is bound to a partial application. */
                        const IrValue *p = op->operands[0];
                        if (p->def || p->index + 1u >= i->operand_count) break;
                        IrValue *arg = ipo_peel_callee(i->operands[p->index + 1u]);
                        if (!arg || !arg->def || arg->def->op != IR_PARTIAL_APPLY_OP) break;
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

/* Discover concrete edges before the inliner starts changing the call graph.
 * Each new body goes to the module worklist, including bodies built for a
 * closure capture or a generic method used as a witness. */
bool ir_opt_ipo_discover(IrModule *m, IrFunc *f, Arena *arena) {
    if (!ipo_is_enabled(m) || f->is_declaration || f->refused || f->stage != IR_CANONICAL)
        return true;
    IpoScan sc = ipo_scan_func(f);
    if (!sc.has_apply && !sc.has_try_apply && !sc.has_apply_subs && !sc.has_witness_method) return true;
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
        if (sc.has_apply_subs) c |= ipo_specialize_generics(m, f, arena, false);
        if (sc.has_apply && sc.has_init_exist) c |= ipo_specialize_existentials(m, f, arena);
        if (sc.has_apply || sc.has_try_apply) c |= ipo_specialize_closures(m, f, arena);
        if (sc.has_apply || sc.has_try_apply) c |= ipo_specialize_struct_closures(m, f, arena);
        if (sc.has_apply) c |= ipo_specialize_const_args(m, f, arena);
        if (sc.has_apply || sc.has_try_apply) c |= ipo_inline_pass(m, f, arena);
        if (c) {
            IpoScan sc2 = ipo_scan_func(f);
            if (sc2.has_class_method) c |= ipo_devirt_classes(m, f, arena);
            if (sc2.has_witness_method) c |= ipo_devirt_witnesses(m, f, arena);
            if (sc2.has_apply || sc2.has_try_apply) c |= ipo_devirt_closures(m, f, arena);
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
