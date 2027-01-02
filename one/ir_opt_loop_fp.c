/*
 * ir_opt_loop_fp.c: counted floating-point loop versioning and guarded
 * Swift.Array native/uniqueness preheader hoisting.
 *
 * Strictly preserves observable behavior:
 *   - All floating-point operations preserve exact IEEE-754 order and rounding
 *     (no FMA contraction, no reassociation).
 *   - All trap conditions and messages ("Index out of range", overflow) and
 *     all non-native/non-unique COW fallbacks are preserved via preheader guards
 *     that fall back to the original loop body unmodified.
 */
#include "ir_opt_loop_fp.h"
#include "ir_opt_cfg.h"
#include "tl.h"

#include <stdio.h>
#include <string.h>

static const int64_t k_nonnative_mask = (int64_t)UINT64_C(0xC000000000000001);
static const int64_t k_bridge_ptr_mask = (int64_t)UINT64_C(0x0FFFFFFFFFFFFFF8);
static const int64_t k_array_count_offset = 16;
static const int64_t k_array_elem_offset = 32;

enum {
    LFP_MAX_BLOCKS = 512,
    LFP_ARR_LOWER_MAX_BLOCKS = 2048,
    LFP_MAX_LOOPS = 32,
    LFP_MAX_HOISTED = 8,
    LFP_MAX_SITES = 64,
};

typedef struct PtrSet {
    ONE_VEC(const void *) items;
} PtrSet;

static bool ptrset_has(const PtrSet *s, const void *p) {
    for (uint32_t k = 0; k < s->items.count; k++)
        if (s->items.items[k] == p) return true;
    return false;
}

static void ptrset_add(Arena *arena, PtrSet *s, const void *p) {
    if (!p || ptrset_has(s, p)) return;
    *ONE_PUSH(arena, &s->items) = p;
}

typedef struct NatLoop {
    IrBlock *header;
    bool *in_loop;
    IrBlock **blocks;
    uint32_t block_count;
} NatLoop;

static bool is_in_loop(const bool *in_loop, uint32_t bcap, const IrBlock *bb) {
    return bb && bb->id < bcap && in_loop[bb->id];
}

static IrBlock *value_def_block(const IrValue *v) {
    return v ? (v->def ? v->def->block : v->block) : NULL;
}

static bool is_bi(const IrInst *i, const char *name) {
    return i && i->op == IR_BUILTIN_OP && sv_eq_cstr(i->at.text, name);
}

static bool is_int_lit(const IrValue *v, int64_t *out) {
    if (!v || !v->def || v->def->op != IR_INTEGER_LITERAL_OP) return false;
    StrView s = v->def->at.text;
    if (!s.ptr || !s.len) return false;
    bool neg = s.ptr[0] == '-';
    uint32_t pos = (neg || s.ptr[0] == '+') ? 1u : 0u;
    if (pos == s.len) return false;
    uint64_t val = 0;
    for (uint32_t k = pos; k < s.len; k++) {
        unsigned d = (unsigned)(s.ptr[k] - '0');
        if (d > 9u || val > (UINT64_MAX - d) / 10u) return false;
        val = val * 10u + d;
    }
    if (neg) {
        if (val > (UINT64_C(1) << 63)) return false;
        val = 0u - val;
    }
    if (out) *out = (int64_t)val;
    return true;
}

static bool is_builtin_ty(const Ty *ty, const char *name) {
    return ty && ty_is(ty, TY_BUILTIN) && sv_eq_cstr(ty->as.builtin, name);
}

static bool is_swift_struct(const Ty *ty, const char *name) {
    if (!ty || !ty_is(ty, TY_NOMINAL)) return false;
    const Dcl *d = ty_decl(ty);
    return d && d->kind == DCL_STRUCT && d->parent &&
           sv_eq_cstr(d->parent->name, "Swift") && sv_eq_cstr(d->name, name);
}

static bool find_single_field(OneCx *cx, const Ty *ty, const Dcl **out) {
    if (!ty || !ty_is(ty, TY_NOMINAL)) return false;
    DclList fl;
    if (!dcl_fields(cx, ty_decl(ty), &fl) || fl.count != 1) return false;
    *out = fl.items[0];
    return true;
}

static bool callee_is_symbol(const IrValue *callee, const char *symbol) {
    return callee && callee->def && callee->def->op == IR_FUNCTION_REF_OP &&
           callee->def->at.func && callee->def->at.func->symbol &&
           strcmp(callee->def->at.func->symbol, symbol) == 0;
}

static bool is_fp_lit_init_callee(const IrValue *callee) {
    return callee_is_symbol(callee, "$sSd20_builtinFloatLiteralSdBf64__tcfC") ||
           callee_is_symbol(callee, "$sSf20_builtinFloatLiteralSfBf64__tcfC") ||
           callee_is_symbol(callee, "$sSf20_builtinFloatLiteralSfBf32__tcfC");
}

static bool is_safe_edge_op(IrOp op) {
    return op == IR_BR_OP || op == IR_COND_BR_OP || op == IR_SWITCH_VALUE_OP;
}

static bool is_local_alloc(const IrValue *v) {
    return v && v->is_addr && v->def && v->def->op == IR_ALLOC_STACK_OP;
}

static bool is_func_param_addr(const IrValue *v) {
    return v && v->is_addr && !v->def && v->block && v->block->func &&
           v->block->func->blocks.count && v->block == v->block->func->blocks.items[0];
}

/* If `v` is an element address derived from a hoisted Array base_rp block param
 * (`index_addr(pointer_to_address(base_rp), idx)`), return that Array's local
 * alloc_stack root (or NULL if not provably from a unique/disjoint local Array). */
static IrValue *strip_addr_root(IrValue *v);
static IrValue *strip_addr_chain(IrValue *v);

static IrValue *arr_root_of_base_rp_d(const IrValue *base_rp, int depth) {
    if (depth > 4 || !base_rp || base_rp->def || !base_rp->block ||
        base_rp->block->params.count != 2 || base_rp->block->params.items[0] != base_rp) {
        return NULL;
    }
    const IrBlock *done = base_rp->block;
    if (done->preds.count != 2) return NULL;
    IrValue *found = NULL;
    for (uint32_t p = 0; p < done->preds.count; p++) {
        const IrBlock *pb = done->preds.items[p];
        if (!pb || !pb->last || pb->last->op != IR_BR_OP || pb->last->operand_count != 2)
            return NULL;
        IrValue *arg = pb->last->operands[0];
        if (arg->def && arg->def->op == IR_INDEX_RAW_POINTER_OP && arg->def->operand_count == 2) {
            IrValue *ptr = arg->def->operands[0];
            if (ptr->def && is_bi(ptr->def, "inttoptr_RawPointer") && ptr->def->operand_count == 1) {
                IrValue *pi = ptr->def->operands[0];
                if (pi->def && is_bi(pi->def, "and_Int64") && pi->def->operand_count == 2) {
                    IrValue *bits = pi->def->operands[0];
                    if (bits->def && bits->def->op == IR_LOAD_OP && bits->def->operand_count == 1) {
                        IrValue *p2a = bits->def->operands[0];
                        if (p2a->def && p2a->def->op == IR_POINTER_TO_ADDRESS_OP &&
                            p2a->def->operand_count == 1 &&
                            p2a->def->operands[0]->def &&
                            p2a->def->operands[0]->def->op == IR_ADDRESS_TO_POINTER_OP) {
                            IrValue *root = strip_addr_chain(p2a->def->operands[0]->def->operands[0]);
                            if (is_local_alloc(root)) {
                                if (found && found != root) return NULL;
                                found = root;
                                continue;
                            }
                        }
                    }
                }
            }
        }
        int64_t z = 1;
        if (!is_int_lit(pb->last->operands[1], &z) || z != 0) {
            IrValue *outer_root = arr_root_of_base_rp_d(arg, depth + 1);
            if (!outer_root || (found && found != outer_root)) return NULL;
            found = outer_root;
        }
    }
    return found;
}

static IrValue *arr_root_of_base_rp(const IrValue *base_rp) {
    return arr_root_of_base_rp_d(base_rp, 0);
}

static IrValue *disjoint_arr_of_addr(const IrValue *v) {
    if (!v || !v->def) return NULL;
    if (v->def->op == IR_BEGIN_APPLY_OP && v->def->operand_count == 3 &&
        callee_is_symbol(v->def->operands[0], "$sSayxSiciM")) {
        IrValue *r = strip_addr_root(v->def->operands[2]);
        return is_local_alloc(r) ? r : NULL;
    }
    if (v->def->op == IR_INDEX_ADDR_OP && v->def->operand_count == 2 &&
        v->def->operands[0]->def && v->def->operands[0]->def->op == IR_POINTER_TO_ADDRESS_OP) {
        return arr_root_of_base_rp(v->def->operands[0]->def->operands[0]);
    }
    return NULL;
}

static bool addrs_disjoint(const IrValue *a, const IrValue *b) {
    if (!a || !b || a == b) return false;
    if (is_local_alloc(a) && (is_local_alloc(b) || is_func_param_addr(b))) return true;
    if (is_local_alloc(b) && is_func_param_addr(a)) return true;
    /* Element address inside a hoisted/modify local Array vs a different local alloc. */
    IrValue *ar = disjoint_arr_of_addr(a);
    if (ar && is_local_alloc(b) && ar != b) return true;
    IrValue *br = disjoint_arr_of_addr(b);
    if (br && is_local_alloc(a) && br != a) return true;
    return false;
}

static IrValue *strip_addr_root(IrValue *v) {
    for (uint32_t step = 0; step < 8 && v && v->def && v->def->op == IR_BEGIN_ACCESS_OP; step++) {
        if (v->def->operand_count != 1) break;
        v = v->def->operands[0];
    }
    return v;
}

static IrValue *strip_addr_chain(IrValue *v) {
    for (uint32_t step = 0; step < 12 && v && v->def; step++) {
        IrOp op = v->def->op;
        if ((op == IR_BEGIN_ACCESS_OP || op == IR_STRUCT_ELEMENT_ADDR_OP) &&
            v->def->operand_count >= 1) {
            v = v->def->operands[0];
            continue;
        }
        break;
    }
    return v;
}

static IrValue *strip_val_wraps(IrValue *v) {
    for (uint32_t step = 0; step < 12 && v && v->def; step++) {
        IrOp op = v->def->op;
        if ((op == IR_COPY_VALUE_OP || op == IR_BEGIN_BORROW_OP ||
             op == IR_MOVE_VALUE_OP || op == IR_UNCHECKED_OWNERSHIP_OP ||
             op == IR_STRUCT_EXTRACT_OP) && v->def->operand_count == 1) {
            v = v->def->operands[0];
            continue;
        }
        break;
    }
    return v;
}

/* Follows trivial wraps and loads from a single scalar alloc_stack slot. */
static IrValue *slot_of_loaded_int(IrValue *v) {
    v = strip_val_wraps(v);
    if (v && v->def && v->def->op == IR_LOAD_OP && v->def->operand_count == 1) {
        IrValue *ad = strip_addr_root(v->def->operands[0]);
        if (is_local_alloc(ad)) return ad;
    }
    return NULL;
}

static IrValue *emit_bi(IrB *b, const char *name, const Ty *res_ty,
                        IrValue *const *ops, uint32_t nops) {
    IrInst *ins = irb_inst(b, IR_BUILTIN_OP, ops, nops,
                           &(IrAttrs){.text = sv_from_cstr(name)}, &res_ty, 1);
    return ins && ins->result_count == 1 ? ins->results[0] : NULL;
}

static void detach_inst(IrInst *inst) {
    if (!inst || !inst->block) return;
    for (uint32_t k = 0; k < inst->operand_count; k++) {
        if (inst->operands[k] && inst->operands[k]->uses) inst->operands[k]->uses--;
    }
    IrBlock *bb = inst->block;
    if (inst->prev) inst->prev->next = inst->next;
    else bb->first = inst->next;
    if (inst->next) inst->next->prev = inst->prev;
    else bb->last = inst->prev;
    inst->prev = inst->next = NULL;
    inst->block = NULL;
}

static IrBlock *split_block_at(IrB *b, IrBlock *bb, IrInst *split_inst) {
    IrBlock *tail = irb_block(b);
    IrInst *prev = split_inst->prev;
    IrInst *orig_last = bb->last;
    tail->first = split_inst;
    tail->last = orig_last;
    split_inst->prev = NULL;
    for (IrInst *it = split_inst; it; it = it->next) it->block = tail;
    bb->last = prev;
    if (prev) prev->next = NULL;
    else bb->first = NULL;
    return tail;
}

static uint32_t collect_loops(IrFunc *f, Arena *arena, IrDom *dom, NatLoop *loops, uint32_t max_loops) {
    uint32_t bcap = f->block_count;
    uint32_t loop_count = 0;

    for (uint32_t bi = 0; bi < f->blocks.count && loop_count < max_loops; bi++) {
        IrBlock *tail = f->blocks.items[bi];
        if (!tail->last || !tail->last->at.succ_count) continue;
        for (uint32_t s = 0; s < tail->last->at.succ_count; s++) {
            IrBlock *hdr = tail->last->at.succs[s].block;
            if (!hdr || hdr == f->blocks.items[0] || !ir_dominates(dom, hdr, tail)) continue;

            NatLoop *nl = NULL;
            for (uint32_t li = 0; li < loop_count; li++) {
                if (loops[li].header == hdr) { nl = &loops[li]; break; }
            }
            if (!nl) {
                if (loop_count >= max_loops) break;
                nl = &loops[loop_count++];
                nl->header = hdr;
                nl->in_loop = ONE_NEW_N(arena, bool, bcap ? bcap : 1);
                nl->blocks = ONE_NEW_N(arena, IrBlock *, f->blocks.count);
                nl->block_count = 0;
                nl->in_loop[hdr->id] = true;
                nl->blocks[nl->block_count++] = hdr;
            }
            if (!nl->in_loop[tail->id]) {
                nl->in_loop[tail->id] = true;
                nl->blocks[nl->block_count++] = tail;
                for (uint32_t q = nl->block_count - 1; q < nl->block_count; q++) {
                    IrBlock *cur = nl->blocks[q];
                    if (cur == hdr) continue;
                    for (uint32_t p = 0; p < cur->preds.count; p++) {
                        IrBlock *pb = cur->preds.items[p];
                        if (!pb || pb->id >= bcap || nl->in_loop[pb->id]) continue;
                        if (!ir_dominates(dom, hdr, pb)) continue;
                        nl->in_loop[pb->id] = true;
                        nl->blocks[nl->block_count++] = pb;
                    }
                }
            }
        }
    }

    for (uint32_t a = 0; a < loop_count; a++) {
        for (uint32_t b = a + 1; b < loop_count; b++) {
            if (loops[b].block_count < loops[a].block_count) {
                NatLoop tmp = loops[a];
                loops[a] = loops[b];
                loops[b] = tmp;
            }
        }
    }
    return loop_count;
}

static IrBlock *ensure_preheader(IrFunc *f, Arena *arena, const NatLoop *loop, uint32_t bcap) {
    IrBlock *hdr = loop->header;
    uint32_t outside = 0;
    for (uint32_t p = 0; p < hdr->preds.count; p++) {
        IrBlock *pb = hdr->preds.items[p];
        if (is_in_loop(loop->in_loop, bcap, pb)) continue;
        if (!pb->last || !is_safe_edge_op(pb->last->op)) return NULL;
        outside++;
    }
    if (outside == 0) return NULL;

    SrcLoc loc = hdr->first ? hdr->first->loc : one_no_loc();
    IrB b = {.m = f->module, .f = f, .block = NULL, .loc = loc, .implicit = true};
    IrBlock *ph = irb_block(&b);

    uint32_t np = hdr->params.count;
    IrValue **ph_params = np ? ONE_NEW_N(arena, IrValue *, np) : NULL;
    for (uint32_t k = 0; k < np; k++) {
        IrValue *hp = hdr->params.items[k];
        ph_params[k] = irb_param(&b, ph, hp->ty, hp->is_addr, hp->own);
    }

    for (uint32_t p = 0; p < hdr->preds.count; p++) {
        IrBlock *pb = hdr->preds.items[p];
        if (is_in_loop(loop->in_loop, bcap, pb)) continue;
        IrInst *term = pb->last;
        for (uint32_t s = 0; s < term->at.succ_count; s++) {
            if (term->at.succs[s].block == hdr) term->at.succs[s].block = ph;
        }
    }

    irb_at(&b, ph);
    irb_br(&b, hdr, ph_params, np);
    return ph;
}

/* =========================================================================
 * Sub-pass A: hoist loop-invariant native + uniqueness checks for inline
 * lowered Swift.Array sites missed when the loop contains read-only calls.
 * ========================================================================= */

typedef struct GuardedSite {
    IrBlock *bb;
    IrBlock *uniq_bb;
    IrBlock *fast_bb;
    IrBlock *slow_bb;
    IrValue *raw_addr;
    const Dcl *chain_fields[4];
    uint32_t chain_n;
    IrValue *bits_val;
    IrValue *arr_root;
    IrValue *idx_w;
    IrInst *count_load;
    IrInst *oob_cmp;
    IrInst *oob_fail;
    IrInst *base_rp;
    IrInst *elem_store;
    bool need_unique;
} GuardedSite;

typedef struct HoistGroup {
    IrValue *arr_root;
    const Dcl *chain_fields[4];
    uint32_t chain_n;
    bool need_unique;
    IrValue *hoisted_base;
    IrValue *hoisted_count;
} HoistGroup;

static bool same_array_path(const HoistGroup *group, const GuardedSite *site) {
    return group->arr_root == site->arr_root && group->chain_n == site->chain_n &&
           !memcmp(group->chain_fields, site->chain_fields, site->chain_n * sizeof(const Dcl *));
}

static bool match_is_nonnative_cond(const IrInst *term, IrValue **bits_out) {
    if (!term || term->op != IR_COND_BR_OP || !term->operand_count) return false;
    IrValue *cond = term->operands[0];
    if (!cond->def || !is_bi(cond->def, "or_Int1") || cond->def->operand_count != 2) return false;
    IrValue *a = cond->def->operands[0], *b = cond->def->operands[1];
    if (!a->def || !b->def) return false;

    IrInst *has_tag = NULL, *is_null = NULL;
    if (is_bi(a->def, "cmp_ne_Int64") && is_bi(b->def, "cmp_eq_Int64")) {
        has_tag = a->def; is_null = b->def;
    } else if (is_bi(b->def, "cmp_ne_Int64") && is_bi(a->def, "cmp_eq_Int64")) {
        has_tag = b->def; is_null = a->def;
    } else {
        return false;
    }
    int64_t z0 = 1, z1 = 1;
    if (has_tag->operand_count != 2 || is_null->operand_count != 2) return false;
    if (!is_int_lit(has_tag->operands[1], &z0) || z0 != 0) return false;
    if (!is_int_lit(is_null->operands[1], &z1) || z1 != 0) return false;

    IrValue *bits = is_null->operands[0];
    IrValue *flags = has_tag->operands[0];
    if (!flags->def || !is_bi(flags->def, "and_Int64") || flags->def->operand_count != 2)
        return false;
    int64_t mask = 0;
    if (!is_int_lit(flags->def->operands[1], &mask) || mask != k_nonnative_mask) return false;
    if (flags->def->operands[0] != bits) return false;
    if (bits_out) *bits_out = bits;
    return true;
}

static bool match_fast_bounds_block(IrBlock *fast_bb, IrValue *bits, GuardedSite *gs) {
    IrInst *ptr_mask = NULL, *ptr_cast = NULL, *cnt_rp = NULL, *cnt_ad = NULL;
    IrInst *cnt_ld = NULL, *oob_cmp = NULL, *oob_fail = NULL, *base_rp = NULL;
    IrInst *elem_ad = NULL, *elem_store = NULL;
    for (IrInst *i = fast_bb->first; i; i = i->next) {
        if (!ptr_mask && is_bi(i, "and_Int64") && i->operand_count == 2) {
            int64_t m = 0;
            if (i->operands[0] == bits && is_int_lit(i->operands[1], &m) && m == k_bridge_ptr_mask)
                ptr_mask = i;
        } else if (ptr_mask && !ptr_cast && is_bi(i, "inttoptr_RawPointer") &&
                   i->operand_count == 1 && i->operands[0] == ptr_mask->results[0]) {
            ptr_cast = i;
        } else if (ptr_cast && !cnt_rp && i->op == IR_INDEX_RAW_POINTER_OP && i->operand_count == 2) {
            int64_t off = 0;
            if (i->operands[0] == ptr_cast->results[0] && is_int_lit(i->operands[1], &off) &&
                off == k_array_count_offset) {
                cnt_rp = i;
            }
        } else if (cnt_rp && !cnt_ad && i->op == IR_POINTER_TO_ADDRESS_OP &&
                   i->operand_count == 1 && i->operands[0] == cnt_rp->results[0]) {
            cnt_ad = i;
        } else if (cnt_ad && !cnt_ld && i->op == IR_LOAD_OP &&
                   i->operand_count == 1 && i->operands[0] == cnt_ad->results[0]) {
            cnt_ld = i;
        } else if (cnt_ld && !oob_cmp && is_bi(i, "cmp_uge_Int64") &&
                   i->operand_count == 2 && i->operands[1] == cnt_ld->results[0]) {
            oob_cmp = i;
        } else if (oob_cmp && !oob_fail && i->op == IR_COND_FAIL_OP &&
                   i->operand_count == 1 && i->operands[0] == oob_cmp->results[0]) {
            oob_fail = i;
        } else if (ptr_cast && !base_rp && i->op == IR_INDEX_RAW_POINTER_OP && i->operand_count == 2) {
            int64_t off = 0;
            if (i->operands[0] == ptr_cast->results[0] && is_int_lit(i->operands[1], &off) &&
                off == k_array_elem_offset) {
                base_rp = i;
            }
        } else if (base_rp && !elem_ad && i->op == IR_INDEX_ADDR_OP && i->operand_count == 2) {
            elem_ad = i;
        } else if (elem_ad && !elem_store && i->op == IR_STORE_OP &&
                   i->operand_count == 2 && i->operands[1] == elem_ad->results[0]) {
            elem_store = i;
        }
    }
    if (!ptr_mask || !cnt_ld || !oob_cmp || !oob_fail || !base_rp) return false;
    if (cnt_ld->results[0]->uses != 1 || oob_cmp->results[0]->uses != 1) return false;
    gs->count_load = cnt_ld;
    gs->oob_cmp = oob_cmp;
    gs->oob_fail = oob_fail;
    gs->base_rp = base_rp;
    gs->idx_w = oob_cmp->operands[0];
    gs->elem_store = elem_store;
    return true;
}

static bool record_field_chain_addr(IrValue *raw_addr, IrValue **root_out,
                                    const Dcl *fields[4], uint32_t *n_out) {
    const Dcl *rev[4];
    uint32_t n = 0;
    IrValue *cur = raw_addr;
    while (cur && cur->def) {
        if (cur->def->op == IR_BEGIN_ACCESS_OP && cur->def->operand_count == 1) {
            if (cur->def->at.flags & IR_F_DYNAMIC) return false;
            cur = cur->def->operands[0];
            continue;
        }
        if (n < 4 && cur->def->op == IR_STRUCT_ELEMENT_ADDR_OP && cur->def->operand_count == 1 &&
            cur->def->at.decl) {
            rev[n++] = cur->def->at.decl;
            cur = cur->def->operands[0];
            continue;
        }
        break;
    }
    if (!n || !is_local_alloc(cur)) return false;
    for (uint32_t k = 0; k < n; k++) fields[k] = rev[n - 1 - k];
    *n_out = n;
    *root_out = cur;
    return true;
}

/* Verify that an alloc_stack slot is never modified or escaped after its
 * single initialization so reloading it at a loop preheader cannot observe
 * a later COW mutation instead of an earlier snapshot load. */
static bool lfp_slot_is_readonly(const IrFunc *f, const IrValue *slot) {
    if (!f || !is_local_alloc(slot)) return false;
    const IrValue *wl[64];
    uint32_t wn = 0, inits = 0;
    wl[wn++] = slot;
    for (uint32_t wi = 0; wi < wn; wi++) {
        const IrValue *cur = wl[wi];
        for (uint32_t b = 0; b < f->blocks.count; b++) {
            for (const IrInst *it = f->blocks.items[b]->first; it; it = it->next) {
                for (uint32_t k = 0; k < it->operand_count; k++) {
                    if (it->operands[k] != cur) continue;
                    switch (it->op) {
                    case IR_STORE_OP:
                        if (cur != slot || k != 1 || !(it->at.flags & IR_F_INIT) || ++inits > 1)
                            return false;
                        break;
                    case IR_COPY_ADDR_OP:
                        if (k == 1) {
                            if (cur != slot || !(it->at.flags & IR_F_INIT) || ++inits > 1)
                                return false;
                        } else if (k == 0) {
                            if (it->at.flags & IR_F_TAKE) return false;
                        } else {
                            return false;
                        }
                        break;
                    case IR_LOAD_OP:
                    case IR_LOAD_BORROW_OP:
                        if (k != 0 || (it->at.flags & IR_F_TAKE)) return false;
                        break;
                    case IR_BEGIN_ACCESS_OP:
                        if (k != 0 || it->at.number != IR_ACCESS_READ || it->result_count != 1 ||
                            wn >= 64) return false;
                        wl[wn++] = it->results[0];
                        break;
                    case IR_STRUCT_ELEMENT_ADDR_OP:
                    case IR_ADDRESS_TO_POINTER_OP:
                    case IR_POINTER_TO_ADDRESS_OP:
                        if (k != 0 || it->result_count != 1 || wn >= 64) return false;
                        wl[wn++] = it->results[0];
                        break;
                    case IR_END_ACCESS_OP:
                    case IR_DESTROY_ADDR_OP:
                    case IR_DEALLOC_STACK_OP:
                    case IR_DEBUG_VALUE_OP:
                    case IR_FIX_LIFETIME_OP:
                        break;
                    default:
                        return false;
                    }
                }
            }
        }
    }
    return true;
}

static bool record_field_chain_val(const IrFunc *f, IrValue *bits, IrValue **root_out,
                                   const Dcl *fields[4], uint32_t *n_out) {
    if (!bits->def || !is_bi(bits->def, "castBitPatternFromBridgeObject") ||
        bits->def->operand_count != 1) {
        return false;
    }
    const Dcl *rev[4];
    uint32_t n = 0;
    bool crossed_load = false, direct = true;
    IrValue *cur = bits->def->operands[0];
    while (cur && cur->def && n < 4) {
        IrOp op = cur->def->op;
        if (op == IR_STRUCT_EXTRACT_OP && cur->def->operand_count == 1 && cur->def->at.decl) {
            rev[n++] = cur->def->at.decl;
            cur = cur->def->operands[0];
            continue;
        }
        if ((op == IR_COPY_VALUE_OP || op == IR_BEGIN_BORROW_OP || op == IR_MOVE_VALUE_OP ||
             op == IR_UNCHECKED_OWNERSHIP_OP || op == IR_LOAD_OP || op == IR_LOAD_BORROW_OP ||
             op == IR_BEGIN_ACCESS_OP) && cur->def->operand_count == 1) {
            if (op != IR_BEGIN_BORROW_OP || n != 3) direct = false;
            if (op == IR_LOAD_OP || op == IR_LOAD_BORROW_OP) crossed_load = true;
            cur = cur->def->operands[0];
            if (is_local_alloc(cur)) break;
            continue;
        }
        break;
    }
    /* A value parameter is an immutable snapshot. Only look through a direct
     * projection or borrow of it, never through a reload of mutable storage. */
    bool param = direct && n == 3 && cur && !cur->is_addr && !cur->def &&
                 is_swift_struct(cur->ty, "Array");
    if (!n || (!param && !is_local_alloc(cur))) return false;
    if (crossed_load && !lfp_slot_is_readonly(f, cur)) return false;
    for (uint32_t k = 0; k < n; k++) fields[k] = rev[n - 1 - k];
    *n_out = n;
    *root_out = cur;
    return true;
}

/* A direct field projection can use either a borrowed record or a borrow
 * of the field address. No copy or earlier snapshot may be crossed. */
static bool borrowed_array_field(GuardedSite *s) {
    IrInst *cast = s->bits_val->def;
    if (!is_bi(cast, "castBitPatternFromBridgeObject")) return false;
    IrValue *v = cast->operands[0];
    for (uint32_t k = 3; k; --k) {
        if (!v->def || v->def->op != IR_STRUCT_EXTRACT_OP) return false;
        s->chain_fields[k] = v->def->at.decl;
        v = v->def->operands[0];
    }
    if (!is_swift_struct(v->ty, "Array") || !v->def) return false;
    if (v->def->op == IR_STRUCT_EXTRACT_OP) {
        s->chain_fields[0] = v->def->at.decl;
        v = v->def->operands[0];
        if (v->def && v->def->op == IR_LOAD_BORROW_OP && v->def->block == s->bb)
            v = strip_addr_root(v->def->operands[0]);
    } else if (v->def->op == IR_LOAD_BORROW_OP && v->def->block == s->bb) {
        IrInst *addr = strip_addr_root(v->def->operands[0])->def;
        if (!addr || addr->op != IR_STRUCT_ELEMENT_ADDR_OP) return false;
        s->chain_fields[0] = addr->at.decl;
        v = strip_addr_root(addr->operands[0]);
    } else return false;
    if (v->is_addr && !is_local_alloc(v)) return false;
    s->arr_root = v;
    s->chain_n = 4;
    return true;
}

static bool match_guarded_site(IrBlock *bb, const NatLoop *nl, uint32_t bcap, GuardedSite *out) {
    if (!bb || !bb->last) return false;
    IrValue *bits = NULL;
    if (bb->last->operand_count != 1 || !match_is_nonnative_cond(bb->last, &bits)) return false;
    if (bb->last->at.succ_count != 2) return false;

    IrBlock *slow_bb = bb->last->at.succs[0].block;
    IrBlock *next_bb = bb->last->at.succs[1].block;
    if (!is_in_loop(nl->in_loop, bcap, slow_bb) || !is_in_loop(nl->in_loop, bcap, next_bb))
        return false;
    if (slow_bb->params.count || next_bb->params.count) return false;

    IrBlock *uniq_bb = NULL, *fast_bb = NULL;
    IrValue *raw_addr = NULL;
    if (next_bb->last && next_bb->last->op == IR_COND_BR_OP &&
        next_bb->last->at.succ_count == 2 &&
        next_bb->last->at.succs[1].block == slow_bb &&
        next_bb->last->operands[0]->def &&
        next_bb->last->operands[0]->def->op == IR_IS_UNIQUE_OP &&
        next_bb->last->operands[0]->def->operand_count == 1) {
        uniq_bb = next_bb;
        fast_bb = next_bb->last->at.succs[0].block;
        raw_addr = next_bb->last->operands[0]->def->operands[0];
        if (!is_in_loop(nl->in_loop, bcap, fast_bb) || fast_bb->params.count) return false;
    } else {
        fast_bb = next_bb;
    }
    if (fast_bb->preds.count != 1) return false;

    memset(out, 0, sizeof *out);
    out->bb = bb;
    out->uniq_bb = uniq_bb;
    out->fast_bb = fast_bb;
    out->slow_bb = slow_bb;
    out->raw_addr = raw_addr;
    out->bits_val = bits;
    out->need_unique = (uniq_bb != NULL);

    if (!match_fast_bounds_block(fast_bb, bits, out)) return false;
    if (value_def_block(out->idx_w) == fast_bb) return false;

    if (raw_addr) {
        if (!record_field_chain_addr(raw_addr, &out->arr_root, out->chain_fields, &out->chain_n))
            return false;
    } else if (!borrowed_array_field(out) &&
               !record_field_chain_val(bb->func, bits, &out->arr_root, out->chain_fields, &out->chain_n)) {
        return false;
    }
    return true;
}

/* Once a native representation is known, the tag test may disappear.
 * Keep the same checks on the modifying accessor and the projected record
 * as for a two-stage guard. Only the uniqueness test remains at this site. */
static bool match_native_store(IrBlock *bb, const NatLoop *nl, uint32_t cap, uint32_t depth,
                               GuardedSite *s) {
    IrInst *br = bb->last;
    if (!br || br->op != IR_COND_BR_OP || br->operand_count != 1 || br->at.succ_count != 2)
        return false;
    IrInst *u = br->operands[0]->def;
    if (!u || u->op != IR_IS_UNIQUE_OP || u->operand_count != 1 || u != br->prev ||
        br->operands[0]->uses != 1 || !u->prev || u->prev->op != IR_LOAD_OP ||
        !(u->prev->at.flags & IR_F_TRIVIAL)) return false;
    IrBlock *fast = br->at.succs[0].block, *slow = br->at.succs[1].block;
    if (fast == slow || fast->params.count || slow->params.count || fast->preds.count != 1 ||
        slow->preds.count != 1 || !is_in_loop(nl->in_loop, cap, fast) ||
        !is_in_loop(nl->in_loop, cap, slow)) return false;
    *s = (GuardedSite){.bb = bb, .uniq_bb = bb, .fast_bb = fast, .slow_bb = slow,
                       .raw_addr = u->operands[0], .bits_val = u->prev->results[0], .need_unique = true};
    return record_field_chain_addr(s->raw_addr, &s->arr_root, s->chain_fields, &s->chain_n) &&
           s->chain_n == depth && match_fast_bounds_block(fast, s->bits_val, s) && s->elem_store &&
           value_def_block(s->idx_w) != fast;
}

static bool is_readonly_array_call(const IrInst *i, IrValue **arr_root_out) {
    if (i->op != IR_APPLY_OP || i->operand_count < 2) return false;
    IrValue *arr_op = NULL;
    if (callee_is_symbol(i->operands[0], "$sSayxSicig")) {
        if (i->result_count == 0 && i->operand_count == 4) arr_op = i->operands[3];
        else if (i->result_count == 1 && i->operand_count == 3) arr_op = i->operands[2];
        else return false;
    } else if (callee_is_symbol(i->operands[0], "$sSa5countSivg") &&
               i->result_count == 1 && i->operand_count == 2) {
        arr_op = i->operands[1];
    } else {
        return false;
    }
    if (arr_root_out) {
        IrValue *v = arr_op;
        for (uint32_t s = 0; s < 12 && v && v->def; s++) {
            IrOp op = v->def->op;
            if ((op == IR_BEGIN_ACCESS_OP || op == IR_COPY_VALUE_OP ||
                 op == IR_BEGIN_BORROW_OP || op == IR_MOVE_VALUE_OP ||
                 op == IR_UNCHECKED_OWNERSHIP_OP || op == IR_LOAD_OP ||
                 op == IR_LOAD_BORROW_OP) && v->def->operand_count == 1) {
                v = v->def->operands[0];
                continue;
            }
            break;
        }
        *arr_root_out = v;
    }
    return true;
}

static bool is_disjoint_array_mut_call(const IrInst *i, const IrValue *ro_root) {
    if (!is_local_alloc(ro_root)) return false;
    IrValue *arr_op = NULL;
    if (i->op == IR_APPLY_OP && callee_is_symbol(i->operands[0], "$sSayxSicis") &&
        i->result_count == 0 && i->operand_count == 4) {
        arr_op = i->operands[3];
    } else if (i->op == IR_BEGIN_APPLY_OP && callee_is_symbol(i->operands[0], "$sSayxSiciM") &&
               i->operand_count == 3) {
        arr_op = i->operands[2];
    } else if (i->op == IR_END_APPLY_OP && i->operand_count == 1 &&
               i->operands[0]->def && i->operands[0]->def->op == IR_BEGIN_APPLY_OP &&
               callee_is_symbol(i->operands[0]->def->operands[0], "$sSayxSiciM") &&
               i->operands[0]->def->operand_count == 3) {
        arr_op = i->operands[0]->def->operands[2];
    } else {
        return false;
    }
    IrValue *mut_root = strip_addr_root(arr_op);
    return is_local_alloc(mut_root) && addrs_disjoint(ro_root, mut_root);
}

static void unlink_inst(IrInst *inst) {
    if (!inst || !inst->block) return;
    IrBlock *bb = inst->block;
    if (inst->prev) inst->prev->next = inst->next;
    else bb->first = inst->next;
    if (inst->next) inst->next->prev = inst->prev;
    else bb->last = inst->prev;
    inst->prev = inst->next = NULL;
    inst->block = NULL;
}

static void append_inst_raw(IrBlock *bb, IrInst *inst) {
    inst->block = bb;
    inst->prev = bb->last;
    inst->next = NULL;
    if (bb->last) bb->last->next = inst;
    else bb->first = inst;
    bb->last = inst;
}

static bool is_fp_struct_ty(OneCx *cx, const Ty *ty, const char **bi_name_out, const Dcl **fld_out) {
    if (!ty || !cx) return false;
    const char *bname = NULL;
    if (is_swift_struct(ty, "Double")) bname = "FPIEEE64";
    else if (is_swift_struct(ty, "Float")) bname = "FPIEEE32";
    else return false;
    const Dcl *fld = NULL;
    if (!find_single_field(cx, ty, &fld)) return false;
    const Ty *bi_ty = ty_builtin(cx, bname);
    if (!bi_ty || ty_of_member(cx, ty, fld, NULL) != bi_ty) return false;
    if (bi_name_out) *bi_name_out = bname;
    if (fld_out) *fld_out = fld;
    return true;
}

static IrValue *emit_bi_before(IrFunc *f, IrInst *before, const char *name, const Ty *res_ty,
                               IrValue *const *ops, uint32_t nops) {
    IrInst *ins = ir_insert_before(before, IR_BUILTIN_OP, ops, nops,
                                   &(IrAttrs){.text = sv_from_cstr(name)}, &res_ty, 1);
    (void)f;
    return ins && ins->result_count == 1 ? ins->results[0] : NULL;
}

static bool replace_single_value(IrFunc *f, Arena *arena, IrValue *old_v, IrValue *new_v) {
    if (!f || !old_v || !new_v || old_v->id >= f->value_count) return false;
    uint32_t vc = f->value_count;
    IrValue **by = ONE_NEW_N(arena, IrValue *, vc ? vc : 1);
    by[old_v->id] = new_v;
    ir_replace_uses(f, by);
    return true;
}

static bool match_const_fp_rounding_rule(const IrInst *call, const IrValue *rule_a,
                                         const char **stem_out) {
    if (!call || !rule_a || !stem_out) return false;
    const Dcl *case_decl = NULL;
    if (!rule_a->is_addr) {
        if (rule_a->def && rule_a->def->op == IR_ENUM_OP && rule_a->def->at.decl)
            case_decl = rule_a->def->at.decl;
    } else {
        /* Walk backward in the same block to find the latest write to rule_a. */
        const IrValue *root = strip_addr_root((IrValue *)rule_a);
        for (const IrInst *p = call->prev; p; p = p->prev) {
            if (p->op == IR_INJECT_ENUM_ADDR_OP && p->operand_count == 1 &&
                strip_addr_root(p->operands[0]) == root && p->at.decl) {
                case_decl = p->at.decl;
                break;
            }
            if (p->op == IR_STORE_OP && p->operand_count == 2 &&
                strip_addr_root(p->operands[1]) == root) {
                const IrValue *sv = p->operands[0];
                if (sv && sv->def && sv->def->op == IR_ENUM_OP && sv->def->at.decl)
                    case_decl = sv->def->at.decl;
                break;
            }
            if (p->op == IR_COPY_ADDR_OP && p->operand_count == 2 &&
                strip_addr_root(p->operands[1]) == root) {
                return false;
            }
            if (ir_may_call(p) || ir_may_suspend(p) || ir_may_yield(p)) {
                bool touches = false;
                for (uint32_t k = 0; k < p->operand_count; k++) {
                    if (strip_addr_root(p->operands[k]) == root) { touches = true; break; }
                }
                if (touches) return false;
            }
        }
    }
    if (!case_decl || !case_decl->name.ptr) return false;
    StrView nm = case_decl->name;
    if (sv_eq_cstr(nm, "toNearestOrAwayFromZero")) { *stem_out = "int_round"; return true; }
    if (sv_eq_cstr(nm, "toNearestOrEven"))         { *stem_out = "int_rint";  return true; }
    if (sv_eq_cstr(nm, "up"))                      { *stem_out = "int_ceil";  return true; }
    if (sv_eq_cstr(nm, "down"))                    { *stem_out = "int_floor"; return true; }
    if (sv_eq_cstr(nm, "towardZero"))              { *stem_out = "int_trunc"; return true; }
    return false;
}

typedef struct BufferFields {
    const Ty *ptr, *elem;
    const Dcl *position, *count, *raw, *word, *some, *none;
} BufferFields;

static bool buffer_optional(OneCx *cx, const Ty *ty, const Dcl **some, const Dcl **none) {
    DclList cases;
    if (!ty || !ty_is(ty, TY_NOMINAL) || ty->as.nominal.arg_count != 1 ||
        !sv_eq_cstr(ty_decl(ty)->name, "Optional") ||
        !dcl_cases(cx, ty_decl(ty), &cases) || cases.count != 2) return false;
    *some = *none = NULL;
    for (uint32_t k = 0; k < cases.count; ++k) {
        if (sv_eq_cstr(cases.items[k]->name, "some")) *some = cases.items[k];
        if (sv_eq_cstr(cases.items[k]->name, "none")) *none = cases.items[k];
    }
    return *some && *none;
}

/* Resolve the concrete representation before specialization obscures the
 * iterator operations. A nil position denotes an empty buffer. */
static bool buffer_fields(OneCx *cx, const Ty *buf, BufferFields *out) {
    if (!is_swift_struct(buf, "UnsafeBufferPointer") || buf->as.nominal.arg_count != 1)
        return false;
    DclList fields;
    if (!dcl_fields(cx, ty_decl(buf), &fields) || fields.count != 2) return false;
    out->position = fields.items[0];
    out->count = fields.items[1];
    if (!sv_eq_cstr(out->position->name, "_position") || !sv_eq_cstr(out->count->name, "count"))
        return false;
    const Ty *opt = ty_of_member(cx, buf, out->position, NULL);
    const Ty *count = ty_of_member(cx, buf, out->count, NULL);
    if (!buffer_optional(cx, opt, &out->some, &out->none) ||
        !is_swift_struct(count, "Int") || !find_single_field(cx, count, &out->word) ||
        !is_builtin_ty(ty_of_member(cx, count, out->word, NULL), "Int64")) return false;
    out->ptr = opt->as.nominal.args[0];
    out->elem = buf->as.nominal.args[0];
    const TlInfo *info = tl_info(cx, out->elem, NULL);
    return is_swift_struct(out->ptr, "UnsafePointer") &&
           out->ptr->as.nominal.arg_count == 1 && out->ptr->as.nominal.args[0] == out->elem &&
           find_single_field(cx, out->ptr, &out->raw) &&
           is_builtin_ty(ty_of_member(cx, out->ptr, out->raw, NULL), "RawPointer") &&
           info && info->fixed && info->is.known && info->is.trivial && !info->is.address_only &&
           info->stride && !info->addressable;
}

static bool plain_jump_to(const IrBlock *from, const IrBlock *to) {
    return from->last && from->last->op == IR_BR_OP && from->last->operand_count == 0 &&
           from->last->at.succs[0].block == to;
}

/* Expose a counted loop instead of building and unpacking an optional element
 * on every iteration. Only remove a private iterator with exactly one next,
 * its initializing store and its final deallocation. The body is unchanged. */
static bool lower_buffer_iteration(IrModule *m, IrFunc *f, IrInst *make) {
    if (make->op != IR_APPLY_OP || make->operand_count != 2 || make->result_count != 1 ||
        !callee_is_symbol(make->operands[0], "$sSR12makeIteratorSR0B0Vyx_GyF") ||
        make->results[0]->uses != 1 || (make->at.flags & IR_F_AWAIT)) return false;
    IrBlock *pre = make->block;
    IrInst *store = make->next;
    if (!store || store->op != IR_STORE_OP || !(store->at.flags & IR_F_TRIVIAL) ||
        store->operands[0] != make->results[0] || store->next != pre->last ||
        pre->last->op != IR_BR_OP || pre->last->operand_count) return false;
    IrValue *iter = store->operands[1], *buf = make->operands[1];
    if (!is_local_alloc(iter) || iter->def->block != pre || iter->uses != 3 ||
        buf->is_addr || buf->own != IR_NONE) return false;
    IrBlock *head = pre->last->at.succs[0].block;
    ir_preds(f);
    if (head->params.count || head->preds.count != 2 || head == pre) return false;
    IrInst *ref = head->first, *tmp = ref ? ref->next : NULL;
    IrInst *next = tmp ? tmp->next : NULL, *load = next ? next->next : NULL;
    IrInst *pop = load ? load->next : NULL, *sw = head->last;
    if (!pop || ref->op != IR_FUNCTION_REF_OP || ref->results[0]->uses != 1 ||
        !callee_is_symbol(ref->results[0], "$sSR8IteratorV4nextxSgyF") ||
        tmp->op != IR_ALLOC_STACK_OP || tmp->results[0]->uses != 3 ||
        next->op != IR_APPLY_OP || next->operand_count != 3 || next->result_count ||
        next->operands[0] != ref->results[0] || next->operands[1] != tmp->results[0] ||
        next->operands[2] != iter || (next->at.flags & IR_F_AWAIT) ||
        load->op != IR_LOAD_OP || !(load->at.flags & IR_F_TRIVIAL) ||
        load->operands[0] != tmp->results[0] || load->results[0]->uses != 1 ||
        pop->op != IR_DEALLOC_STACK_OP || pop->operands[0] != tmp->results[0] ||
        pop->next != sw || sw->op != IR_SWITCH_ENUM_OP || sw->at.case_count != 2 ||
        sw->operand_count != 1 || sw->operands[0] != load->results[0]) return false;

    BufferFields fields = {0};
    if (!buffer_fields(m->cx, buf->ty, &fields)) return false;
    const Ty *opt = load->results[0]->ty;
    const Dcl *present, *absent;
    if (!buffer_optional(m->cx, opt, &present, &absent) ||
        opt->as.nominal.args[0] != fields.elem) return false;
    uint32_t some = sw->at.cases[0].decl == present ? 0 : 1;
    if (sw->at.cases[some].decl != present || sw->at.cases[1 - some].decl != absent)
        return false;
    IrBlock *body = sw->at.succs[some].block, *exit = sw->at.succs[1 - some].block;
    if (body == pre || body->preds.count != 1 || body->params.count != 1 ||
        body->params.items[0]->ty != fields.elem || !plain_jump_to(body, head) ||
        exit->params.count || exit->preds.count != 1) return false;
    IrInst *end = exit->first;
    if (end && end->op == IR_BR_OP && !end->operand_count)
        end = end->at.succs[0].block->first;
    if (!end || end->op != IR_DEALLOC_STACK_OP || end->operands[0] != iter) return false;

    IrB b = {.m = m, .f = f, .block = pre, .loc = make->loc, .implicit = true};
    const Ty *word = ty_builtin(m->cx, "Int64");
    IrBlock *start = irb_block(&b), *read = irb_block(&b);
    IrValue *ptr = irb_param(&b, start, fields.ptr, false, IR_NONE);
    IrValue *iv = irb_param(&b, head, word, false, IR_NONE);
    ir_remove(pre->last);
    ir_remove(store);
    ir_remove(make);
    ir_remove(end);
    ir_remove(sw);
    ir_remove(pop);
    ir_remove(load);
    ir_remove(next);
    ir_remove(tmp);
    ir_remove(ref);
    ir_remove(iter->def);
    ir_remove(body->last);
    IrValue *pos = irb_field(&b, buf, fields.position);
    irb_switch_enum(&b, pos, (IrCase[]){{.decl = fields.some}, {.decl = fields.none}},
                    (IrBlock *[]){start, exit}, 2);
    irb_at(&b, start);
    IrValue *base = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, irb_field(&b, ptr, fields.raw), fields.elem);
    IrValue *limit = irb_field(&b, irb_field(&b, buf, fields.count), fields.word);
    IrValue *zero = irb_int(&b, word, 0);
    irb_br(&b, head, &zero, 1);
    irb_at(&b, head);
    IrValue *more = emit_bi(&b, "cmp_ult_Int64", ty_builtin(m->cx, "Int1"),
                            (IrValue *[]){iv, limit}, 2);
    irb_cond_br(&b, more, read, exit);
    irb_at(&b, read);
    IrValue *elem = irb_load(&b, irb_index_addr(&b, base, iv), IR_F_TRIVIAL);
    irb_br(&b, body, &elem, 1);
    irb_at(&b, body);
    IrValue *one = irb_int(&b, word, 1);
    IrValue *inc = emit_bi(&b, "add_Int64", word, (IrValue *[]){iv, one}, 2);
    irb_br(&b, head, &inc, 1);
    return true;
}

static bool lower_slice_load(IrModule *m, IrFunc *f, IrInst *call);
static bool version_swap(IrModule *m, IrFunc *f, Arena *arena, IrInst *call, bool early);

/* =========================================================================
 * Sub-pass 0: lower concrete Double/Float stdlib calls and witness-dispatched
 * comparisons directly to exact IEEE-754 builtins (fsqrt, fcmp, sitofp,
 * frint*, copysign, fma).
 * ========================================================================= */

bool ir_opt_fp_intrinsics(IrModule *m, IrFunc *f, Arena *arena, bool early) {
    bool changed = false;
    ONE_VEC(IrInst *) slices = {0}, swaps = {0};
    bool speed = early && m->cx->options && m->cx->options->optimize == ONE_LEVEL_SPEED &&
                 !m->cx->options->debug_variables && f->sig && f->sig->coro == IR_CORO_NONE && !f->sig->async;
    if (speed) {
        for (uint32_t k = 0; k < f->blocks.count; ++k) {
            IrInst *term = f->blocks.items[k]->last;
            if (term && term->op == IR_BR_OP && term->prev && term->prev->prev &&
                lower_buffer_iteration(m, f, term->prev->prev)) changed = true;
        }
        if (changed) ir_preds(f);
    }
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    const Ty *i64_ty = ty_builtin(m->cx, "Int64");
    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        IrBlock *bb = f->blocks.items[bi];
        for (IrInst *i = bb->first; i; ) {
            IrInst *next = i->next;
            if (i->op != IR_APPLY_OP || i->operand_count < 2 || !i->operands[0]->def) {
                i = next;
                continue;
            }
            const IrInst *cdef = i->operands[0]->def;

            if (early && i->operand_count == 4 && cdef->op == IR_FUNCTION_REF_OP &&
                cdef->at.func && cdef->at.func->decl && sv_eq_cstr(cdef->at.func->decl->name, "swapAt"))
                *ONE_PUSH(arena, &swaps) = i;

            if (speed && i->operand_count == 4 && !i->result_count && !(i->at.flags & IR_F_AWAIT) &&
                callee_is_symbol(i->operands[0], "$ss4SIMDPsEyxqd__cSTRd__7ElementQyd__6ScalarRtzlufC"))
                *ONE_PUSH(arena, &slices) = i;

            /* Case 1: FloatingPoint.squareRoot() -> exact IEEE-754 fsqrt. */
            if (i->result_count == 0 && i->operand_count == 3 &&
                (callee_is_symbol(i->operands[0], "$sSFsE10squareRootxyF") ||
                 (cdef->op == IR_WITNESS_METHOD_OP && cdef->at.decl &&
                  sv_eq_cstr(cdef->at.decl->name, "squareRoot") &&
                  cdef->at.ty == i->operands[1]->ty &&
                  (!cdef->at.decl->parent ||
                   sv_eq_cstr(cdef->at.decl->parent->name, "FloatingPoint"))))) {
                IrValue *out_a = i->operands[1];
                IrValue *in_a = i->operands[2];
                const char *fp_name = NULL;
                const Dcl *fp_fld = NULL;
                if (out_a->is_addr && in_a->is_addr && out_a->ty == in_a->ty &&
                    is_fp_struct_ty(m->cx, out_a->ty, &fp_name, &fp_fld)) {
                    const Ty *fp_bi_ty = ty_builtin(m->cx, fp_name);
                    char bname[32];
                    snprintf(bname, sizeof bname, "int_sqrt_%s", fp_name);
                    /* Fast path: store %v to %in_a; apply squareRoot(%out_a, %in_a); load %out_a
                     * avoids creating stack loads/stores that block loop chain versioning. */
                    if (i->prev && i->prev->op == IR_STORE_OP && i->prev->operand_count == 2 &&
                        i->prev->operands[1] == in_a &&
                        i->next && i->next->op == IR_LOAD_OP && i->next->operand_count == 1 &&
                        i->next->operands[0] == out_a && i->next->result_count == 1 &&
                        in_a->def && in_a->def->op == IR_ALLOC_STACK_OP &&
                        out_a->def && out_a->def->op == IR_ALLOC_STACK_OP && fp_bi_ty) {
                        IrInst *st_in = i->prev;
                        IrInst *ld_out = i->next;
                        IrValue *in_val = st_in->operands[0];
                        IrInst *ex = ir_insert_before(i, IR_STRUCT_EXTRACT_OP, &in_val, 1,
                                                      &(IrAttrs){.decl = fp_fld}, NULL, 0);
                        IrValue *sq = ex && ex->result_count == 1
                            ? emit_bi_before(f, i, bname, fp_bi_ty, ex->results, 1) : NULL;
                        IrInst *wr = sq ? ir_insert_before(i, IR_STRUCT_OP, &sq, 1,
                                                           &(IrAttrs){.ty = out_a->ty}, NULL, 0) : NULL;
                        if (wr && wr->result_count == 1) {
                            replace_single_value(f, arena, ld_out->results[0], wr->results[0]);
                            IrInst *after = ld_out->next;
                            detach_inst(ld_out);
                            detach_inst(i);
                            detach_inst(st_in);
                            /* Only detach alloc_stacks if their only remaining uses are dealloc_stack. */
                            changed = true;
                            i = after;
                            continue;
                        }
                    }
                    IrInst *ld = ir_insert_before(i, IR_LOAD_OP, &in_a, 1,
                                                  &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                    if (ld && ld->result_count == 1 && fp_bi_ty) {
                        IrInst *ex = ir_insert_before(i, IR_STRUCT_EXTRACT_OP, ld->results, 1,
                                                      &(IrAttrs){.decl = fp_fld}, NULL, 0);
                        if (ex && ex->result_count == 1) {
                            IrValue *sq = emit_bi_before(f, i, bname, fp_bi_ty, ex->results, 1);
                            if (sq) {
                                IrInst *st_v = ir_insert_before(i, IR_STRUCT_OP, &sq, 1,
                                                                &(IrAttrs){.ty = out_a->ty}, NULL, 0);
                                if (st_v && st_v->result_count == 1) {
                                    IrValue *sops[2] = {st_v->results[0], out_a};
                                    ir_insert_before(i, IR_STORE_OP, sops, 2,
                                                     &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                                    detach_inst(i);
                                    changed = true;
                                    i = next;
                                    continue;
                                }
                            }
                        }
                    }
                }
            }

            /* Case 2: Double.init(_: Int/Int64) / Float.init(_: Int/Int64) -> sitofp. */
            if (i->result_count == 1 && i->operand_count == 3 && cdef->op == IR_FUNCTION_REF_OP &&
                cdef->at.func && cdef->at.func->symbol && i64_ty) {
                const char *sym = cdef->at.func->symbol;
                const char *fp_name = NULL;
                const Dcl *fp_fld = NULL;
                const Dcl *int_fld = NULL;
                bool match = false;
                if (strcmp(sym, "$sSdySdSicfC") == 0 || strcmp(sym, "$sSdySds5Int64VcfC") == 0)
                    match = is_fp_struct_ty(m->cx, i->results[0]->ty, &fp_name, &fp_fld);
                else if (strcmp(sym, "$sSfySfSicfC") == 0 || strcmp(sym, "$sSfySfs5Int64VcfC") == 0)
                    match = is_fp_struct_ty(m->cx, i->results[0]->ty, &fp_name, &fp_fld);
                if (match && !i->operands[1]->is_addr &&
                    (is_swift_struct(i->operands[1]->ty, "Int") ||
                     is_swift_struct(i->operands[1]->ty, "Int64")) &&
                    find_single_field(m->cx, i->operands[1]->ty, &int_fld)) {
                    const Ty *fp_bi_ty = ty_builtin(m->cx, fp_name);
                    char bname[32];
                    snprintf(bname, sizeof bname, "sitofp_%s", fp_name);
                    IrInst *ex = ir_insert_before(i, IR_STRUCT_EXTRACT_OP, &i->operands[1], 1,
                                                  &(IrAttrs){.decl = int_fld}, NULL, 0);
                    if (ex && ex->result_count == 1 && fp_bi_ty) {
                        IrValue *cv = emit_bi_before(f, i, bname, fp_bi_ty, ex->results, 1);
                        if (cv) {
                            IrInst *wr = ir_insert_before(i, IR_STRUCT_OP, &cv, 1,
                                                          &(IrAttrs){.ty = i->results[0]->ty}, NULL, 0);
                            if (wr && wr->result_count == 1) {
                                replace_single_value(f, arena, i->results[0], wr->results[0]);
                                detach_inst(i);
                                changed = true;
                                i = next;
                                continue;
                            }
                        }
                    }
                }
            }

            /* Case 3: Comparable / Equatable witness-dispatch on Double / Float -> exact fcmp. */
            if (i->result_count == 1 && i->operand_count == 4 &&
                cdef->op == IR_WITNESS_METHOD_OP && cdef->at.decl && i1_ty &&
                is_swift_struct(i->results[0]->ty, "Bool")) {
                IrValue *lhs_a = i->operands[1];
                IrValue *rhs_a = i->operands[2];
                const char *fp_name = NULL;
                const Dcl *fp_fld = NULL;
                if (lhs_a->is_addr && rhs_a->is_addr &&
                    lhs_a->ty == cdef->at.ty && rhs_a->ty == cdef->at.ty &&
                    is_fp_struct_ty(m->cx, cdef->at.ty, &fp_name, &fp_fld)) {
                    const char *pred = NULL;
                    StrView nm = cdef->at.decl->name;
                    if (sv_eq_cstr(nm, ">")) pred = "ogt";
                    else if (sv_eq_cstr(nm, "<")) pred = "olt";
                    else if (sv_eq_cstr(nm, ">=")) pred = "oge";
                    else if (sv_eq_cstr(nm, "<=")) pred = "ole";
                    else if (sv_eq_cstr(nm, "==")) pred = "oeq";
                    else if (sv_eq_cstr(nm, "!=")) pred = "une";
                    if (pred) {
                        const Ty *fp_bi_ty = ty_builtin(m->cx, fp_name);
                        char bname[40];
                        snprintf(bname, sizeof bname, "fcmp_%s_%s", pred, fp_name);
                        IrInst *ll = ir_insert_before(i, IR_LOAD_OP, &lhs_a, 1,
                                                      &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                        IrInst *rl = ll ? ir_insert_before(i, IR_LOAD_OP, &rhs_a, 1,
                                                           &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0) : NULL;
                        if (ll && rl && ll->result_count == 1 && rl->result_count == 1 && fp_bi_ty) {
                            IrInst *le = ir_insert_before(i, IR_STRUCT_EXTRACT_OP, ll->results, 1,
                                                          &(IrAttrs){.decl = fp_fld}, NULL, 0);
                            IrInst *re = le ? ir_insert_before(i, IR_STRUCT_EXTRACT_OP, rl->results, 1,
                                                               &(IrAttrs){.decl = fp_fld}, NULL, 0) : NULL;
                            if (le && re && le->result_count == 1 && re->result_count == 1) {
                                IrValue *ops[2] = {le->results[0], re->results[0]};
                                IrValue *cmp = emit_bi_before(f, i, bname, i1_ty, ops, 2);
                                if (cmp) {
                                    IrInst *bw = ir_insert_before(i, IR_STRUCT_OP, &cmp, 1,
                                                                  &(IrAttrs){.ty = i->results[0]->ty}, NULL, 0);
                                    if (bw && bw->result_count == 1) {
                                        replace_single_value(f, arena, i->results[0], bw->results[0]);
                                        detach_inst(i);
                                        changed = true;
                                        i = next;
                                        continue;
                                    }
                                }
                            }
                        }
                    }
                }
            }

            /* Case 4: Double/Float init(_builtinFloatLiteral:) / init(_builtinIntegerLiteral:) */
            if (i->result_count == 1 && i->operand_count == 3 && !i->results[0]->is_addr &&
                cdef->op == IR_FUNCTION_REF_OP && cdef->at.func && cdef->at.func->symbol) {
                const char *sym = cdef->at.func->symbol;
                const char *fp_name = NULL;
                const Dcl *fp_fld = NULL;
                bool is_d_flit = strcmp(sym, "$sSd20_builtinFloatLiteralSdBf64__tcfC") == 0;
                bool is_f_flit64 = strcmp(sym, "$sSf20_builtinFloatLiteralSfBf64__tcfC") == 0;
                bool is_f_flit32 = strcmp(sym, "$sSf20_builtinFloatLiteralSfBf32__tcfC") == 0;
                /* Fold precision conversions before opening library bodies.
                 * Keep same-width constructors visible through loop matching. */
                if ((is_f_flit64 || (!early && (is_d_flit || is_f_flit32))) &&
                    is_fp_struct_ty(m->cx, i->results[0]->ty, &fp_name, &fp_fld)) {
                    IrValue *lv = i->operands[1];
                    const char *want_src = is_f_flit32 ? "FPIEEE32" : "FPIEEE64";
                    const char *want_dst = is_d_flit ? "FPIEEE64" : "FPIEEE32";
                    if (lv && !lv->is_addr && is_builtin_ty(lv->ty, want_src) &&
                        strcmp(fp_name, want_dst) == 0) {
                        const Ty *dst_bi_ty = ty_builtin(m->cx, want_dst);
                        IrValue *fp_val = lv;
                        if (is_f_flit64 && dst_bi_ty) {
                            if (lv->def && lv->def->op == IR_FLOAT_LITERAL_OP) {
                                double dv = 0.0;
                                memcpy(&dv, &lv->def->at.number, sizeof dv);
                                float fv = (float)dv;
                                uint32_t fbits = 0;
                                memcpy(&fbits, &fv, sizeof fbits);
                                IrInst *fl = ir_insert_before(i, IR_FLOAT_LITERAL_OP, NULL, 0,
                                                              &(IrAttrs){.ty = dst_bi_ty, .number = (uint64_t)fbits},
                                                              NULL, 0);
                                fp_val = fl && fl->result_count == 1 ? fl->results[0] : NULL;
                            } else {
                                fp_val = emit_bi_before(f, i, "fptrunc_FPIEEE64_FPIEEE32",
                                                        dst_bi_ty, &lv, 1);
                            }
                        }
                        if (fp_val) {
                            IrInst *wr = ir_insert_before(i, IR_STRUCT_OP, &fp_val, 1,
                                                          &(IrAttrs){.ty = i->results[0]->ty}, NULL, 0);
                            if (wr && wr->result_count == 1) {
                                replace_single_value(f, arena, i->results[0], wr->results[0]);
                                detach_inst(i);
                                changed = true;
                                i = next;
                                continue;
                            }
                        }
                    }
                }
                bool is_d_ilit = strcmp(sym, "$sSd22_builtinIntegerLiteralSdBI_tcfC") == 0;
                bool is_f_ilit = strcmp(sym, "$sSf22_builtinIntegerLiteralSfBI_tcfC") == 0;
                if ((is_d_ilit || is_f_ilit) &&
                    is_fp_struct_ty(m->cx, i->results[0]->ty, &fp_name, &fp_fld)) {
                    IrValue *lv = i->operands[1];
                    const char *want_dst = is_d_ilit ? "FPIEEE64" : "FPIEEE32";
                    if (lv && !lv->is_addr && lv->def && lv->def->op == IR_INTEGER_LITERAL_OP &&
                        strcmp(fp_name, want_dst) == 0) {
                        StrView s = lv->def->at.text;
                        bool ok_lit = s.ptr && s.len > 0;
                        bool neg = ok_lit && s.ptr[0] == '-';
                        uint32_t pos = ok_lit && (neg || s.ptr[0] == '+') ? 1u : 0u;
                        if (pos == s.len) ok_lit = false;
                        uint64_t mag = 0;
                        for (uint32_t k = pos; ok_lit && k < s.len; k++) {
                            unsigned d = (unsigned)(s.ptr[k] - '0');
                            if (d > 9u || mag > (UINT64_MAX - d) / 10u) ok_lit = false;
                            else mag = mag * 10u + d;
                        }
                        if (ok_lit) {
                            uint64_t pat = 0;
                            if (is_d_ilit) {
                                double dv = (double)mag;
                                if (neg && mag != 0u) dv = -dv;
                                memcpy(&pat, &dv, sizeof pat);
                            } else {
                                float fv = (float)mag;
                                if (neg && mag != 0u) fv = -fv;
                                uint32_t p32 = 0;
                                memcpy(&p32, &fv, sizeof p32);
                                pat = (uint64_t)p32;
                            }
                            const Ty *dst_bi_ty = ty_builtin(m->cx, want_dst);
                            IrInst *fl = dst_bi_ty ? ir_insert_before(i, IR_FLOAT_LITERAL_OP, NULL, 0,
                                                                      &(IrAttrs){.ty = dst_bi_ty, .number = pat},
                                                                      NULL, 0) : NULL;
                            IrInst *wr = fl && fl->result_count == 1
                                ? ir_insert_before(i, IR_STRUCT_OP, fl->results, 1,
                                                   &(IrAttrs){.ty = i->results[0]->ty}, NULL, 0) : NULL;
                            if (wr && wr->result_count == 1) {
                                replace_single_value(f, arena, i->results[0], wr->results[0]);
                                detach_inst(i);
                                changed = true;
                                i = next;
                                continue;
                            }
                        }
                    }
                }
            }

            /* Case 5: FloatingPoint.rounded() / rounded(_:) on concrete Double/Float -> frint*. */
            if (i->result_count == 0 && cdef->op == IR_FUNCTION_REF_OP &&
                cdef->at.func && cdef->at.func->symbol) {
                const char *sym = cdef->at.func->symbol;
                const char *stem = NULL;
                IrValue *out_a = NULL, *in_a = NULL;
                if (i->operand_count == 3 && strcmp(sym, "$sSFsE7roundedxyF") == 0) {
                    out_a = i->operands[1];
                    in_a = i->operands[2];
                    stem = "int_round";
                } else if (i->operand_count == 4 &&
                           strcmp(sym, "$sSFsE7roundedyxs25FloatingPointRoundingRuleOF") == 0) {
                    out_a = i->operands[1];
                    in_a = i->operands[3];
                    if (!match_const_fp_rounding_rule(i, i->operands[2], &stem)) stem = NULL;
                }
                const char *fp_name = NULL;
                const Dcl *fp_fld = NULL;
                if (stem && out_a && in_a && out_a->is_addr && in_a->is_addr &&
                    out_a->ty == in_a->ty &&
                    is_fp_struct_ty(m->cx, out_a->ty, &fp_name, &fp_fld)) {
                    const Ty *fp_bi_ty = ty_builtin(m->cx, fp_name);
                    char bname[40];
                    snprintf(bname, sizeof bname, "%s_%s", stem, fp_name);
                    StrView btxt = arena_copy_sv(m->cx->arena, sv_from_cstr(bname));
                    IrInst *ld = ir_insert_before(i, IR_LOAD_OP, &in_a, 1,
                                                  &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                    IrInst *ex = (ld && ld->result_count == 1)
                        ? ir_insert_before(i, IR_STRUCT_EXTRACT_OP, ld->results, 1,
                                           &(IrAttrs){.decl = fp_fld}, NULL, 0) : NULL;
                    IrInst *bi = (ex && ex->result_count == 1 && fp_bi_ty)
                        ? ir_insert_before(i, IR_BUILTIN_OP, ex->results, 1,
                                           &(IrAttrs){.text = btxt}, &fp_bi_ty, 1) : NULL;
                    IrInst *wr = (bi && bi->result_count == 1)
                        ? ir_insert_before(i, IR_STRUCT_OP, bi->results, 1,
                                           &(IrAttrs){.ty = out_a->ty}, NULL, 0) : NULL;
                    if (wr && wr->result_count == 1) {
                        IrValue *sops[2] = {wr->results[0], out_a};
                        ir_insert_before(i, IR_STORE_OP, sops, 2,
                                         &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                        detach_inst(i);
                        changed = true;
                        i = next;
                        continue;
                    }
                }
            }

            /* Case 6: Double/Float.init(signOf:magnitudeOf:) -> int_copysign(magnitude, sign). */
            if (i->result_count == 1 && i->operand_count == 4 && !i->results[0]->is_addr &&
                cdef->op == IR_FUNCTION_REF_OP && cdef->at.func && cdef->at.func->symbol) {
                const char *sym = cdef->at.func->symbol;
                const char *fp_name = NULL;
                const Dcl *fp_fld = NULL;
                bool is_cs_d = strcmp(sym, "$sSd6signOf09magnitudeB0S2d_SdtcfC") == 0;
                bool is_cs_f = strcmp(sym, "$sSf6signOf09magnitudeB0S2f_SftcfC") == 0;
                if ((is_cs_d || is_cs_f) &&
                    !i->operands[1]->is_addr && !i->operands[2]->is_addr &&
                    i->operands[1]->ty == i->results[0]->ty &&
                    i->operands[2]->ty == i->results[0]->ty &&
                    is_fp_struct_ty(m->cx, i->results[0]->ty, &fp_name, &fp_fld) &&
                    strcmp(fp_name, is_cs_d ? "FPIEEE64" : "FPIEEE32") == 0) {
                    const Ty *fp_bi_ty = ty_builtin(m->cx, fp_name);
                    char bname[40];
                    snprintf(bname, sizeof bname, "int_copysign_%s", fp_name);
                    StrView btxt = arena_copy_sv(m->cx->arena, sv_from_cstr(bname));
                    IrInst *se = ir_insert_before(i, IR_STRUCT_EXTRACT_OP, &i->operands[1], 1,
                                                  &(IrAttrs){.decl = fp_fld}, NULL, 0);
                    IrInst *me = se ? ir_insert_before(i, IR_STRUCT_EXTRACT_OP, &i->operands[2], 1,
                                                       &(IrAttrs){.decl = fp_fld}, NULL, 0) : NULL;
                    if (me && me->result_count == 1 && fp_bi_ty) {
                        /* int_copysign takes (magnitude, sign): sign bit of op1 on bits of op0. */
                        IrValue *cops[2] = {me->results[0], se->results[0]};
                        IrInst *cs = ir_insert_before(i, IR_BUILTIN_OP, cops, 2,
                                                      &(IrAttrs){.text = btxt}, &fp_bi_ty, 1);
                        IrInst *wr = (cs && cs->result_count == 1)
                            ? ir_insert_before(i, IR_STRUCT_OP, cs->results, 1,
                                               &(IrAttrs){.ty = i->results[0]->ty}, NULL, 0) : NULL;
                        if (wr && wr->result_count == 1) {
                            replace_single_value(f, arena, i->results[0], wr->results[0]);
                            detach_inst(i);
                            changed = true;
                            i = next;
                            continue;
                        }
                    }
                }
            }

            /* Case 7: FloatingPoint.addingProduct(_:_:) on concrete Double/Float -> int_fma(lhs, rhs, self). */
            if (i->result_count == 0 && i->operand_count == 5 &&
                cdef->op == IR_FUNCTION_REF_OP && cdef->at.func && cdef->at.func->symbol &&
                strcmp(cdef->at.func->symbol, "$sSFsE13addingProductyxx_xtF") == 0) {
                IrValue *out_a = i->operands[1];
                IrValue *lhs_a = i->operands[2];
                IrValue *rhs_a = i->operands[3];
                IrValue *self_a = i->operands[4];
                const char *fp_name = NULL;
                const Dcl *fp_fld = NULL;
                if (out_a->is_addr && lhs_a->is_addr && rhs_a->is_addr && self_a->is_addr &&
                    out_a->ty == lhs_a->ty && out_a->ty == rhs_a->ty && out_a->ty == self_a->ty &&
                    is_fp_struct_ty(m->cx, out_a->ty, &fp_name, &fp_fld)) {
                    const Ty *fp_bi_ty = ty_builtin(m->cx, fp_name);
                    char bname[40];
                    snprintf(bname, sizeof bname, "int_fma_%s", fp_name);
                    StrView btxt = arena_copy_sv(m->cx->arena, sv_from_cstr(bname));
                    /* Load all three inputs before storing out_a so in-place aliasing stays exact. */
                    IrInst *ll = ir_insert_before(i, IR_LOAD_OP, &lhs_a, 1,
                                                  &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                    IrInst *rl = ll ? ir_insert_before(i, IR_LOAD_OP, &rhs_a, 1,
                                                       &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0) : NULL;
                    IrInst *sl = rl ? ir_insert_before(i, IR_LOAD_OP, &self_a, 1,
                                                       &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0) : NULL;
                    IrInst *le = sl ? ir_insert_before(i, IR_STRUCT_EXTRACT_OP, ll->results, 1,
                                                       &(IrAttrs){.decl = fp_fld}, NULL, 0) : NULL;
                    IrInst *re = le ? ir_insert_before(i, IR_STRUCT_EXTRACT_OP, rl->results, 1,
                                                       &(IrAttrs){.decl = fp_fld}, NULL, 0) : NULL;
                    IrInst *se = re ? ir_insert_before(i, IR_STRUCT_EXTRACT_OP, sl->results, 1,
                                                       &(IrAttrs){.decl = fp_fld}, NULL, 0) : NULL;
                    if (se && se->result_count == 1 && fp_bi_ty) {
                        IrValue *fops[3] = {le->results[0], re->results[0], se->results[0]};
                        IrInst *fm = ir_insert_before(i, IR_BUILTIN_OP, fops, 3,
                                                      &(IrAttrs){.text = btxt}, &fp_bi_ty, 1);
                        IrInst *wr = (fm && fm->result_count == 1)
                            ? ir_insert_before(i, IR_STRUCT_OP, fm->results, 1,
                                               &(IrAttrs){.ty = out_a->ty}, NULL, 0) : NULL;
                        if (wr && wr->result_count == 1) {
                            IrValue *sops[2] = {wr->results[0], out_a};
                            ir_insert_before(i, IR_STORE_OP, sops, 2,
                                             &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                            detach_inst(i);
                            changed = true;
                            i = next;
                            continue;
                        }
                    }
                }
            }

            i = next;
        }
    }
    /* Splitting a block preserves the original call as a fallback. Visit it only once. */
    for (uint32_t k = 0; k < slices.count; ++k)
        if (lower_slice_load(m, f, slices.items[k])) changed = true;
    for (uint32_t k = 0; k < swaps.count; ++k)
        if (version_swap(m, f, arena, swaps.items[k], true)) changed = true;
    if ((slices.count || swaps.count) && changed) ir_preds(f);
    return changed;
}

/* =========================================================================
 * Sub-pass 0b: checked contiguous-buffer fast-path lowering for Swift.Array<T>
 * where T is any fixed-layout trivial struct (not covered by scalar-only lowering).
 * ========================================================================= */

typedef struct LfpArrChain {
    const Dcl *buffer_field;
    const Dcl *storage_field;
    const Dcl *raw_field;
    const Dcl *int_value_field;
} LfpArrChain;

static bool is_lfp_trivial_struct_elem(OneCx *cx, const GenSig *gen, const Ty *ty) {
    if (!cx || !ty || !ty_is(ty, TY_NOMINAL)) return false;
    const Dcl *d = ty_decl(ty);
    if (!d || d->kind != DCL_STRUCT) return false;
    /* Scalar Swift primitives are already lowered by ir_opt_array.c. */
    if (d->parent && sv_eq_cstr(d->parent->name, "Swift") &&
        (sv_eq_cstr(d->name, "Int") || sv_eq_cstr(d->name, "Int64") ||
         sv_eq_cstr(d->name, "UInt") || sv_eq_cstr(d->name, "UInt64") ||
         sv_eq_cstr(d->name, "Int32") || sv_eq_cstr(d->name, "UInt32") ||
         sv_eq_cstr(d->name, "Int16") || sv_eq_cstr(d->name, "UInt16") ||
         sv_eq_cstr(d->name, "Int8") || sv_eq_cstr(d->name, "UInt8") ||
         sv_eq_cstr(d->name, "Double") || sv_eq_cstr(d->name, "Float") ||
         sv_eq_cstr(d->name, "Bool"))) {
        return false;
    }
    const TlInfo *info = tl_info(cx, ty, gen);
    return info && info->is.known && info->fixed && info->is.trivial &&
           !info->is.address_only && info->size > 0 && info->stride > 0;
}

static bool resolve_lfp_arr_chain(OneCx *cx, const GenSig *gen, const Ty *arr_ty,
                                  const Ty *elem_ty, LfpArrChain *out) {
    if (!is_swift_struct(arr_ty, "Array")) return false;
    if (arr_ty->as.nominal.arg_count == 1 && arr_ty->as.nominal.args[0] != elem_ty) return false;
    const Dcl *f0 = NULL, *f1 = NULL, *f2 = NULL;
    if (!find_single_field(cx, arr_ty, &f0)) return false;
    const Ty *buf_ty = ty_of_member(cx, arr_ty, f0, gen);
    if (!is_swift_struct(buf_ty, "_ArrayBuffer") || !find_single_field(cx, buf_ty, &f1)) return false;
    const Ty *stor_ty = ty_of_member(cx, buf_ty, f1, gen);
    if (!is_swift_struct(stor_ty, "_BridgeStorage") || !find_single_field(cx, stor_ty, &f2)) return false;
    const Ty *raw_ty = ty_of_member(cx, stor_ty, f2, gen);
    if (!is_builtin_ty(raw_ty, "BridgeObject")) return false;
    out->buffer_field = f0;
    out->storage_field = f1;
    out->raw_field = f2;
    out->int_value_field = NULL;
    return true;
}

static IrValue *lfp_extract_arr_bits_val(IrB *b, const Ty *i64_ty, const LfpArrChain *ch,
                                         IrValue *arr_val) {
    IrValue *buf = irb_field(b, arr_val, ch->buffer_field);
    IrValue *stor = irb_field(b, buf, ch->storage_field);
    IrValue *raw = irb_field(b, stor, ch->raw_field);
    return emit_bi(b, "castBitPatternFromBridgeObject", i64_ty, &raw, 1);
}

static IrValue *lfp_extract_arr_bits_addr(IrB *b, const Ty *i64_ty, const LfpArrChain *ch,
                                          IrValue *arr_addr, IrValue **raw_addr_out) {
    IrValue *buf_a = irb_field(b, arr_addr, ch->buffer_field);
    IrValue *stor_a = irb_field(b, buf_a, ch->storage_field);
    IrValue *raw_a = irb_field(b, stor_a, ch->raw_field);
    if (raw_addr_out) *raw_addr_out = raw_a;
    IrValue *rp = irb_inst(b, IR_ADDRESS_TO_POINTER_OP, &raw_a, 1, NULL, NULL, 0)->results[0];
    IrValue *bits_a = irb_cast(b, IR_POINTER_TO_ADDRESS_OP, rp, i64_ty);
    return irb_load(b, bits_a, IR_F_TRIVIAL);
}

static IrValue *lfp_is_nonnative(IrB *b, const Ty *i64_ty, const Ty *i1_ty, IrValue *bits) {
    IrValue *zero = irb_int(b, i64_ty, 0);
    IrValue *mask = irb_int(b, i64_ty, k_nonnative_mask);
    IrValue *flags = emit_bi(b, "and_Int64", i64_ty, (IrValue *const[]){bits, mask}, 2);
    IrValue *has_tag = emit_bi(b, "cmp_ne_Int64", i1_ty, (IrValue *const[]){flags, zero}, 2);
    IrValue *is_null = emit_bi(b, "cmp_eq_Int64", i1_ty, (IrValue *const[]){bits, zero}, 2);
    return emit_bi(b, "or_Int1", i1_ty, (IrValue *const[]){has_tag, is_null}, 2);
}

static IrValue *lfp_checked_elem_addr(IrB *b, const Ty *i64_ty, const Ty *i1_ty,
                                      const Ty *raw_ptr_ty, const Ty *elem_ty,
                                      IrValue *bits, IrValue *idx_w) {
    IrValue *pmask = irb_int(b, i64_ty, k_bridge_ptr_mask);
    IrValue *ptr_i = emit_bi(b, "and_Int64", i64_ty, (IrValue *const[]){bits, pmask}, 2);
    IrValue *ptr = emit_bi(b, "inttoptr_RawPointer", raw_ptr_ty, &ptr_i, 1);
    IrValue *off16 = irb_int(b, i64_ty, k_array_count_offset);
    IrValue *cnt_rp = irb_inst(b, IR_INDEX_RAW_POINTER_OP,
                               (IrValue *const[]){ptr, off16}, 2, NULL, NULL, 0)->results[0];
    IrValue *cnt_ad = irb_cast(b, IR_POINTER_TO_ADDRESS_OP, cnt_rp, i64_ty);
    IrValue *cnt = irb_load(b, cnt_ad, IR_F_TRIVIAL);
    IrValue *oob = emit_bi(b, "cmp_uge_Int64", i1_ty, (IrValue *const[]){idx_w, cnt}, 2);
    irb_cond_fail(b, oob, "Index out of range");
    IrValue *off32 = irb_int(b, i64_ty, k_array_elem_offset);
    IrValue *base_rp = irb_inst(b, IR_INDEX_RAW_POINTER_OP,
                                (IrValue *const[]){ptr, off32}, 2, NULL, NULL, 0)->results[0];
    IrValue *base_ad = irb_cast(b, IR_POINTER_TO_ADDRESS_OP, base_rp, elem_ty);
    return irb_inst(b, IR_INDEX_ADDR_OP, (IrValue *const[]){base_ad, idx_w}, 2, NULL, NULL, 0)->results[0];
}

static bool is_safe_modify_body_inst(const IrInst *it, const IrValue *elem_addr,
                                     const PtrSet *derived) {
    if (it->op == IR_STRUCT_ELEMENT_ADDR_OP && it->operand_count == 1) {
        return it->operands[0] == elem_addr || ptrset_has(derived, it->operands[0]);
    }
    if (it->op == IR_LOAD_OP && (it->at.flags & IR_F_TRIVIAL) && it->operand_count == 1) {
        return it->operands[0] == elem_addr || ptrset_has(derived, it->operands[0]);
    }
    if (it->op == IR_STORE_OP && (it->at.flags & IR_F_TRIVIAL) && it->operand_count == 2) {
        return it->operands[1] == elem_addr || ptrset_has(derived, it->operands[1]);
    }
    if (it->op == IR_STRUCT_OP || it->op == IR_STRUCT_EXTRACT_OP ||
        it->op == IR_TUPLE_OP || it->op == IR_TUPLE_EXTRACT_OP ||
        it->op == IR_BUILTIN_OP || it->op == IR_INTEGER_LITERAL_OP ||
        it->op == IR_FLOAT_LITERAL_OP) {
        return !ir_may_call(it) && !ir_may_suspend(it) && !ir_may_yield(it);
    }
    return false;
}

static IrInst *clone_inst_with_map(IrB *b, const IrInst *src, IrValue *const *val_map, uint32_t vc) {
    IrValue *ops[16];
    if (src->operand_count > 16) return NULL;
    for (uint32_t k = 0; k < src->operand_count; k++) {
        IrValue *ov = src->operands[k];
        ops[k] = (ov && ov->id < vc && val_map[ov->id]) ? val_map[ov->id] : ov;
    }
    switch (src->op) {
    case IR_STRUCT_ELEMENT_ADDR_OP:
    case IR_STRUCT_EXTRACT_OP:
    case IR_TUPLE_EXTRACT_OP:
    case IR_LOAD_OP:
    case IR_STORE_OP:
    case IR_STRUCT_OP:
        return irb_inst(b, src->op, ops, src->operand_count, &src->at, NULL, 0);
    default: {
        const Ty *rtys[4];
        bool pass_rt = (src->op == IR_BUILTIN_OP || src->op == IR_OBJC_PROTOCOL_OP);
        if (pass_rt && src->result_count > 4) return NULL;
        if (pass_rt)
            for (uint32_t j = 0; j < src->result_count; j++) rtys[j] = src->results[j]->ty;
        return irb_inst(b, src->op, ops, src->operand_count, &src->at,
                        pass_rt ? rtys : NULL, pass_rt ? src->result_count : 0);
    }
    }
}

/* Specialization may leave the modifying subscript as a protocol witness
 * with its index passed indirectly. Check the actual requirement, concrete
 * receiver and yielded type before sharing the native uniqueness fast path. */
static bool array_modify_witness(OneCx *cx, const IrInst *begin) {
    const IrInst *wm = begin->operands[0]->def;
    const IrValue *arr = begin->operands[2];
    const Ty *elem = begin->results[0]->ty;
    if (!wm || wm->op != IR_WITNESS_METHOD_OP || wm->block != begin->block ||
        wm->at.ty != arr->ty || !is_swift_struct(arr->ty, "Array") ||
        arr->ty->as.nominal.arg_count != 1 || arr->ty->as.nominal.args[0] != elem ||
        !begin->operands[1]->is_addr || begin->results[1]->uses != 1) return false;
    const Dcl *acc = wm->at.decl, *sub = acc ? acc->parent : NULL, *proto = sub ? sub->parent : NULL;
    const IrSig *sig = wm->at.sig;
    if (!acc || acc->kind != DCL_ACCESSOR || acc->acc != DCL_MODIFY ||
        !sub || sub->kind != DCL_SUBSCRIPT || !proto || proto->kind != DCL_PROTOCOL ||
        proto->parent != ty_decl(arr->ty)->parent || !sv_eq_cstr(proto->name, "MutableCollection") ||
        !sig || sig->rep != IR_REP_WITNESS || sig->coro != IR_CORO_YIELD_ONCE ||
        sig->async || sig->error || sig->param_count != 2 || sig->yield_count != 1 ||
        sig->params[0].conv != IR_INDIRECT_IN_GUARANTEED || sig->params[1].conv != IR_INDIRECT_INOUT ||
        sig->yields[0].conv != IR_INDIRECT_INOUT) return false;
    const TlInfo *ti = tl_info(cx, elem, begin->block->func->generics);
    return ti && ti->fixed && ti->is.known && ti->is.trivial && !ti->is.address_only &&
           !ti->addressable && ti->size && ti->stride && ti->align <= 16;
}

static bool scalar_arithmetic(const IrInst *i) {
    switch (ir_find_builtin(i->at.text)) {
    case IR_BI_ADD: case IR_BI_SUB: case IR_BI_MUL:
    case IR_BI_AND: case IR_BI_OR: case IR_BI_XOR:
    case IR_BI_SADD_O: case IR_BI_UADD_O: case IR_BI_SSUB_O: case IR_BI_USUB_O:
    case IR_BI_SMUL_O: case IR_BI_UMUL_O: case IR_BI_CMP:
    case IR_BI_FADD: case IR_BI_FSUB: case IR_BI_FMUL: case IR_BI_FDIV:
    case IR_BI_TRUNC: return !ir_may_call(i);
    default: return false;
    }
}

static bool private_storage_root(const IrValue *v) {
    if (is_local_alloc(v)) return true;
    if (!is_func_param_addr(v)) return false;
    const IrSig *sig = v->block->func->sig;
    uint32_t index = v->index - ir_sig_first_param(sig);
    return index < sig->param_count && sig->params[index].conv == IR_INDIRECT_INOUT;
}

/* An inlined index update can leave behind a copy of the collection even
 * though only the index is used. No reference-count observation, call or
 * modification of the collection is allowed during the copy's lifetime. */
static bool remove_unused_snapshot(IrInst *copy) {
    IrValue *src = copy->operands[0], *slot = copy->operands[1];
    if (!(copy->at.flags & IR_F_INIT) || (copy->at.flags & IR_F_TAKE) ||
        !is_local_alloc(slot) || slot->def->block != copy->block || slot->uses != 3 ||
        slot == src || !is_swift_struct(src->ty, "Array")) return false;
    IrValue *root = strip_addr_root(src);
    if (!private_storage_root(root)) return false;
    for (IrInst *i = copy->next; i; i = i->next) {
        switch (i->op) {
        case IR_DESTROY_ADDR_OP:
            if (i->operands[0] != slot || !i->next || i->next->op != IR_DEALLOC_STACK_OP ||
                i->next->operands[0] != slot) return false;
            ir_remove(i->next);
            ir_remove(i);
            ir_remove(copy);
            ir_remove(slot->def);
            return true;
        case IR_LOAD_OP: case IR_STORE_OP: {
            if (!(i->at.flags & IR_F_TRIVIAL)) return false;
            IrValue *other = strip_addr_root(i->operands[i->op == IR_STORE_OP ? 1 : 0]);
            if (other == root || !private_storage_root(other)) return false;
            break;
        }
        case IR_BEGIN_ACCESS_OP: case IR_END_ACCESS_OP:
            if (i->at.flags & IR_F_DYNAMIC) return false;
            break;
        case IR_BUILTIN_OP:
            if (!scalar_arithmetic(i)) return false;
            break;
        case IR_STRUCT_OP: case IR_STRUCT_EXTRACT_OP:
        case IR_TUPLE_OP: case IR_TUPLE_EXTRACT_OP:
        case IR_COND_FAIL_OP: case IR_INTEGER_LITERAL_OP: case IR_FLOAT_LITERAL_OP:
            break;
        default: return false;
        }
    }
    return false;
}

/* The replacement duplicates only a closed region. Count all uses, including
 * successor arguments and values referenced from other blocks. */
static bool closed_modify_region(const IrInst *begin, const IrInst *end) {
    for (const IrInst *i = begin; i != end; i = i->next) {
        if (i->op == IR_BUILTIN_OP && !scalar_arithmetic(i)) return false;
        for (uint32_t j = 0; j < i->result_count; ++j) {
            const IrValue *v = i->results[j];
            uint32_t local = 0;
            for (const IrInst *u = i->next; u != end->next; u = u->next)
                for (uint32_t k = 0; k < u->operand_count; ++k)
                    local += u->operands[k] == v;
            if (v->uses != local || v->own != IR_NONE) return false;
        }
    }
    return true;
}

static bool copied_slot(IrValue *slot) {
    for (IrInst *i = slot->def->next; i; i = i->next) {
        if (i->op != IR_STORE_OP || i->operands[1] != slot) continue;
        IrValue *v = i->operands[0];
        return !v->def || v->def->op == IR_COPY_VALUE_OP;
    }
    return false;
}

/* A loop reached on the false edge of a uniqueness test can become
 * fast after its first modifying accessor detaches shared storage. */
static bool after_shared_test(IrBlock *head, IrValue *root) {
    if (head->preds.count != 2 || !is_local_alloc(root)) return false;
    for (uint32_t j = 0; j < 2; ++j) {
        IrInst *p = head->preds.items[j]->last;
        if (!p || p->op != IR_COND_BR_OP || p->at.succs[1].block != head ||
            p->at.succs[0].block == head) continue;
        IrInst *u = p->operands[0]->def;
        IrValue *r;
        const Dcl *fields[4];
        uint32_t depth;
        if (u && u->op == IR_IS_UNIQUE_OP &&
            record_field_chain_addr(u->operands[0], &r, fields, &depth) && depth == 3 && r == root)
            return copied_slot(root);
    }
    return false;
}

static bool retry_scalar_element(OneCx *cx, const Ty *ty);

static bool retry_element_store(IrModule *m, IrInst *call, uint32_t *pred_cap) {
    if (!m->cx->options || m->cx->options->optimize != ONE_LEVEL_SPEED ||
        m->cx->options->debug_variables) return false;
    IrValue *addr = call->operands[2], *elem = call->results[0];
    IrInst *st = call->next, *end = st ? st->next : NULL;
    if (!addr->def || addr->def->op != IR_BEGIN_ACCESS_OP || (addr->def->at.flags & IR_F_DYNAMIC) ||
        addr->def->at.number != IR_ACCESS_MODIFY || addr->uses != 2 ||
        !st || st->op != IR_STORE_OP || !(st->at.flags & IR_F_TRIVIAL) ||
        st->operands[1] != elem || elem->uses != 1 || !end || end->op != IR_END_APPLY_OP ||
        end->operands[0] != call->results[1] || call->results[1]->uses != 1 ||
        !end->next || end->next->op != IR_END_ACCESS_OP || end->next->operands[0] != addr) return false;
    IrInst *back = end->next->next;
    if (!back || back->op != IR_BR_OP || !back->operand_count ||
        !retry_scalar_element(m->cx, elem->ty)) return false;
    IrFunc *f = call->block->func;
    if (*pred_cap != f->block_count) {
        ir_preds(f);
        *pred_cap = f->block_count;
    }
    return after_shared_test(back->at.succs[0].block, addr->def->operands[0]);
}

static bool lower_trivial_struct_array_ops(IrModule *m, IrFunc *f, Arena *arena, PtrSet *skip) {
    const Ty *i64_ty = ty_builtin(m->cx, "Int64");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    const Ty *raw_ptr_ty = ty_builtin(m->cx, "RawPointer");
    if (!i64_ty || !i1_ty || !raw_ptr_ty) return false;

    bool changed = false;
    uint32_t pred_cap = 0;

    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        if (f->blocks.count + 8 > LFP_ARR_LOWER_MAX_BLOCKS) break;
        IrBlock *bb = f->blocks.items[bi];
        for (IrInst *i = bb->first; i; ) {
            if (ptrset_has(skip, i)) { i = i->next; continue; }
            if (i->op == IR_COPY_ADDR_OP && m->cx->options && !m->cx->options->debug_variables &&
                m->cx->options->optimize == ONE_LEVEL_SPEED && remove_unused_snapshot(i)) {
                changed = true;
                break;
            }

            /* A: Array.count on any Array<T> where T is fixed-layout trivial struct. */
            if (i->op == IR_APPLY_OP && i->result_count == 1 && i->operand_count == 2 &&
                callee_is_symbol(i->operands[0], "$sSa5countSivg") && i->next) {
                IrValue *arr_v = i->operands[1];
                const Ty *elem_ty = (arr_v->ty && is_swift_struct(arr_v->ty, "Array") &&
                                     arr_v->ty->as.nominal.arg_count == 1)
                                        ? arr_v->ty->as.nominal.args[0] : NULL;
                LfpArrChain ch = {0};
                if (elem_ty && is_lfp_trivial_struct_elem(m->cx, f->generics, elem_ty) &&
                    resolve_lfp_arr_chain(m->cx, f->generics, arr_v->ty, elem_ty, &ch) &&
                    is_swift_struct(i->results[0]->ty, "Int") &&
                    find_single_field(m->cx, i->results[0]->ty, &ch.int_value_field)) {
                    IrB b = {.m = m, .f = f, .block = bb, .loc = i->loc, .scope = i->scope, .implicit = true};
                    IrBlock *cont_bb = split_block_at(&b, bb, i->next);
                    IrBlock *fast_bb = irb_block(&b);
                    IrBlock *slow_bb = irb_block(&b);
                    IrValue *res_p = irb_param(&b, cont_bb, i->results[0]->ty, false, IR_NONE);
                    unlink_inst(i);
                    ptrset_add(arena, skip, i);
                    replace_single_value(f, arena, i->results[0], res_p);

                    irb_at(&b, bb);
                    IrValue *bits = lfp_extract_arr_bits_val(&b, i64_ty, &ch, arr_v);
                    IrValue *nonnat = lfp_is_nonnative(&b, i64_ty, i1_ty, bits);
                    irb_cond_br(&b, nonnat, slow_bb, fast_bb);

                    irb_at(&b, fast_bb);
                    IrValue *pmask = irb_int(&b, i64_ty, k_bridge_ptr_mask);
                    IrValue *ptr_i = emit_bi(&b, "and_Int64", i64_ty, (IrValue *const[]){bits, pmask}, 2);
                    IrValue *ptr = emit_bi(&b, "inttoptr_RawPointer", raw_ptr_ty, &ptr_i, 1);
                    IrValue *off16 = irb_int(&b, i64_ty, k_array_count_offset);
                    IrValue *cnt_rp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP,
                                               (IrValue *const[]){ptr, off16}, 2, NULL, NULL, 0)->results[0];
                    IrValue *cnt_ad = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, cnt_rp, i64_ty);
                    IrValue *cnt = irb_load(&b, cnt_ad, IR_F_TRIVIAL);
                    IrValue *wrapped = irb_struct(&b, res_p->ty, &cnt, 1);
                    irb_br(&b, cont_bb, &wrapped, 1);

                    irb_at(&b, slow_bb);
                    append_inst_raw(slow_bb, i);
                    irb_br(&b, cont_bb, &i->results[0], 1);

                    changed = true;
                    break;
                }
            }

            /* B: Array.subscript.getter ($sSayxSicig) on fixed-layout trivial struct T. */
            if (i->op == IR_APPLY_OP && callee_is_symbol(i->operands[0], "$sSayxSicig") &&
                ((i->result_count == 0 && i->operand_count == 4) ||
                 (i->result_count == 1 && i->operand_count == 3)) && i->next) {
                bool indirect = (i->result_count == 0);
                IrValue *out_a = indirect ? i->operands[1] : NULL;
                IrValue *idx_v = indirect ? i->operands[2] : i->operands[1];
                IrValue *arr_v = indirect ? i->operands[3] : i->operands[2];
                const Ty *elem_ty = indirect ? out_a->ty : i->results[0]->ty;
                LfpArrChain ch = {0};
                if ((!indirect || out_a->is_addr) && !idx_v->is_addr && !arr_v->is_addr &&
                    is_lfp_trivial_struct_elem(m->cx, f->generics, elem_ty) &&
                    resolve_lfp_arr_chain(m->cx, f->generics, arr_v->ty, elem_ty, &ch) &&
                    is_swift_struct(idx_v->ty, "Int") &&
                    find_single_field(m->cx, idx_v->ty, &ch.int_value_field)) {
                    IrInst *fused_load = NULL;
                    IrInst *fused_ext = NULL;
                    IrInst *fused_sea = NULL;
                    const Dcl *single_fld = NULL;
                    const Ty *pass_ty = elem_ty;
                    IrInst *split_after = i;

                    if (indirect && out_a->def && out_a->def->op == IR_ALLOC_STACK_OP &&
                        i->next->op == IR_STRUCT_ELEMENT_ADDR_OP &&
                        i->next->operand_count == 1 && i->next->operands[0] == out_a &&
                        i->next->result_count == 1 && i->next->at.decl &&
                        i->next->next && i->next->next->op == IR_LOAD_OP &&
                        (i->next->next->at.flags & IR_F_TRIVIAL) &&
                        i->next->next->operand_count == 1 &&
                        i->next->next->operands[0] == i->next->results[0] &&
                        i->next->next->result_count == 1 && i->next->next->next &&
                        out_a->uses == 2 && i->next->results[0]->uses == 1) {
                        /* Only one field of out_a is ever read (no escape, no copy): load just that field! */
                        fused_sea = i->next;
                        fused_load = i->next->next;
                        single_fld = fused_sea->at.decl;
                        pass_ty = fused_load->results[0]->ty;
                        split_after = fused_load;
                    } else if (indirect && out_a->def && out_a->def->op == IR_ALLOC_STACK_OP &&
                               i->next->op == IR_LOAD_OP &&
                               (i->next->at.flags & IR_F_TRIVIAL) &&
                               i->next->operand_count == 1 && i->next->operands[0] == out_a &&
                               i->next->result_count == 1 && i->next->next) {
                        fused_load = i->next;
                        split_after = fused_load;
                        /* If the loaded struct is only used by a single struct_extract right here,
                         * project that field directly from elem_ad and avoid copying the whole struct! */
                        if (fused_load->results[0]->uses == 1 &&
                            fused_load->next && fused_load->next->op == IR_STRUCT_EXTRACT_OP &&
                            fused_load->next->operand_count == 1 &&
                            fused_load->next->operands[0] == fused_load->results[0] &&
                            fused_load->next->result_count == 1 && fused_load->next->at.decl &&
                            fused_load->next->next) {
                            fused_ext = fused_load->next;
                            single_fld = fused_ext->at.decl;
                            pass_ty = fused_ext->results[0]->ty;
                            split_after = fused_ext;
                        }
                    }

                    /* Also handle the case where out_a has a dealloc_stack later (so uses == 3)
                     * and only the single struct_element_addr + load reads it! */
                    if (!fused_sea && !fused_load && indirect && out_a->def &&
                        out_a->def->op == IR_ALLOC_STACK_OP &&
                        i->next->op == IR_STRUCT_ELEMENT_ADDR_OP &&
                        i->next->operand_count == 1 && i->next->operands[0] == out_a &&
                        i->next->result_count == 1 && i->next->at.decl &&
                        i->next->next && i->next->next->op == IR_LOAD_OP &&
                        (i->next->next->at.flags & IR_F_TRIVIAL) &&
                        i->next->next->operand_count == 1 &&
                        i->next->next->operands[0] == i->next->results[0] &&
                        i->next->next->result_count == 1 && i->next->next->next &&
                        i->next->results[0]->uses == 1) {
                        uint32_t ok_uses = 0;
                        for (uint32_t b2 = 0; b2 < f->blocks.count; b2++) {
                            for (IrInst *it = f->blocks.items[b2]->first; it; it = it->next) {
                                for (uint32_t k = 0; k < it->operand_count; k++) {
                                    if (it->operands[k] != out_a) continue;
                                    if (it == i || it == i->next || it->op == IR_DEALLOC_STACK_OP ||
                                        it->op == IR_DEBUG_VALUE_OP || it->op == IR_FIX_LIFETIME_OP) {
                                        ok_uses++;
                                    } else {
                                        ok_uses = UINT32_MAX;
                                        break;
                                    }
                                }
                                if (ok_uses == UINT32_MAX) break;
                            }
                            if (ok_uses == UINT32_MAX) break;
                        }
                        if (ok_uses != UINT32_MAX) {
                            fused_sea = i->next;
                            fused_load = i->next->next;
                            single_fld = fused_sea->at.decl;
                            pass_ty = fused_load->results[0]->ty;
                            split_after = fused_load;
                        }
                    }

                    /* Same exact check for fused_load followed by a single struct_extract where
                     * out_a may also be referenced by dealloc_stack. */
                    if (!fused_sea && fused_load && !fused_ext &&
                        fused_load->results[0]->uses == 1) {
                        IrInst *eu = NULL;
                        for (IrInst *it = fused_load->next; it; it = it->next) {
                            if (it->op == IR_STRUCT_EXTRACT_OP && it->operand_count == 1 &&
                                it->operands[0] == fused_load->results[0] && it->result_count == 1 &&
                                it->at.decl) {
                                eu = it;
                                break;
                            }
                            if (it->op == IR_DEALLOC_STACK_OP || it->op == IR_END_ACCESS_OP ||
                                it->op == IR_END_BORROW_OP || it->op == IR_DEBUG_VALUE_OP)
                                continue;
                            break;
                        }
                        if (eu && eu->next) {
                            if (fused_load->next == eu) {
                                fused_ext = eu;
                                single_fld = eu->at.decl;
                                pass_ty = eu->results[0]->ty;
                                split_after = eu;
                            }
                        }
                    }

                    bool pass_val = !indirect || fused_load != NULL;
                    IrB b = {.m = m, .f = f, .block = bb, .loc = i->loc, .scope = i->scope, .implicit = true};
                    IrBlock *cont_bb = split_block_at(&b, bb, split_after->next);
                    IrBlock *fast_bb = irb_block(&b);
                    IrBlock *slow_bb = irb_block(&b);
                    IrValue *res_p = pass_val ? irb_param(&b, cont_bb, pass_ty, false, IR_NONE) : NULL;

                    unlink_inst(i);
                    if (fused_sea) unlink_inst(fused_sea);
                    if (fused_load) unlink_inst(fused_load);
                    if (fused_ext) unlink_inst(fused_ext);
                    ptrset_add(arena, skip, i);
                    if (pass_val) {
                        IrValue *old_v = fused_ext ? fused_ext->results[0]
                                       : (fused_load ? fused_load->results[0] : i->results[0]);
                        replace_single_value(f, arena, old_v, res_p);
                    }

                    irb_at(&b, bb);
                    IrValue *bits = lfp_extract_arr_bits_val(&b, i64_ty, &ch, arr_v);
                    IrValue *idx_w = irb_field(&b, idx_v, ch.int_value_field);
                    IrValue *nonnat = lfp_is_nonnative(&b, i64_ty, i1_ty, bits);
                    irb_cond_br(&b, nonnat, slow_bb, fast_bb);

                    irb_at(&b, fast_bb);
                    IrValue *elem_ad = lfp_checked_elem_addr(&b, i64_ty, i1_ty, raw_ptr_ty, elem_ty, bits, idx_w);
                    if (single_fld && pass_val) {
                        IrValue *fld_ad = irb_field(&b, elem_ad, single_fld);
                        IrValue *fld_val = irb_load(&b, fld_ad, IR_F_TRIVIAL);
                        irb_br(&b, cont_bb, &fld_val, 1);
                    } else {
                        IrValue *loaded = irb_load(&b, elem_ad, IR_F_TRIVIAL);
                        if (pass_val) {
                            irb_br(&b, cont_bb, &loaded, 1);
                        } else {
                            irb_store(&b, loaded, out_a, IR_F_TRIVIAL);
                            irb_br(&b, cont_bb, NULL, 0);
                        }
                    }

                    irb_at(&b, slow_bb);
                    append_inst_raw(slow_bb, i);
                    if (fused_sea) {
                        append_inst_raw(slow_bb, fused_sea);
                        append_inst_raw(slow_bb, fused_load);
                        irb_br(&b, cont_bb, &fused_load->results[0], 1);
                    } else if (fused_ext) {
                        append_inst_raw(slow_bb, fused_load);
                        append_inst_raw(slow_bb, fused_ext);
                        irb_br(&b, cont_bb, &fused_ext->results[0], 1);
                    } else if (fused_load) {
                        append_inst_raw(slow_bb, fused_load);
                        irb_br(&b, cont_bb, &fused_load->results[0], 1);
                    } else if (!indirect) {
                        irb_br(&b, cont_bb, &i->results[0], 1);
                    } else {
                        irb_br(&b, cont_bb, NULL, 0);
                    }

                    changed = true;
                    break;
                }
            }

            /* C: begin_apply $sSayxSiciM ... end_apply on fixed-layout trivial struct T.
             * Handles both whole-element stores and field read-modify-write sequences. */
            if (i->op == IR_BEGIN_APPLY_OP && i->operand_count == 3 && i->result_count == 2) {
                IrValue *idx_v = i->operands[1];
                IrValue *arr_a = i->operands[2];
                IrValue *elem_a = i->results[0];
                IrValue *tok = i->results[1];
                const Ty *elem_ty = elem_a->ty;
                LfpArrChain ch = {0};
                bool witness = m->cx->options && m->cx->options->optimize == ONE_LEVEL_SPEED &&
                               array_modify_witness(m->cx, i);
                if ((witness || (!idx_v->is_addr && callee_is_symbol(i->operands[0], "$sSayxSiciM") &&
                                 (is_lfp_trivial_struct_elem(m->cx, f->generics, elem_ty) ||
                                  retry_element_store(m, i, &pred_cap)))) &&
                    arr_a->is_addr && elem_a->is_addr &&
                    resolve_lfp_arr_chain(m->cx, f->generics, arr_a->ty, elem_ty, &ch) &&
                    is_swift_struct(idx_v->ty, "Int") &&
                    find_single_field(m->cx, idx_v->ty, &ch.int_value_field) &&
                    ty_of_member(m->cx, idx_v->ty, ch.int_value_field, NULL) == i64_ty) {
                    IrInst *end_i = NULL;
                    PtrSet derived = {0};
                    PtrSet body_defs = {0};
                    bool ok = true;
                    uint32_t body_n = 0;
                    for (IrInst *it = i->next; it; it = it->next) {
                        if (it->op == IR_END_APPLY_OP && it->operand_count == 1 && it->operands[0] == tok) {
                            end_i = it;
                            break;
                        }
                        if (++body_n > 12 || !is_safe_modify_body_inst(it, elem_a, &derived)) {
                            ok = false;
                            break;
                        }
                        if (it->op == IR_STRUCT_ELEMENT_ADDR_OP && it->result_count == 1)
                            ptrset_add(arena, &derived, it->results[0]);
                        for (uint32_t j = 0; j < it->result_count; j++)
                            ptrset_add(arena, &body_defs, it->results[j]);
                    }
                    if (ok && end_i && end_i->next && (!witness || closed_modify_region(i, end_i))) {
                        /* Ensure no intermediate result from the body escapes past end_apply. */
                        for (IrInst *it = end_i->next; it && ok; it = it->next) {
                            for (uint32_t k = 0; k < it->operand_count; k++) {
                                if (it->operands[k] == elem_a || it->operands[k] == tok ||
                                    ptrset_has(&body_defs, it->operands[k])) {
                                    ok = false;
                                    break;
                                }
                            }
                        }
                        if (ok) {
                            IrB b = {.m = m, .f = f, .block = bb, .loc = i->loc, .scope = i->scope, .implicit = true};
                            IrBlock *cont_bb = split_block_at(&b, bb, end_i->next);
                            IrBlock *uniq_bb = irb_block(&b);
                            IrBlock *fast_bb = irb_block(&b);
                            IrBlock *slow_bb = irb_block(&b);

                            IrInst *body_insts[16];
                            uint32_t nb_inst = 0;
                            for (IrInst *it = i->next; it && it != end_i; it = it->next)
                                body_insts[nb_inst++] = it;

                            unlink_inst(i);
                            for (uint32_t k = 0; k < nb_inst; k++) unlink_inst(body_insts[k]);
                            unlink_inst(end_i);
                            ptrset_add(arena, skip, i);

                            irb_at(&b, bb);
                            IrValue *raw_addr = NULL;
                            IrValue *bits = lfp_extract_arr_bits_addr(&b, i64_ty, &ch, arr_a, &raw_addr);
                            if (witness) idx_v = irb_load(&b, idx_v, IR_F_TRIVIAL);
                            IrValue *idx_w = irb_field(&b, idx_v, ch.int_value_field);
                            IrValue *nonnat = lfp_is_nonnative(&b, i64_ty, i1_ty, bits);
                            irb_cond_br(&b, nonnat, slow_bb, uniq_bb);

                            irb_at(&b, uniq_bb);
                            IrValue *is_u = irb_inst(&b, IR_IS_UNIQUE_OP, &raw_addr, 1, NULL, NULL, 0)->results[0];
                            irb_cond_br(&b, is_u, fast_bb, slow_bb);

                            irb_at(&b, fast_bb);
                            IrValue *fast_elem = lfp_checked_elem_addr(&b, i64_ty, i1_ty, raw_ptr_ty, elem_ty, bits, idx_w);
                            uint32_t vc = f->value_count;
                            IrValue **vmap = ONE_NEW_N(arena, IrValue *, vc ? vc : 1);
                            if (elem_a->id < vc) vmap[elem_a->id] = fast_elem;
                            bool cloned_ok = true;
                            for (uint32_t k = 0; k < nb_inst; k++) {
                                IrInst *ci = clone_inst_with_map(&b, body_insts[k], vmap, vc);
                                if (!ci) { cloned_ok = false; break; }
                                for (uint32_t j = 0; j < body_insts[k]->result_count; j++) {
                                    uint32_t oid = body_insts[k]->results[j]->id;
                                    if (oid < vc && j < ci->result_count) vmap[oid] = ci->results[j];
                                }
                            }
                            if (cloned_ok) {
                                irb_br(&b, cont_bb, NULL, 0);
                            } else {
                                irb_br(&b, slow_bb, NULL, 0);
                            }

                            irb_at(&b, slow_bb);
                            append_inst_raw(slow_bb, i);
                            for (uint32_t k = 0; k < nb_inst; k++) append_inst_raw(slow_bb, body_insts[k]);
                            append_inst_raw(slow_bb, end_i);
                            irb_br(&b, cont_bb, NULL, 0);

                            changed = true;
                            break;
                        }
                    }
                }
            }

            i = i->next;
        }
    }
    if (changed) ir_preds(f);
    return changed;
}

static bool is_guarded_arr_invariant(const NatLoop *nl, const IrValue *root, bool need_unique,
                                     const PtrSet *own_slow_bbs, const PtrSet *own_ops,
                                     bool allow_heap_elem_stores) {
    for (uint32_t bi = 0; bi < nl->block_count; bi++) {
        const IrBlock *bb = nl->blocks[bi];
        if (root->is_addr && ptrset_has(own_slow_bbs, bb)) continue;
        for (const IrInst *i = bb->first; i; i = i->next) {
            if (root->is_addr && ptrset_has(own_ops, i)) continue;
            if (!root->is_addr && (i->op == IR_COPY_ADDR_OP ||
                (i->op == IR_STORE_OP && !is_local_alloc(strip_addr_root(i->operands[1])))))
                return false;
            if (i->op == IR_STORE_OP && i->operand_count == 2) {
                IrValue *dst = strip_addr_root(i->operands[1]);
                if (dst == root) return false;
                if (root->is_addr && !addrs_disjoint(dst, root)) {
                    /* Allow stores to checked heap element addresses derived from `index_addr`
                     * of an Array buffer; they cannot overwrite the Array header stack slot. */
                    if (allow_heap_elem_stores && is_local_alloc(root)) {
                        const IrValue *hv = i->operands[1];
                        for (int step = 0; step < 12 && hv && hv->def; step++) {
                            IrOp hop = hv->def->op;
                            if ((hop == IR_BEGIN_ACCESS_OP || hop == IR_STRUCT_ELEMENT_ADDR_OP ||
                                 hop == IR_TUPLE_ELEMENT_ADDR_OP || hop == IR_INDEX_ADDR_OP) &&
                                hv->def->operand_count >= 1) {
                                hv = hv->def->operands[0];
                                continue;
                            }
                            break;
                        }
                        if (hv && hv->def && hv->def->op == IR_POINTER_TO_ADDRESS_OP)
                            continue;
                    }
                    return false;
                }
                if (need_unique && strip_addr_chain(i->operands[0]) == root) return false;
                continue;
            }
            if (i->op == IR_COPY_ADDR_OP && i->operand_count == 2) {
                IrValue *dst = strip_addr_root(i->operands[1]);
                if (dst == root) return false;
                if (root->is_addr && !addrs_disjoint(dst, root)) return false;
                if (need_unique && strip_addr_chain(i->operands[0]) == root) return false;
                continue;
            }
            if (i->op == IR_LOAD_OP || i->op == IR_LOAD_BORROW_OP ||
                i->op == IR_BEGIN_ACCESS_OP || i->op == IR_END_ACCESS_OP ||
                i->op == IR_END_BORROW_OP || i->op == IR_COND_FAIL_OP ||
                i->op == IR_DEBUG_VALUE_OP || i->op == IR_FIX_LIFETIME_OP ||
                i->op == IR_COPY_VALUE_OP || i->op == IR_BEGIN_BORROW_OP ||
                i->op == IR_MOVE_VALUE_OP || i->op == IR_UNCHECKED_OWNERSHIP_OP ||
                i->op == IR_STRUCT_ELEMENT_ADDR_OP || i->op == IR_ADDRESS_TO_POINTER_OP ||
                i->op == IR_IS_UNIQUE_OP) {
                continue;
            }
            if (ir_may_call(i) || ir_may_suspend(i) || ir_may_yield(i)) {
                if (i->op == IR_APPLY_OP && i->operand_count >= 1 &&
                    is_fp_lit_init_callee(i->operands[0])) {
                    continue;
                }
                IrValue *ro_root = NULL;
                if (is_readonly_array_call(i, &ro_root)) {
                    if (!need_unique) continue;
                    if (is_local_alloc(root) && is_local_alloc(ro_root) &&
                        addrs_disjoint(root, ro_root)) {
                        continue;
                    }
                }
                /* Under Swift COW semantics, mutating a disjoint local array cannot alter `root`. */
                if (!need_unique && is_disjoint_array_mut_call(i, root)) {
                    continue;
                }
                return false;
            }
            if (need_unique) {
                for (uint32_t k = 0; k < i->operand_count; k++) {
                    if (strip_addr_chain(i->operands[k]) == root) return false;
                }
            }
        }
    }
    return true;
}

static bool sweep_dead_header_ops(IrBlock *bb);

static IrValue *record_address_root(IrValue *v, const Dcl **field) {
    *field = NULL;
    while (v->def && (v->def->op == IR_BEGIN_ACCESS_OP ||
                      v->def->op == IR_STRUCT_ELEMENT_ADDR_OP)) {
        if (v->def->op == IR_STRUCT_ELEMENT_ADDR_OP) *field = v->def->at.decl;
        v = v->def->operands[0];
    }
    return v;
}

/* These scalar functions cannot observe an unescaped local buffer.
 * This does not change the order or number of the calls. */
static bool scalar_math_call(OneCx *cx, const IrInst *i) {
    const char *type;
    if (i->op != IR_APPLY_OP || i->operand_count != 2 || i->result_count != 1 ||
        i->operands[1]->is_addr || i->results[0]->is_addr || i->operands[1]->ty != i->results[0]->ty ||
        !is_fp_struct_ty(cx, i->operands[1]->ty, &type, NULL)) return false;
    const IrInst *ref = i->operands[0]->def;
    if (!ref || ref->op != IR_FUNCTION_REF_OP || !ref->at.func || !ref->at.func->is_declaration ||
        !ref->at.func->sig || ref->at.func->sig->rep != IR_REP_C || !ref->at.func->symbol) return false;
    static const char *const names[] = {
        "sin", "cos", "tan", "asin", "acos", "atan", "sinh", "cosh", "tanh",
        "exp", "exp2", "expm1", "log", "log2", "log10", "log1p", "sqrt", "cbrt",
        "fabs", "floor", "ceil", "round", "trunc"
    };
    StrView name = sv_from_cstr(ref->at.func->symbol);
    if (strcmp(type, "FPIEEE32") == 0) {
        if (!name.len || name.ptr[name.len - 1] != 'f') return false;
        --name.len;
    }
    for (unsigned k = 0; k < sizeof names / sizeof *names; ++k)
        if (sv_eq_cstr(name, names[k])) return true;
    return false;
}

/* A single modifying site can keep a private output buffer unique even
 * in a nest with read-only input accessors. Trace every use of the local
 * record, including projections formed before the loop. A copy of the
 * record or a borrow of its array would invalidate this argument. */
static bool private_field_store(IrModule *m, const NatLoop *nl, const GuardedSite *s, IrDom *dom) {
    IrFunc *f = nl->header->func;
    IrValue *root = s->arr_root;
    const TlInfo *layout = tl_info(m->cx, root->ty, f->generics);
    if (!layout || !layout->fixed || layout->addressable || layout->raw_layout ||
        layout->is.address_only || !layout->is.known) return false;
    IrInst *call = s->slow_bb->first, *slow = s->slow_bb->last, *fast = s->fast_bb->last;
    IrInst *index = call->operands[1]->def;
    if (slow->op != IR_BR_OP || fast->op != IR_BR_OP || slow->operand_count || fast->operand_count ||
        slow->at.succs[0].block != fast->at.succs[0].block || call->next->next->next != slow ||
        call->next->operands[0] != s->elem_store->operands[0] ||
        !ty_decl(call->operands[1]->ty) || ty_decl(call->operands[1]->ty) != dcl_known(m->cx, DCL_K_INT))
        return false;
    if (!index || index->op != IR_STRUCT_OP || index->operand_count != 1 || index->operands[0] != s->idx_w) {
        const IrInst *project = s->idx_w->def;
        const Dcl *field;
        if (s->chain_n != 3 || !project || project->op != IR_STRUCT_EXTRACT_OP ||
            project->operands[0] != call->operands[1] ||
            !find_single_field(m->cx, call->operands[1]->ty, &field) || project->at.decl != field) return false;
    }
    IrInst *as_addr = s->bits_val->def->operands[0]->def, *as_ptr = as_addr->operands[0]->def;
    if (as_ptr->results[0]->uses != 1 || as_addr->results[0]->uses != 1 ||
        s->bits_val->uses != (s->bb == s->uniq_bb ? 1u : 3u) || s->base_rp->results[0]->uses != 1 ||
        !(s->elem_store->at.flags & IR_F_TRIVIAL) || !(call->next->at.flags & IR_F_TRIVIAL))
        return false;
    /* Neither the object pointer nor either derived address can escape. */
    IrValue *obj = s->base_rp->operands[0], *slot = s->elem_store->operands[1];
    IrValue *len = s->count_load->operands[0];
    if (obj->uses != 2 || obj->def->operands[0]->uses != 1 || slot->uses != 1 ||
        slot->def->operands[0]->uses != 1 || len->uses != 1 || len->def->operands[0]->uses != 1)
        return false;
    for (IrInst *i = s->fast_bb->first; i != fast; i = i->next) {
        if (i == s->elem_store || i == s->count_load || i == s->oob_cmp || i == s->oob_fail ||
            i->op == IR_INTEGER_LITERAL_OP || i->op == IR_INDEX_ADDR_OP ||
            i->op == IR_POINTER_TO_ADDRESS_OP || i->op == IR_INDEX_RAW_POINTER_OP ||
            is_bi(i, "inttoptr_RawPointer") || is_bi(i, "and_Int64")) continue;
        return false;
    }
    bool initialized = false;
    for (uint32_t bi = 0; bi < f->blocks.count; ++bi) {
        IrBlock *bb = f->blocks.items[bi];
        bool inside = is_in_loop(nl->in_loop, f->block_count, bb);
        for (IrInst *i = bb->first; i; i = i->next) {
            if (inside && i != call && i != call->next->next &&
                (i->op == IR_APPLY_OP || i->op == IR_BEGIN_APPLY_OP || i->op == IR_TRY_APPLY_OP ||
                 ir_may_suspend(i) || ir_may_yield(i)) && !is_readonly_array_call(i, NULL) &&
                (s->chain_n != 3 || !scalar_math_call(m->cx, i))) return false;
            for (uint32_t k = 0; k < i->operand_count; ++k) {
                IrValue *v = i->operands[k];
                if (!v->is_addr) continue;
                const Dcl *field;
                v = record_address_root(v, &field);
                if (v != root || i == as_ptr || i == s->uniq_bb->last->operands[0]->def || i == call) continue;
                switch (i->op) {
                case IR_BEGIN_ACCESS_OP: if (i->at.flags & IR_F_DYNAMIC) return false; break;
                case IR_END_ACCESS_OP: case IR_STRUCT_ELEMENT_ADDR_OP:
                case IR_DEBUG_VALUE_OP: case IR_FIX_LIFETIME_OP: break;
                case IR_STORE_OP:
                    if (initialized || inside || bb != root->def->block || k != 1 ||
                        i->operands[k] != root || !(i->at.flags & (IR_F_INIT | IR_F_TRIVIAL)))
                        return false;
                    initialized = true;
                    break;
                case IR_LOAD_OP:
                    if (field && field != s->chain_fields[0] && (i->at.flags & IR_F_TRIVIAL)) break;
                    if (!(i->at.flags & IR_F_TAKE)) return false;
                    /* fall through */
                case IR_DESTROY_ADDR_OP: case IR_DEALLOC_STACK_OP:
                    /* A direct buffer can exit before its first iteration.
                     * Only the backedge carries evidence from a prior write. */
                    if (inside || field ||
                        !ir_dominates(dom, s->chain_n == 3 ? root->def->block : nl->header, bb)) return false;
                    break;
                default: return false;
                }
            }
        }
    }
    return initialized;
}

static bool has_nested_backedge(const NatLoop *nl, IrDom *dom) {
    uint32_t cap = nl->header->func->block_count;
    for (uint32_t j = 0; j < nl->block_count; ++j) {
        IrBlock *bb = nl->blocks[j];
        for (uint32_t k = 0; k < bb->last->at.succ_count; ++k) {
            IrBlock *dest = bb->last->at.succs[k].block;
            if (dest != nl->header && is_in_loop(nl->in_loop, cap, dest) && ir_dominates(dom, dest, bb))
                return true;
        }
    }
    return false;
}

static bool initialized_record(IrValue *root) {
    if (!is_local_alloc(root)) return false;
    for (IrInst *i = root->def->next; i; i = i->next)
        if (i->op == IR_STORE_OP && i->operands[1] == root &&
            (i->at.flags & (IR_F_TRIVIAL | IR_F_INIT))) return true;
    return false;
}

/* The only writes in a closed group of array accesses are scalar locals
 * and checked elements. The slow modifying accessor can detach storage,
 * but only on the edge on which that entire field stays on the slow path.
 * A read of a different field remains a value snapshot even when shared. */
static bool closed_field_loop(IrModule *m, const NatLoop *nl, GuardedSite *sites, uint32_t count,
                              IrDom *dom, Arena *arena) {
    if (!count || count > LFP_MAX_HOISTED || nl->block_count > 48) return false;
    IrFunc *f = nl->header->func;
    PtrSet effects = {0};
    for (uint32_t k = 0; k < count; ++k) {
        GuardedSite *s = &sites[k];
        IrValue *root = s->arr_root;
        bool direct = s->chain_n == 3 && count == 1 && s->need_unique;
        if ((!direct && s->chain_n != 4) || is_in_loop(nl->in_loop, f->block_count, value_def_block(root)))
            return false;
        if (root->is_addr && (!initialized_record(root) ||
            !ir_dominates(dom, root->def->block, nl->header))) return false;
        const Ty *arr = direct ? root->ty : ty_of_member(m->cx, root->ty, s->chain_fields[0], f->generics);
        const Dcl **fields = s->chain_fields + !direct;
        LfpArrChain chain;
        if (!is_swift_struct(arr, "Array") || arr->as.nominal.arg_count != 1 ||
            !resolve_lfp_arr_chain(m->cx, f->generics, arr, arr->as.nominal.args[0], &chain) ||
            chain.buffer_field != fields[0] || chain.storage_field != fields[1] ||
            chain.raw_field != fields[2]) return false;
        const Ty *elem = arr->as.nominal.args[0];
        const TlInfo *ti = tl_info(m->cx, elem, f->generics);
        if (!ti || !ti->fixed || !ti->is.known || !ti->is.trivial || ti->is.address_only ||
            ti->addressable || !ti->size) return false;
        IrInst *call = s->slow_bb->first;
        bool native = s->bb == s->uniq_bb;
        if (!call || s->slow_bb->preds.count != (s->need_unique && !native ? 2u : 1u)) return false;
        if (!s->need_unique) {
            if (s->elem_store || call->op != IR_APPLY_OP || call->operand_count != 4 ||
                !callee_is_symbol(call->operands[0], "$sSayxSicig") ||
                !is_local_alloc(call->operands[1]) || call->operands[1]->ty != elem ||
                call->operands[1]->def->block != s->bb ||
                call->operands[3]->ty != arr) return false;
            /* A direct projection of an immutable value can reuse its
             * header across stores. A surrounding borrow must stay open
             * through the loop, including its backedges. */
            if (count == 1) {
                IrInst *field = call->operands[3]->def, *index = call->operands[2]->def;
                if (root->is_addr) return false;
                if (root->def) {
                    if (root->def->op != IR_BEGIN_BORROW_OP) return false;
                    for (uint32_t j = 0; j < nl->block_count; ++j)
                        for (IrInst *i = nl->blocks[j]->first; i; i = i->next)
                            if (i->op == IR_END_BORROW_OP && i->operands[0] == root) return false;
                } else if (root->block != f->blocks.items[0]) return false;
                IrInst *tail = call->next;
                if (tail && tail->op == IR_LOAD_OP && tail->operands[0] == call->operands[1] &&
                    (tail->at.flags & IR_F_TRIVIAL)) {
                    /* Keep a getter that forwards one loaded value in its
                     * enclosing loop. Splitting that loop can exceed the
                     * inline budget before the inner maps are combined. */
                    if (has_nested_backedge(nl, dom)) return false;
                    tail = tail->next;
                }
                return field && field->op == IR_STRUCT_EXTRACT_OP && field->operands[0] == root &&
                       field->at.decl == s->chain_fields[0] &&
                       index && index->op == IR_STRUCT_OP && index->operand_count == 1 &&
                       index->operands[0] == s->idx_w && tail == s->slow_bb->last &&
                       tail->op == IR_BR_OP;
            }
        } else {
            if (!native && (s->uniq_bb->preds.count != 1 ||
                s->uniq_bb->first != s->uniq_bb->last->operands[0]->def ||
                s->uniq_bb->first->next != s->uniq_bb->last)) return false;
            IrValue *raw = s->raw_addr;
            for (int j = 0; j < 3; ++j) {
                if (!raw->def || raw->def->op != IR_STRUCT_ELEMENT_ADDR_OP) return false;
                raw = raw->def->operands[0];
            }
            IrInst *load = s->bits_val->def;
            if (!load || load->op != IR_LOAD_OP || !load->operands[0]->def ||
                load->operands[0]->def->op != IR_POINTER_TO_ADDRESS_OP) return false;
            IrInst *ptr = load->operands[0]->def->operands[0]->def;
            IrInst *idx = s->elem_store ? s->elem_store->operands[1]->def : NULL;
            IrInst *base = idx && idx->op == IR_INDEX_ADDR_OP ? idx->operands[0]->def : NULL;
            if (!ptr || ptr->op != IR_ADDRESS_TO_POINTER_OP || ptr->operands[0] != s->raw_addr ||
                !base || base->op != IR_POINTER_TO_ADDRESS_OP || base->operands[0]->def != s->base_rp ||
                idx->operands[1] != s->idx_w || s->elem_store->operands[0]->ty != elem ||
                call->op != IR_BEGIN_APPLY_OP || call->operand_count != 3 || call->result_count != 2 ||
                !callee_is_symbol(call->operands[0], "$sSayxSiciM") || call->operands[2] != raw ||
                call->results[0]->uses != 1 || call->results[1]->uses != 1) return false;
            IrInst *store = call->next, *end = store ? store->next : NULL;
            if (!store || store->op != IR_STORE_OP || store->operands[1] != call->results[0] ||
                store->operands[0]->ty != elem || !end || end->op != IR_END_APPLY_OP ||
                end->operands[0] != call->results[1]) return false;
            ptrset_add(arena, &effects, s->elem_store);
            ptrset_add(arena, &effects, store);
            ptrset_add(arena, &effects, end);
            if (count == 1) return private_field_store(m, nl, s, dom);
        }
        ptrset_add(arena, &effects, call);
    }
    for (uint32_t k = 0; k < nl->block_count; ++k) {
        for (IrInst *i = nl->blocks[k]->first; i; i = i->next) {
            switch (i->op) {
            case IR_STORE_OP: {
                if (!(i->at.flags & IR_F_TRIVIAL)) return false;
                if (ptrset_has(&effects, i)) break;
                IrValue *dst = strip_addr_root(i->operands[1]);
                if (!is_local_alloc(dst)) return false;
                for (uint32_t j = 0; j < count; ++j)
                    if (dst == sites[j].arr_root) return false;
                break;
            }
            case IR_LOAD_OP: if (!(i->at.flags & IR_F_TRIVIAL)) return false; break;
            case IR_APPLY_OP: case IR_BEGIN_APPLY_OP: case IR_END_APPLY_OP:
                if (!ptrset_has(&effects, i)) return false;
                break;
            case IR_BEGIN_ACCESS_OP: if (i->at.flags & IR_F_DYNAMIC) return false; break;
            case IR_BUILTIN_OP:
                if (!scalar_arithmetic(i) && !is_bi(i, "castBitPatternFromBridgeObject") &&
                    !is_bi(i, "inttoptr_RawPointer")) return false;
                break;
            case IR_BR_OP: case IR_COND_BR_OP: case IR_COND_FAIL_OP: case IR_DEBUG_VALUE_OP:
            case IR_STRUCT_EXTRACT_OP: case IR_STRUCT_OP: case IR_STRUCT_ELEMENT_ADDR_OP:
            case IR_ALLOC_STACK_OP: case IR_DEALLOC_STACK_OP: case IR_FUNCTION_REF_OP:
            case IR_LOAD_BORROW_OP: case IR_END_BORROW_OP: case IR_END_ACCESS_OP:
            case IR_ADDRESS_TO_POINTER_OP: case IR_POINTER_TO_ADDRESS_OP: case IR_IS_UNIQUE_OP:
            case IR_INDEX_ADDR_OP: case IR_INDEX_RAW_POINTER_OP: case IR_TUPLE_EXTRACT_OP:
            case IR_INTEGER_LITERAL_OP: case IR_FLOAT_LITERAL_OP: break;
            default: return false;
            }
        }
    }
    return true;
}

static IrBlock *emit_array_header(IrModule *m, IrFunc *f, IrBlock *cur_ph, HoistGroup *hg,
                                  const Ty *i64_ty, const Ty *i1_ty, const Ty *raw_ptr_ty) {
    IrInst *ph_br = cur_ph->last;
    SrcLoc loc = ph_br->loc;
    IrB b = {.m = m, .f = f, .block = cur_ph, .loc = loc, .implicit = true};

    IrBlock *ph_done = split_block_at(&b, cur_ph, ph_br);
    IrBlock *ph_nat = irb_block(&b);
    IrBlock *ph_slow = irb_block(&b);
    IrBlock *ph_uniq = hg->need_unique ? irb_block(&b) : NULL;

    IrValue *p_base = irb_param(&b, ph_done, raw_ptr_ty, false, IR_NONE);
    IrValue *p_cnt = irb_param(&b, ph_done, i64_ty, false, IR_NONE);

    irb_at(&b, cur_ph);
    IrValue *root = hg->arr_root;
    IrValue *borrow = root->is_addr ? NULL : irb_borrow(&b, root);
    IrValue *raw_addr = borrow ? borrow : root;
    for (uint32_t k = 0; k < hg->chain_n; k++)
        raw_addr = irb_field(&b, raw_addr, hg->chain_fields[k]);
    IrValue *bits;
    if (borrow) {
        bits = emit_bi(&b, "castBitPatternFromBridgeObject", i64_ty, &raw_addr, 1);
        irb_end_borrow(&b, borrow);
    } else {
        IrValue *rp = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &raw_addr, 1, NULL, NULL, 0)->results[0];
        IrValue *bits_a = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, rp, i64_ty);
        bits = irb_load(&b, bits_a, IR_F_TRIVIAL);
    }

    IrValue *zero = irb_int(&b, i64_ty, 0);
    IrValue *nmask = irb_int(&b, i64_ty, k_nonnative_mask);
    IrValue *flags = emit_bi(&b, "and_Int64", i64_ty, (IrValue *const[]){bits, nmask}, 2);
    IrValue *has_tag = emit_bi(&b, "cmp_ne_Int64", i1_ty, (IrValue *const[]){flags, zero}, 2);
    IrValue *is_null = emit_bi(&b, "cmp_eq_Int64", i1_ty, (IrValue *const[]){bits, zero}, 2);
    IrValue *nonnative = emit_bi(&b, "or_Int1", i1_ty, (IrValue *const[]){has_tag, is_null}, 2);
    irb_cond_br(&b, nonnative, ph_slow, ph_uniq ? ph_uniq : ph_nat);

    if (ph_uniq) {
        irb_at(&b, ph_uniq);
        IrValue *is_u = irb_inst(&b, IR_IS_UNIQUE_OP, &raw_addr, 1, NULL, NULL, 0)->results[0];
        irb_cond_br(&b, is_u, ph_nat, ph_slow);
    }

    irb_at(&b, ph_nat);
    IrValue *pmask = irb_int(&b, i64_ty, k_bridge_ptr_mask);
    IrValue *ptr_i = emit_bi(&b, "and_Int64", i64_ty, (IrValue *const[]){bits, pmask}, 2);
    IrValue *ptr = emit_bi(&b, "inttoptr_RawPointer", raw_ptr_ty, &ptr_i, 1);
    IrValue *off16 = irb_int(&b, i64_ty, k_array_count_offset);
    IrValue *cnt_rp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP,
                               (IrValue *const[]){ptr, off16}, 2, NULL, NULL, 0)->results[0];
    IrValue *cnt_ad = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, cnt_rp, i64_ty);
    IrValue *cnt = irb_load(&b, cnt_ad, IR_F_TRIVIAL);
    IrValue *off32 = irb_int(&b, i64_ty, k_array_elem_offset);
    IrValue *base_rp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP,
                                (IrValue *const[]){ptr, off32}, 2, NULL, NULL, 0)->results[0];
    irb_br(&b, ph_done, (IrValue *const[]){base_rp, cnt}, 2);

    irb_at(&b, ph_slow);
    IrValue *null_rp = emit_bi(&b, "inttoptr_RawPointer", raw_ptr_ty, &zero, 1);
    irb_br(&b, ph_done, (IrValue *const[]){null_rp, zero}, 2);

    hg->hoisted_base = p_base;
    hg->hoisted_count = p_cnt;
    return ph_done;
}

/* Extend one branch edge with a new final argument. */
static void append_edge_value(IrInst *term, uint32_t edge, IrValue *value, Arena *arena) {
    IrAttrs at = term->at;
    uint32_t n = term->operand_count, at_index = at.succs[edge].first + at.succs[edge].count;
    IrValue **args = ONE_NEW_N(arena, IrValue *, n + 1);
    for (uint32_t k = 0; k < n; ++k) args[k + (k >= at_index)] = term->operands[k];
    args[at_index] = value;
    ++at.succs[edge].count;
    for (uint32_t k = edge + 1; k < at.succ_count; ++k) ++at.succs[k].first;
    IrBlock *bb = term->block;
    IrB b = {.m = bb->func->module, .f = bb->func, .block = bb,
             .loc = term->loc, .scope = term->scope, .implicit = true};
    ir_remove(term);
    irb_inst(&b, term->op, args, n + 1, &at, NULL, 0);
}

/* An output copied from a shared input may detach on its first write.
 * Keep a successful check only across iterations where the sole store
 * is a checked element write to a private, unobserved buffer. Every
 * modifying accessor clears the fact. Keep all native and bounds tests. */
static bool reuse_private_checks(IrModule *m, IrFunc *f, Arena *arena) {
    bool possible = false;
    for (uint32_t k = 0; k < f->blocks.count; ++k) {
        IrInst *t = f->blocks.items[k]->last;
        if (t && t->op == IR_COND_BR_OP && t->prev && t->prev->op == IR_IS_UNIQUE_OP) {
            possible = true;
            break;
        }
    }
    if (!possible || f->blocks.count >= LFP_MAX_BLOCKS) return false;
    ir_preds(f);
    IrDom *dom = ir_dom(f, arena);
    if (!dom) return false;
    NatLoop loops[LFP_MAX_LOOPS];
    uint32_t count = collect_loops(f, arena, dom, loops, LFP_MAX_LOOPS), cap = f->block_count;
    /* Finish inspecting the original loop membership and dominance tables
     * before adding any blocks. Each loop has exactly one backedge. */
    typedef struct { GuardedSite site; IrBlock *pre, *head, *back; unsigned edge; } WritePlan;
    WritePlan plans[LFP_MAX_LOOPS];
    uint32_t n = 0;
    for (uint32_t k = 0; k < count; ++k) {
        NatLoop *nl = &loops[k];
        IrBlock *head = nl->header;
        if (head->preds.count != 2 || nl->block_count > 48) continue;
        IrBlock *pre = head->preds.items[0], *back = head->preds.items[1];
        if (is_in_loop(nl->in_loop, cap, pre)) { IrBlock *t = pre; pre = back; back = t; }
        if (is_in_loop(nl->in_loop, cap, pre) || !is_in_loop(nl->in_loop, cap, back) ||
            pre->last->op != IR_BR_OP || back->params.count || back->preds.count != 2 ||
            (back->last->op != IR_BR_OP && back->last->op != IR_COND_BR_OP)) continue;
        unsigned edge = back->last->at.succs[0].block != head;
        if (back->last->at.succ_count == 2 && back->last->at.succs[1 - edge].block == head) continue;
        for (uint32_t j = 0; j < nl->block_count; ++j) {
            GuardedSite site;
            if (!match_guarded_site(nl->blocks[j], nl, cap, &site) &&
                !match_native_store(nl->blocks[j], nl, cap, 3, &site)) continue;
            if (!site.need_unique || site.chain_n != 3 || !site.elem_store || site.uniq_bb->last->operands[0]->uses != 1 ||
                site.fast_bb->last->op != IR_BR_OP || site.fast_bb->last->at.succs[0].block != back ||
                !closed_field_loop(m, nl, &site, 1, dom, arena)) continue;
            plans[n++] = (WritePlan){site, pre, head, back, edge};
            break;
        }
    }
    if (!n || f->blocks.count + n > LFP_MAX_BLOCKS) return false;
    for (uint32_t k = 0; k < n; ++k) {
        GuardedSite site = plans[k].site;
        IrBlock *pre = plans[k].pre, *head = plans[k].head, *back = plans[k].back;
        IrB b = {.m = m, .f = f, .loc = site.bb->last->loc, .implicit = true};
        const Ty *bit = ty_builtin(m->cx, "Int1");
        IrValue *prior = irb_param(&b, head, bit, false, IR_NONE);
        IrValue *next = irb_param(&b, back, bit, false, IR_NONE);
        IrBlock *gate = irb_block(&b);
        if (site.bb == site.uniq_bb) {
            /* The native edge has folded away. Split off only the
             * uniqueness test, keeping the header load on both paths. */
            IrInst *br = site.bb->last, *check = br->prev;
            unlink_inst(br);
            unlink_inst(check);
            append_inst_raw(gate, check);
            append_inst_raw(gate, br);
            irb_at(&b, site.bb);
            irb_cond_br(&b, prior, site.fast_bb, gate);
        } else {
            site.bb->last->at.succs[1].block = gate;
            irb_at(&b, gate);
            irb_cond_br(&b, prior, site.fast_bb, site.uniq_bb);
        }
        IrAttrs lit = {.ty = bit, .text = sv_from_cstr("0")};
        IrValue *no = ir_insert_before(pre->last, IR_INTEGER_LITERAL_OP, NULL, 0, &lit, NULL, 0)->results[0];
        lit.text = sv_from_cstr("1");
        IrValue *yes = ir_insert_before(pre->last, IR_INTEGER_LITERAL_OP, NULL, 0, &lit, NULL, 0)->results[0];
        append_edge_value(pre->last, 0, no, arena);
        append_edge_value(site.fast_bb->last, 0, yes, arena);
        append_edge_value(site.slow_bb->last, 0, no, arena);
        append_edge_value(back->last, plans[k].edge, next, arena);
    }
    return true;
}

/* The only modification of this exclusive argument is an element swap.
 * A successful swap of trivial elements leaves a unique native header
 * intact. A shared buffer stays on the original path for the entire loop,
 * even if a call detaches it. */
static bool closed_swap_loop(const NatLoop *loop, IrDom *dom, IrInst *swap, IrInst *access) {
    IrValue *root = access->operands[0];
    /* The argument arrives initialized. Do not speculate a header read
     * across a take, an escape or a previous access, even on zero trips. */
    IrFunc *f = loop->header->func;
    for (uint32_t k = 0; k < f->blocks.count; ++k) {
        IrBlock *bb = f->blocks.items[k];
        if (ir_dominates(dom, loop->header, bb)) continue;
        for (IrInst *i = bb->first; i; i = i->next) {
            if (i->op == IR_DEBUG_VALUE_OP) continue;
            for (uint32_t j = 0; j < i->operand_count; ++j)
                if (i->operands[j] == root) return false;
        }
    }
    for (uint32_t k = 0; k < loop->block_count; ++k) {
        for (IrInst *i = loop->blocks[k]->first; i; i = i->next) {
            if (i == swap || i == access) continue;
            for (uint32_t j = 0; j < i->operand_count; ++j)
                if (i->operands[j] == root) return false;
            switch (i->op) {
            case IR_STORE_OP:
                if (!(i->at.flags & IR_F_TRIVIAL) || !is_local_alloc(i->operands[1])) return false;
                break;
            case IR_LOAD_OP: if (!(i->at.flags & IR_F_TRIVIAL)) return false; break;
            case IR_APPLY_OP:
                if (!is_readonly_array_call(i, NULL) || i->operand_count != 4 ||
                    !is_local_alloc(i->operands[1]) || !is_swift_struct(i->operands[1]->ty, "Int") ||
                    i->operands[0]->def->at.func->is_dynamic_replaceable) return false;
                break;
            case IR_BUILTIN_OP:
                if (!scalar_arithmetic(i) && !is_bi(i, "inttoptr_RawPointer") &&
                    !is_bi(i, "ptrtoint_Int64") && !is_bi(i, "castBitPatternFromBridgeObject"))
                    return false;
                break;
            case IR_BR_OP: case IR_COND_BR_OP: case IR_COND_FAIL_OP: case IR_DEBUG_VALUE_OP:
            case IR_INTEGER_LITERAL_OP: case IR_STRUCT_OP: case IR_STRUCT_EXTRACT_OP:
            case IR_TUPLE_EXTRACT_OP: case IR_INDEX_RAW_POINTER_OP: case IR_INDEX_ADDR_OP:
            case IR_POINTER_TO_ADDRESS_OP: case IR_ALLOC_STACK_OP: case IR_DEALLOC_STACK_OP:
            case IR_END_ACCESS_OP: case IR_FUNCTION_REF_OP: break;
            default: return false;
            }
        }
    }
    return true;
}

static bool version_swap(IrModule *m, IrFunc *f, Arena *arena, IrInst *call, bool early) {
    if (call->operand_count != 4 || call->result_count || (call->at.flags & (IR_F_THROWS | IR_F_AWAIT)))
        return false;
    IrInst *ref = call->operands[0]->def, *access = call->operands[3]->def;
    if (!ref || ref->op != IR_FUNCTION_REF_OP || !ref->at.func || ref->at.func->is_dynamic_replaceable ||
        !access || access->op != IR_BEGIN_ACCESS_OP || access->at.number != IR_ACCESS_MODIFY ||
        access->block != call->block || (access->at.flags & IR_F_DYNAMIC) || call->operands[3]->uses != 2)
        return false;
    const Dcl *d = ref->at.func->decl;
    if (!d || d->kind != DCL_FUNC || !sv_eq_cstr(d->name, "swapAt")) return false;
    IrValue *root = access->operands[0];
    const Ty *arr = root->ty;
    if (!is_swift_struct(arr, "Array") || arr->as.nominal.arg_count != 1) return false;
    const Dcl *owner = d->parent && d->parent->kind == DCL_PROTOCOL ? d->parent : dcl_nominal(m->cx, d);
    const Dcl *module = dcl_module_of(ty_decl(arr));
    if (!owner || owner->kind != DCL_PROTOCOL || !sv_eq_cstr(owner->name, "MutableCollection") ||
        dcl_module_of(owner) != module || dcl_module_of(d) != module) return false;
    const IrSig *sig = ref->at.func->sig;
    if (!sig || sig->rep != IR_REP_METHOD || sig->async || sig->error || sig->coro != IR_CORO_NONE ||
        sig->param_count != 3 || sig->result_count || sig->params[2].conv != IR_INDIRECT_INOUT ||
        sig->params[0].conv != IR_INDIRECT_IN_GUARANTEED ||
        sig->params[1].conv != IR_INDIRECT_IN_GUARANTEED) return false;
    const Ty *elem = arr->as.nominal.args[0], *idx = call->operands[1]->ty;
    LfpArrChain chain;
    const Dcl *value;
    const TlInfo *layout = tl_info(m->cx, elem, f->generics);
    if (!layout || !layout->fixed || !layout->is.known || !layout->is.trivial || !layout->size ||
        layout->is.address_only || layout->addressable || layout->raw_layout || layout->align > 16 ||
        !resolve_lfp_arr_chain(m->cx, f->generics, arr, elem, &chain) ||
        !is_swift_struct(idx, "Int") || !find_single_field(m->cx, idx, &value) ||
        !is_builtin_ty(ty_of_member(m->cx, idx, value, f->generics), "Int64")) return false;
    IrValue *index[2];
    for (unsigned k = 0; k < 2; ++k) {
        IrValue *arg = call->operands[1+k];
        if (arg->ty != idx || !is_local_alloc(arg) || arg->def->block != call->block || arg->uses != 3)
            return false;
        IrInst *store = arg->def->next;
        IrInst *pop = k ? call->next : call->next->next;
        if (store->op != IR_STORE_OP || store->operands[1] != arg || !(store->at.flags & IR_F_TRIVIAL) ||
            !pop || pop->op != IR_DEALLOC_STACK_OP || pop->operands[0] != arg)
            return false;
        index[k] = store->operands[0];
    }
    if (f->blocks.count + 8 >= LFP_MAX_BLOCKS) return false;
    if (early) {
        /* Equal indices return before either subscript is evaluated.
         * Preserve that edge before lowering the individual accesses. */
        IrInst *first = call->operands[1]->def, *second = call->operands[2]->def;
        IrInst *end = call->next->next->next;
        if (access->next != ref || ref->results[0]->uses != 1 || ref->next != first ||
            first->next->next != second || second->next->next != call ||
            !end || end->op != IR_END_ACCESS_OP || end->operands[0] != call->operands[3]) return false;
        IrB b = {.m = m, .f = f, .block = call->block, .loc = call->loc, .implicit = true};
        IrBlock *work = split_block_at(&b, b.block, access);
        IrBlock *done = split_block_at(&b, work, end->next);
        IrValue *x = irb_field(&b, index[0], value), *y = irb_field(&b, index[1], value);
        IrValue *eq = emit_bi(&b, "cmp_eq_Int64", ty_builtin(m->cx, "Int1"), (IrValue *[]){x, y}, 2);
        irb_cond_br(&b, eq, done, work);
        irb_at(&b, work);
        irb_br(&b, done, NULL, 0);
        return true;
    }
    if (!is_func_param_addr(root) || !private_storage_root(root)) return false;
    uint32_t cap = f->block_count;
    NatLoop loops[LFP_MAX_LOOPS];
    IrDom *dom = ir_dom(f, arena);
    if (!dom) return false;
    uint32_t n = collect_loops(f, arena, dom, loops, LFP_MAX_LOOPS);
    for (uint32_t k = 0; k < n; ++k) {
        NatLoop *l = &loops[k];
        if (!is_in_loop(l->in_loop, cap, call->block) || !closed_swap_loop(l, dom, call, access)) continue;
        IrBlock *ph = ensure_preheader(f, arena, l, cap);
        if (!ph) return false;
        const Ty *word = ty_builtin(m->cx, "Int64"), *bit = ty_builtin(m->cx, "Int1");
        HoistGroup group = {.arr_root = root, .chain_n = 3, .need_unique = true,
            .chain_fields = {chain.buffer_field, chain.storage_field, chain.raw_field}};
        emit_array_header(m, f, ph, &group, word, bit, ty_builtin(m->cx, "RawPointer"));
        IrB b = {.m = m, .f = f, .block = call->block, .loc = call->loc, .implicit = true};
        IrBlock *slow = split_block_at(&b, b.block, call);
        IrBlock *done = split_block_at(&b, slow, call->next);
        IrBlock *fast = irb_block(&b);
        IrValue *a = irb_field(&b, index[0], value), *c = irb_field(&b, index[1], value);
        IrValue *count = group.hoisted_count;
        IrValue *x = emit_bi(&b, "cmp_ult_Int64", bit, (IrValue *[]){a, count}, 2);
        IrValue *y = emit_bi(&b, "cmp_ult_Int64", bit, (IrValue *[]){c, count}, 2);
        IrValue *ok = emit_bi(&b, "and_Int1", bit, (IrValue *[]){x, y}, 2);
        irb_cond_br(&b, ok, fast, slow);
        irb_at(&b, slow);
        irb_br(&b, done, NULL, 0);
        irb_at(&b, fast);
        IrValue *base = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, group.hoisted_base, elem);
        IrValue *left = irb_index_addr(&b, base, a), *right = irb_index_addr(&b, base, c);
        IrValue *first = irb_load(&b, left, IR_F_TRIVIAL);
        IrValue *second = irb_load(&b, right, IR_F_TRIVIAL);
        irb_store(&b, second, left, IR_F_TRIVIAL);
        irb_store(&b, first, right, IR_F_TRIVIAL);
        irb_br(&b, done, NULL, 0);
        ir_preds(f);
        return true;
    }
    return false;
}

static bool hoist_guarded_array_ops(IrModule *m, IrFunc *f, Arena *arena,
                                    bool allow_heap_elem_stores) {
    if (f->blocks.count < 2 || f->blocks.count + 8 > LFP_MAX_BLOCKS) return false;
    const Ty *i64_ty = ty_builtin(m->cx, "Int64");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    const Ty *raw_ptr_ty = ty_builtin(m->cx, "RawPointer");
    if (!i64_ty || !i1_ty || !raw_ptr_ty) return false;

    ir_preds(f);
    IrDom *dom = ir_dom(f, arena);
    if (!dom) return false;
    uint32_t bcap = f->block_count;

    NatLoop loops[LFP_MAX_LOOPS];
    uint32_t loop_count = collect_loops(f, arena, dom, loops, LFP_MAX_LOOPS);
    if (!loop_count) return false;

    bool any_changed = false;
    for (uint32_t li = 0; li < loop_count; li++) {
        NatLoop *nl = &loops[li];
        if (f->blocks.count + 16 > LFP_MAX_BLOCKS) break;

        GuardedSite sites[LFP_MAX_SITES];
        uint32_t site_count = 0;
        for (uint32_t bi = 0; bi < nl->block_count && site_count < LFP_MAX_SITES; bi++) {
            GuardedSite gs;
            if (!match_guarded_site(nl->blocks[bi], nl, bcap, &gs)) continue;
            /* Repeating the failed preheader test would send every
             * remaining iteration through the modifying accessor. */
            if (gs.need_unique && gs.elem_store && gs.chain_n == 3 && m->cx->options &&
                m->cx->options->optimize == ONE_LEVEL_SPEED && !m->cx->options->debug_variables &&
                retry_scalar_element(m->cx, gs.elem_store->operands[0]->ty) &&
                after_shared_test(nl->header, gs.arr_root)) continue;
            IrBlock *rdb = value_def_block(gs.arr_root);
            if (!rdb || !ir_dominates(dom, rdb, nl->header)) continue;
            if (!gs.arr_root->is_addr && gs.chain_n != 4) {
                LfpArrChain chain;
                const Ty *ty = gs.arr_root->ty;
                if (is_in_loop(nl->in_loop, bcap, rdb) || gs.need_unique || gs.elem_store ||
                    ty->as.nominal.arg_count != 1 ||
                    !resolve_lfp_arr_chain(m->cx, f->generics, ty, ty->as.nominal.args[0], &chain) ||
                    gs.chain_fields[0] != chain.buffer_field || gs.chain_fields[1] != chain.storage_field ||
                    gs.chain_fields[2] != chain.raw_field) continue;
            }
            sites[site_count++] = gs;
        }
        /* Do not make a group of otherwise hoistable sites depend on
         * the stricter single-writer proof for a folded native test. */
        if (!site_count && m->cx->options && m->cx->options->optimize == ONE_LEVEL_SPEED &&
            !m->cx->options->debug_variables && nl->block_count <= 48) {
            for (uint32_t bi = 0; bi < nl->block_count; ++bi) {
                if (!match_native_store(nl->blocks[bi], nl, bcap, 4, sites)) continue;
                if (ir_dominates(dom, value_def_block(sites->arr_root), nl->header)) {
                    site_count = 1;
                    break;
                }
            }
        }
        if (!site_count) continue;
        bool fields = false;
        for (uint32_t k = 0; k < site_count; ++k) fields |= sites[k].chain_n == 4;
        if (fields && (!m->cx->options || m->cx->options->optimize != ONE_LEVEL_SPEED ||
                       m->cx->options->debug_variables ||
                       !closed_field_loop(m, nl, sites, site_count, dom, arena))) continue;

        HoistGroup groups[LFP_MAX_HOISTED];
        uint32_t group_count = 0;
        for (uint32_t si = 0; si < site_count; si++) {
            HoistGroup *hg = NULL;
            for (uint32_t g = 0; g < group_count; g++) {
                if (same_array_path(&groups[g], &sites[si])) { hg = &groups[g]; break; }
            }
            if (!hg) {
                if (group_count >= LFP_MAX_HOISTED) continue;
                hg = &groups[group_count++];
                memset(hg, 0, sizeof *hg);
                hg->arr_root = sites[si].arr_root;
                hg->chain_n = sites[si].chain_n;
                memcpy(hg->chain_fields, sites[si].chain_fields, sizeof hg->chain_fields);
                hg->need_unique = sites[si].need_unique;
            } else if (sites[si].need_unique) {
                hg->need_unique = true;
            }
        }

        uint32_t keep = fields ? group_count : 0;
        for (uint32_t g = 0; !fields && g < group_count; g++) {
            PtrSet own_slow = {0}, own_ops = {0};
            for (uint32_t si = 0; si < site_count; si++) {
                if (!same_array_path(&groups[g], &sites[si])) continue;
                ptrset_add(arena, &own_slow, sites[si].slow_bb);
                if (sites[si].elem_store) ptrset_add(arena, &own_ops, sites[si].elem_store);
                if (sites[si].uniq_bb && sites[si].uniq_bb->last)
                    ptrset_add(arena, &own_ops, sites[si].uniq_bb->last->operands[0]->def);
                for (IrInst *it = sites[si].bb->first; it && it != sites[si].bb->last; it = it->next) {
                    if (it->op == IR_BEGIN_ACCESS_OP || it->op == IR_END_ACCESS_OP ||
                        it->op == IR_STRUCT_ELEMENT_ADDR_OP || it->op == IR_ADDRESS_TO_POINTER_OP ||
                        it->op == IR_POINTER_TO_ADDRESS_OP || it->op == IR_LOAD_OP) {
                        ptrset_add(arena, &own_ops, it);
                    }
                }
            }
            if (!is_guarded_arr_invariant(nl, groups[g].arr_root, groups[g].need_unique,
                                          &own_slow, &own_ops, allow_heap_elem_stores)) {
                continue;
            }
            groups[keep++] = groups[g];
        }
        group_count = keep;
        if (!group_count) continue;
        if (f->blocks.count + group_count * 4 + 4 > LFP_MAX_BLOCKS) continue;

        IrBlock *ph = ensure_preheader(f, arena, nl, bcap);
        if (!ph || !ph->last) continue;

        for (uint32_t g = 0; g < group_count; g++)
            ph = emit_array_header(m, f, ph, &groups[g], i64_ty, i1_ty, raw_ptr_ty);

        typedef struct LfpRepl { uint32_t old_id; IrValue *new_v; } LfpRepl;
        LfpRepl *repls = ONE_NEW_N(arena, LfpRepl, site_count ? site_count : 1);
        uint32_t repl_count = 0;
        bool did_site = false;
        for (uint32_t si = 0; si < site_count; si++) {
            GuardedSite *gs = &sites[si];
            HoistGroup *hg = NULL;
            for (uint32_t g = 0; g < group_count; g++) {
                if (same_array_path(&groups[g], gs)) { hg = &groups[g]; break; }
            }
            if (!hg) continue;

            IrBlock *old_slow = gs->slow_bb;
            IrB bs = {.m = m, .f = f, .block = NULL, .loc = gs->oob_fail->loc, .implicit = true};
            IrBlock *trap_bb = irb_block(&bs);
            irb_at(&bs, trap_bb);
            IrValue *base_i = emit_bi(&bs, "ptrtoint_Int64", i64_ty, &hg->hoisted_base, 1);
            IrValue *zero = irb_int(&bs, i64_ty, 0);
            IrValue *is_nat = emit_bi(&bs, "cmp_ne_Int64", i1_ty, (IrValue *const[]){base_i, zero}, 2);
            irb_inst(&bs, IR_COND_FAIL_OP, &is_nat, 1, &gs->oob_fail->at, NULL, 0);
            irb_br(&bs, old_slow, NULL, 0);

            IrInst *old_br = gs->bb->last;
            IrInst *unique = gs->bb == gs->uniq_bb ? old_br->operands[0]->def : NULL;
            detach_inst(old_br);
            if (unique) detach_inst(unique);
            IrB bb_b = {.m = m, .f = f, .block = gs->bb, .loc = old_br->loc,
                        .scope = old_br->scope, .implicit = true};
            IrValue *oob = emit_bi(&bb_b, "cmp_uge_Int64", i1_ty,
                                   (IrValue *const[]){gs->idx_w, hg->hoisted_count}, 2);
            irb_cond_br(&bb_b, oob, trap_bb, gs->fast_bb);

            repls[repl_count++] = (LfpRepl){.old_id = gs->base_rp->results[0]->id, .new_v = hg->hoisted_base};
            detach_inst(gs->oob_fail);
            detach_inst(gs->oob_cmp);
            if (gs->count_load->results[0]->uses == 0) detach_inst(gs->count_load);
            /* Sweep dead pure/load array-header ops left inside fast_bb and gs->bb. */
            IrBlock *sweep_bbs[2] = {gs->fast_bb, gs->bb};
            for (int sb = 0; sb < 2; sb++) {
                for (int sweep = 0; sweep < 8; sweep++) {
                    bool removed = false;
                    for (IrInst *it = sweep_bbs[sb]->last; it; ) {
                        IrInst *prev = it->prev;
                        if (it->result_count == 1 && it->results[0]->uses == 0 &&
                            (it->op == IR_INDEX_RAW_POINTER_OP || it->op == IR_POINTER_TO_ADDRESS_OP ||
                             it->op == IR_ADDRESS_TO_POINTER_OP || it->op == IR_STRUCT_ELEMENT_ADDR_OP ||
                             it->op == IR_STRUCT_EXTRACT_OP ||
                             (it->op == IR_LOAD_OP && ((it->at.flags & IR_F_TRIVIAL) != 0)) ||
                             it->op == IR_BUILTIN_OP || it->op == IR_INTEGER_LITERAL_OP)) {
                            detach_inst(it);
                            removed = true;
                        }
                        it = prev;
                    }
                    if (!removed) break;
                }
            }
            did_site = true;
        }
        if (did_site) {
            uint32_t vc = f->value_count;
            IrValue **by = ONE_NEW_N(arena, IrValue *, vc ? vc : 1);
            for (uint32_t k = 0; k < repl_count; k++) {
                if (repls[k].old_id < vc) by[repls[k].old_id] = repls[k].new_v;
            }
            ir_replace_uses(f, by);
            /* The base pointer kept the original projection and borrow alive
             * until the replacement above. Drop those now in dependent order. */
            for (uint32_t si = 0; si < site_count; ++si) {
                GuardedSite *gs = &sites[si];
                if (gs->arr_root->is_addr || gs->oob_fail->block) continue;
                sweep_dead_header_ops(gs->fast_bb);
                sweep_dead_header_ops(gs->bb);
            }
            any_changed = true;
            break;
        }
    }

    return any_changed;
}

/* =========================================================================
 * Sub-pass B: version canonical counted FP dot-product loops (alloc_stack
 * iv/sum slots) behind an exact preheader range guard.
 * ========================================================================= */

typedef struct HoistedRead {
    IrBlock *check_bb;
    IrBlock *fast_bb;
    IrBlock *slow_bb;
    IrBlock *cont_bb;
    IrValue *base_rp;
    IrValue *count;
    IrValue *idx_w;
    IrValue *base_off;
    IrValue *res_val;
    const Ty *fp_ty;
    uint32_t elem_size;
} HoistedRead;

static bool is_fp_builtin_ty(const Ty *ty, uint32_t *size_out) {
    if (is_builtin_ty(ty, "FPIEEE64")) { if (size_out) *size_out = 8; return true; }
    if (is_builtin_ty(ty, "FPIEEE32")) { if (size_out) *size_out = 4; return true; }
    return false;
}

static bool match_idx_slot_plus_base(IrValue *idx_w, IrValue *iv_slot, const NatLoop *nl,
                                     uint32_t bcap, IrValue **base_out) {
    *base_out = NULL;
    if (slot_of_loaded_int(idx_w) == iv_slot) return true;
    IrValue *u = strip_val_wraps(idx_w);
    if (!u || !u->def) return false;
    if (is_bi(u->def, "add_Int64") && u->def->operand_count == 2) {
        IrValue *a = u->def->operands[0], *b = u->def->operands[1];
        if (slot_of_loaded_int(a) == iv_slot && !is_in_loop(nl->in_loop, bcap, value_def_block(b))) {
            *base_out = b; return true;
        }
        if (slot_of_loaded_int(b) == iv_slot && !is_in_loop(nl->in_loop, bcap, value_def_block(a))) {
            *base_out = a; return true;
        }
        return false;
    }
    if (u->def->op == IR_TUPLE_EXTRACT_OP && u->def->at.index == 0 &&
        u->def->operand_count == 1 && u->def->operands[0]->def &&
        is_bi(u->def->operands[0]->def, "sadd_with_overflow_Int64") &&
        u->def->operands[0]->def->operand_count >= 2) {
        IrInst *sadd = u->def->operands[0]->def;
        IrValue *a = sadd->operands[0], *b = sadd->operands[1];
        if (slot_of_loaded_int(a) == iv_slot && !is_in_loop(nl->in_loop, bcap, value_def_block(b))) {
            *base_out = b; return true;
        }
        if (slot_of_loaded_int(b) == iv_slot && !is_in_loop(nl->in_loop, bcap, value_def_block(a))) {
            *base_out = a; return true;
        }
    }
    return false;
}

static bool match_hoisted_fp_read_slot(IrBlock *check_bb, IrValue *iv_slot, const NatLoop *nl,
                                       uint32_t bcap, HoistedRead *out) {
    if (!check_bb || !check_bb->last || check_bb->last->op != IR_COND_BR_OP ||
        check_bb->last->at.succ_count != 2) {
        return false;
    }
    IrValue *oob = check_bb->last->operands[0];
    if (!oob->def || !is_bi(oob->def, "cmp_uge_Int64") || oob->def->operand_count != 2) return false;

    IrBlock *slow_bb = check_bb->last->at.succs[0].block;
    IrBlock *fast_bb = check_bb->last->at.succs[1].block;
    if (!is_in_loop(nl->in_loop, bcap, slow_bb) || !is_in_loop(nl->in_loop, bcap, fast_bb))
        return false;
    if (fast_bb->preds.count != 1 || slow_bb->preds.count != 1) return false;
    if (!fast_bb->last || fast_bb->last->op != IR_BR_OP || fast_bb->last->at.succ_count != 1)
        return false;
    if (!slow_bb->last || slow_bb->last->op != IR_BR_OP || slow_bb->last->at.succ_count != 1)
        return false;
    IrBlock *cont_bb = fast_bb->last->at.succs[0].block;
    IrBlock *real_slow = slow_bb;
    if (real_slow->last->at.succs[0].block != cont_bb) {
        /* Allow one hoist_guarded_array_ops trap guard block before the original slow_bb. */
        IrBlock *mid = real_slow->last->at.succs[0].block;
        if (!mid || mid->preds.count != 1 || !mid->last || mid->last->op != IR_BR_OP ||
            mid->last->at.succ_count != 1 || mid->last->at.succs[0].block != cont_bb) {
            return false;
        }
        bool trap_only = true;
        for (const IrInst *it = real_slow->first; it; it = it->next) {
            if (ir_may_call(it) || ir_may_suspend(it) || ir_may_yield(it) || it->op == IR_STORE_OP) {
                trap_only = false; break;
            }
        }
        if (!trap_only) return false;
        real_slow = mid;
    }
    if (cont_bb->params.count != 1) return false;

    IrValue *idx_w = oob->def->operands[0];
    IrValue *count = oob->def->operands[1];
    if (is_in_loop(nl->in_loop, bcap, value_def_block(count))) return false;
    if (fast_bb->last->operand_count != 1) return false;

    IrValue *loaded = fast_bb->last->operands[0];
    if (!loaded->def || loaded->def->op != IR_LOAD_OP || loaded->def->operand_count != 1)
        return false;
    IrValue *ad = loaded->def->operands[0];
    if (!ad->def || ad->def->op != IR_INDEX_ADDR_OP || ad->def->operand_count != 2) return false;
    if (ad->def->operands[1] != idx_w) return false;
    IrValue *base_ad = ad->def->operands[0];
    if (!base_ad->def || base_ad->def->op != IR_POINTER_TO_ADDRESS_OP ||
        base_ad->def->operand_count != 1) {
        return false;
    }
    IrValue *base_rp = base_ad->def->operands[0];
    if (is_in_loop(nl->in_loop, bcap, value_def_block(base_rp))) return false;

    const Ty *elem_ty = loaded->ty;
    uint32_t elem_size = 0;
    const Ty *fp_ty = NULL;
    if (is_fp_builtin_ty(elem_ty, &elem_size)) {
        fp_ty = elem_ty;
    } else if (is_swift_struct(elem_ty, "Double")) {
        elem_size = 8;
        fp_ty = ty_builtin(cont_bb->func->module->cx, "FPIEEE64");
    } else if (is_swift_struct(elem_ty, "Float")) {
        elem_size = 4;
        fp_ty = ty_builtin(cont_bb->func->module->cx, "FPIEEE32");
    } else {
        return false;
    }

    bool saw_getter = false;
    for (const IrInst *i = real_slow->first; i; i = i->next) {
        if (i->op == IR_APPLY_OP && callee_is_symbol(i->operands[0], "$sSayxSicig")) {
            saw_getter = true;
            continue;
        }
        if (ir_may_call(i) || ir_may_suspend(i) || ir_may_yield(i) || i->op == IR_STORE_OP)
            return false;
    }
    if (!saw_getter) return false;

    IrValue *base_off = NULL;
    if (!match_idx_slot_plus_base(idx_w, iv_slot, nl, bcap, &base_off)) return false;

    memset(out, 0, sizeof *out);
    out->check_bb = check_bb;
    out->fast_bb = fast_bb;
    out->slow_bb = slow_bb;
    out->cont_bb = cont_bb;
    out->base_rp = base_rp;
    out->count = count;
    out->idx_w = idx_w;
    out->base_off = base_off;
    out->res_val = cont_bb->params.items[0];
    out->fp_ty = fp_ty;
    out->elem_size = elem_size;
    return true;
}

static bool match_back_bb_dot_and_inc(IrBlock *back_bb, IrValue *iv_slot,
                                      const HoistedRead *ra, const HoistedRead *rb,
                                      const char *fadd_name, const char *fmul_name,
                                      IrValue **sum_slot_out) {
    IrValue *sum_slot = NULL;
    bool saw_sum_store = false, saw_iv_store = false;
    for (const IrInst *i = back_bb->first; i; i = i->next) {
        if (i->op != IR_STORE_OP || i->operand_count != 2) continue;
        IrValue *dst = strip_addr_root(i->operands[1]);
        if (dst == iv_slot) {
            IrValue *v = i->operands[0];
            if (v->def && v->def->op == IR_STRUCT_OP && v->def->operand_count == 1)
                v = v->def->operands[0];
            if (!v->def || !is_bi(v->def, "add_Int64") || v->def->operand_count != 2)
                return false;
            int64_t step = 0;
            if (slot_of_loaded_int(v->def->operands[0]) != iv_slot ||
                !is_int_lit(v->def->operands[1], &step) || step != 1) {
                return false;
            }
            if (saw_iv_store) return false;
            saw_iv_store = true;
            continue;
        }
        if (is_local_alloc(dst)) {
            IrValue *v = i->operands[0];
            if (v->def && v->def->op == IR_STRUCT_OP && v->def->operand_count == 1)
                v = v->def->operands[0];
            if (!v->def || !is_bi(v->def, fadd_name) || v->def->operand_count != 2)
                return false;
            IrValue *a0 = v->def->operands[0], *a1 = v->def->operands[1];
            IrValue *prod = NULL;
            if (slot_of_loaded_int(a0) == dst) prod = a1;
            else if (slot_of_loaded_int(a1) == dst) prod = a0;
            else return false;
            if (!prod->def || !is_bi(prod->def, fmul_name) || prod->def->operand_count != 2)
                return false;
            IrValue *p0 = strip_val_wraps(prod->def->operands[0]);
            IrValue *p1 = strip_val_wraps(prod->def->operands[1]);
            if (!((p0 == ra->res_val && p1 == rb->res_val) ||
                  (p0 == rb->res_val && p1 == ra->res_val))) {
                return false;
            }
            if (saw_sum_store) return false;
            sum_slot = dst;
            saw_sum_store = true;
            continue;
        }
        return false;
    }
    if (!saw_sum_store || !saw_iv_store || sum_slot == iv_slot) return false;
    *sum_slot_out = sum_slot;
    return true;
}

static bool optimize_fp_dot_loops(IrModule *m, IrFunc *f, Arena *arena) {
    if (f->blocks.count < 4 || f->blocks.count + 16 > LFP_MAX_BLOCKS) return false;
    const Ty *i64_ty = ty_builtin(m->cx, "Int64");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    const Ty *raw_ptr_ty = ty_builtin(m->cx, "RawPointer");
    if (!i64_ty || !i1_ty || !raw_ptr_ty) return false;

    ir_preds(f);
    IrDom *dom = ir_dom(f, arena);
    if (!dom) return false;
    uint32_t bcap = f->block_count;

    NatLoop loops[LFP_MAX_LOOPS];
    uint32_t loop_count = collect_loops(f, arena, dom, loops, LFP_MAX_LOOPS);
    if (!loop_count) return false;

    for (uint32_t li = 0; li < loop_count; li++) {
        NatLoop *nl = &loops[li];
        IrBlock *hdr = nl->header;
        if (hdr->params.count != 0) continue;
        if (!hdr->last || hdr->last->op != IR_COND_BR_OP || hdr->last->at.succ_count != 2)
            continue;

        IrBlock *t_blk = hdr->last->at.succs[0].block;
        IrBlock *f_blk = hdr->last->at.succs[1].block;
        IrBlock *body_bb = NULL, *exit_bb = NULL;
        bool exit_on_true = false;
        if (is_in_loop(nl->in_loop, bcap, t_blk) && !is_in_loop(nl->in_loop, bcap, f_blk)) {
            body_bb = t_blk; exit_bb = f_blk; exit_on_true = false;
        } else if (is_in_loop(nl->in_loop, bcap, f_blk) && !is_in_loop(nl->in_loop, bcap, t_blk)) {
            body_bb = f_blk; exit_bb = t_blk; exit_on_true = true;
        } else {
            continue;
        }

        IrBlock *back_bb = NULL, *outside_bb = NULL;
        uint32_t back_n = 0, out_n = 0;
        for (uint32_t p = 0; p < hdr->preds.count; p++) {
            IrBlock *pb = hdr->preds.items[p];
            if (is_in_loop(nl->in_loop, bcap, pb)) { back_bb = pb; back_n++; }
            else { outside_bb = pb; out_n++; }
        }
        if (back_n != 1 || out_n != 1 || !back_bb->last || back_bb->last->op != IR_BR_OP ||
            back_bb->last->operand_count != 0) {
            continue;
        }
        if (!outside_bb->last || outside_bb->last->op != IR_BR_OP ||
            outside_bb->last->operand_count != 0) {
            continue;
        }

        IrValue *cond = hdr->last->operands[0];
        if (!cond->def || cond->def->operand_count != 2) continue;
        bool is_slt = is_bi(cond->def, "cmp_slt_Int64") && !exit_on_true;
        bool is_sge = is_bi(cond->def, "cmp_sge_Int64") && exit_on_true;
        if (!is_slt && !is_sge) continue;

        IrValue *iv_slot = slot_of_loaded_int(cond->def->operands[0]);
        IrValue *limit_w = cond->def->operands[1];
        IrValue *limit_root = strip_val_wraps(limit_w);
        if (!iv_slot || is_in_loop(nl->in_loop, bcap, value_def_block(limit_root))) continue;

        HoistedRead reads[2];
        if (!match_hoisted_fp_read_slot(body_bb, iv_slot, nl, bcap, &reads[0])) continue;
        if (!match_hoisted_fp_read_slot(reads[0].cont_bb, iv_slot, nl, bcap, &reads[1])) continue;
        if (reads[1].cont_bb != back_bb) continue;
        if (reads[0].elem_size != reads[1].elem_size || reads[0].fp_ty != reads[1].fp_ty) continue;

        bool clean = true;
        for (uint32_t bi = 0; bi < nl->block_count && clean; bi++) {
            IrBlock *bb = nl->blocks[bi];
            if (bb == reads[0].slow_bb || bb == reads[1].slow_bb) continue;
            if (bb != hdr && bb != body_bb && bb != reads[0].fast_bb &&
                bb != reads[0].cont_bb && bb != reads[1].fast_bb && bb != back_bb) {
                clean = false; break;
            }
            for (const IrInst *i = bb->first; i; i = i->next) {
                if (i->op == IR_COPY_ADDR_OP || ir_may_call(i) || ir_may_suspend(i) || ir_may_yield(i)) {
                    clean = false; break;
                }
                if (i->op == IR_STORE_OP && bb != back_bb) { clean = false; break; }
            }
        }
        if (!clean) continue;

        const char *fadd_name = reads[0].elem_size == 8 ? "fadd_FPIEEE64" : "fadd_FPIEEE32";
        const char *fmul_name = reads[0].elem_size == 8 ? "fmul_FPIEEE64" : "fmul_FPIEEE32";
        IrValue *sum_slot = NULL;
        if (!match_back_bb_dot_and_inc(back_bb, iv_slot, &reads[0], &reads[1],
                                       fadd_name, fmul_name, &sum_slot)) {
            continue;
        }

        const Dcl *iv_field = NULL, *sum_field = NULL, *limit_field = NULL;
        if (iv_slot->ty != i64_ty && !find_single_field(m->cx, iv_slot->ty, &iv_field)) continue;
        if (sum_slot->ty != reads[0].fp_ty && !find_single_field(m->cx, sum_slot->ty, &sum_field))
            continue;
        bool limit_in_loop = is_in_loop(nl->in_loop, bcap, value_def_block(limit_w));
        if (limit_in_loop && limit_root->ty != i64_ty && !find_single_field(m->cx, limit_root->ty, &limit_field))
            continue;

        SrcLoc loc = hdr->first ? hdr->first->loc : one_no_loc();
        IrB b = {.m = m, .f = f, .block = NULL, .loc = loc, .implicit = true};

        IrBlock *guard_bb = irb_block(&b);
        IrBlock *chk_a_bb = irb_block(&b);
        IrBlock *chk_b_bb = irb_block(&b);
        IrBlock *fast_pre = irb_block(&b);

        outside_bb->last->at.succs[0].block = guard_bb;

        /* guard_bb: check j_init == 0 && limit > 0. */
        irb_at(&b, guard_bb);
        IrValue *lim_v = limit_in_loop
            ? (limit_field ? irb_field(&b, limit_root, limit_field) : limit_root)
            : limit_w;
        IrValue *zero = irb_int(&b, i64_ty, 0);
        IrValue *j_init_v = irb_load(&b, iv_slot, IR_F_TRIVIAL);
        IrValue *j_init_w = iv_field ? irb_field(&b, j_init_v, iv_field) : j_init_v;
        IrValue *j_is_zero = emit_bi(&b, "cmp_eq_Int64", i1_ty, (IrValue *const[]){j_init_w, zero}, 2);
        IrValue *lim_pos = emit_bi(&b, "cmp_sgt_Int64", i1_ty, (IrValue *const[]){lim_v, zero}, 2);
        IrValue *g0 = emit_bi(&b, "and_Int1", i1_ty, (IrValue *const[]){j_is_zero, lim_pos}, 2);
        irb_cond_br(&b, g0, chk_a_bb, hdr);

        /* chk_a_bb & chk_b_bb: exact overflow-free range checks. */
        for (int r = 0; r < 2; r++) {
            IrBlock *cb = (r == 0) ? chk_a_bb : chk_b_bb;
            IrBlock *ok_bb = (r == 0) ? chk_b_bb : fast_pre;
            const HoistedRead *hr = &reads[r];
            irb_at(&b, cb);
            IrValue *range_ok = NULL;
            if (!hr->base_off) {
                range_ok = emit_bi(&b, "cmp_ule_Int64", i1_ty,
                                   (IrValue *const[]){lim_v, hr->count}, 2);
            } else {
                IrValue *b_nonneg = emit_bi(&b, "cmp_sge_Int64", i1_ty,
                                            (IrValue *const[]){hr->base_off, zero}, 2);
                IrValue *b_lt_c = emit_bi(&b, "cmp_ult_Int64", i1_ty,
                                          (IrValue *const[]){hr->base_off, hr->count}, 2);
                IrValue *rem = emit_bi(&b, "sub_Int64", i64_ty,
                                       (IrValue *const[]){hr->count, hr->base_off}, 2);
                IrValue *lim_ok = emit_bi(&b, "cmp_ule_Int64", i1_ty,
                                          (IrValue *const[]){lim_v, rem}, 2);
                IrValue *t0 = emit_bi(&b, "and_Int1", i1_ty,
                                      (IrValue *const[]){b_nonneg, b_lt_c}, 2);
                range_ok = emit_bi(&b, "and_Int1", i1_ty,
                                   (IrValue *const[]){t0, lim_ok}, 2);
            }
            irb_cond_br(&b, range_ok, ok_bb, hdr);
        }

        /* fast_pre: pre-offset both pointers and run bit-exact NEON ordered FP_DOT. */
        irb_at(&b, fast_pre);
        IrValue *a_rp = reads[0].base_rp;
        IrValue *b_rp = reads[1].base_rp;
        if (reads[0].base_off) {
            IrValue *es = irb_int(&b, i64_ty, (int64_t)reads[0].elem_size);
            IrValue *off = emit_bi(&b, "mul_Int64", i64_ty, (IrValue *const[]){reads[0].base_off, es}, 2);
            a_rp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){a_rp, off}, 2, NULL, NULL, 0)->results[0];
        }
        if (reads[1].base_off) {
            IrValue *es = irb_int(&b, i64_ty, (int64_t)reads[1].elem_size);
            IrValue *off = emit_bi(&b, "mul_Int64", i64_ty, (IrValue *const[]){reads[1].base_off, es}, 2);
            b_rp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){b_rp, off}, 2, NULL, NULL, 0)->results[0];
        }
        IrValue *sum_init_v = irb_load(&b, sum_slot, IR_F_TRIVIAL);
        IrValue *sum_init_fp = sum_field ? irb_field(&b, sum_init_v, sum_field) : sum_init_v;
        const char *dot_name = reads[0].elem_size == 8 ? "rapid_fp_dot_FPIEEE64" : "rapid_fp_dot_FPIEEE32";
        IrValue *dot_res = emit_bi(&b, dot_name, reads[0].fp_ty,
                                   (IrValue *const[]){a_rp, b_rp, lim_v, sum_init_fp}, 4);
        IrValue *out_sum = sum_field ? irb_struct(&b, sum_slot->ty, &dot_res, 1) : dot_res;
        IrValue *out_iv = iv_field ? irb_struct(&b, iv_slot->ty, &lim_v, 1) : lim_v;
        irb_store(&b, out_sum, sum_slot, IR_F_TRIVIAL);
        irb_store(&b, out_iv, iv_slot, IR_F_TRIVIAL);
        irb_br(&b, exit_bb, NULL, 0);

        ir_preds(f);
        return true;
    }
    return false;
}

/* =========================================================================
 * Sub-pass C: hoist read-only Array buffer preheader checks (base_rp, count)
 * from inner loops into enclosing outer loops when the Array is invariant.
 * ========================================================================= */

/* A conditional edge can carry the null pair directly after branch folding.
 * Only remove diamonds that compute precisely the native base/count or the
 * null pair. In particular a zero count alone does not prove a fallback. */
static IrBlock *read_header_join(IrInst *term, IrValue **out_bits) {
    IrValue *bits;
    if (!match_is_nonnative_cond(term, &bits) || term->at.succ_count != 2) return NULL;
    IrBlock *nat = term->at.succs[1].block;
    if (nat->preds.count != 1 || nat->params.count || !nat->last ||
        nat->last->op != IR_BR_OP || nat->last->operand_count != 2) return NULL;
    IrBlock *done = nat->last->at.succs[0].block;
    if (done->preds.count != 2 || done->params.count != 2) return NULL;
    if (!is_builtin_ty(done->params.items[0]->ty, "RawPointer") ||
        !is_builtin_ty(done->params.items[1]->ty, "Int64")) return NULL;
    IrBlock *slow = term->at.succs[0].block;
    IrInst *br = slow == done ? term : slow->last;
    if (slow != done) {
        if (slow == nat || slow->preds.count != 1 || slow->params.count ||
            !br || br->op != IR_BR_OP || br->at.succs[0].block != done) return NULL;
        for (IrInst *i = slow->first; i != br; i = i->next)
            if (i->op != IR_INTEGER_LITERAL_OP && !is_bi(i, "inttoptr_RawPointer")) return NULL;
    }
    IrSucc edge = br->at.succs[0];
    if (edge.count != 2 || term->at.succs[1].count) return NULL;
    IrInst *null = br->operands[edge.first]->def;
    int64_t n;
    if (!is_bi(null, "inttoptr_RawPointer") || null->operand_count != 1 ||
        !is_int_lit(null->operands[0], &n) || n ||
        !is_int_lit(br->operands[edge.first + 1], &n) || n) return NULL;

    IrInst *base = nat->last->operands[0]->def, *load = nat->last->operands[1]->def;
    if (!base || base->op != IR_INDEX_RAW_POINTER_OP ||
        !is_int_lit(base->operands[1], &n) || n != k_array_elem_offset ||
        !load || load->block != nat || load->op != IR_LOAD_OP || !(load->at.flags & IR_F_TRIVIAL)) return NULL;
    IrInst *addr = load->operands[0]->def;
    if (!addr || addr->op != IR_POINTER_TO_ADDRESS_OP) return NULL;
    IrInst *cnt = addr->operands[0]->def, *ptr = base->operands[0]->def;
    if (!cnt || cnt->op != IR_INDEX_RAW_POINTER_OP || cnt->operands[0] != base->operands[0] ||
        !is_int_lit(cnt->operands[1], &n) || n != k_array_count_offset ||
        !is_bi(ptr, "inttoptr_RawPointer") || ptr->operand_count != 1) return NULL;
    IrInst *mask = ptr->operands[0]->def;
    if (!is_bi(mask, "and_Int64") || mask->operand_count != 2 || mask->operands[0] != bits ||
        !is_int_lit(mask->operands[1], &n) || n != k_bridge_ptr_mask) return NULL;
    for (IrInst *i = nat->first; i != nat->last; i = i->next)
        if (i != mask && i != ptr && i != cnt && i != addr && i != load && i != base &&
            i->op != IR_INTEGER_LITERAL_OP) return NULL;
    *out_bits = bits;
    return done;
}

/* Follow value projections only. A borrowed load from an address may
 * denote a different snapshot on every trip around the enclosing loop. */
static bool read_header_value(IrModule *m, IrFunc *f, IrValue *bits, HoistGroup *hg) {
    if (!m->cx->options || m->cx->options->optimize != ONE_LEVEL_SPEED ||
        m->cx->options->debug_variables || bits->def->operand_count != 1) return false;
    IrValue *v = bits->def->operands[0];
    const Dcl *path[3];
    for (uint32_t k = 3; k; --k) {
        if (!v->def || v->def->op != IR_STRUCT_EXTRACT_OP) return false;
        path[k - 1] = v->def->at.decl;
        v = v->def->operands[0];
    }
    LfpArrChain ch;
    if (!is_swift_struct(v->ty, "Array") || v->ty->as.nominal.arg_count != 1 ||
        !resolve_lfp_arr_chain(m->cx, f->generics, v->ty, v->ty->as.nominal.args[0], &ch) ||
        ch.buffer_field != path[0] || ch.storage_field != path[1] || ch.raw_field != path[2])
        return false;
    if (v->def && v->def->op == IR_BEGIN_BORROW_OP) v = v->def->operands[0];
    if (v->def && v->def->op == IR_STRUCT_EXTRACT_OP) {
        hg->chain_fields[hg->chain_n++] = v->def->at.decl;
        v = v->def->operands[0];
    }
    if (v->def && v->def->op == IR_BEGIN_BORROW_OP) v = v->def->operands[0];
    if (v->is_addr || v->def || (v->block != f->blocks.items[0] && v->own != IR_OWNED))
        return false;
    hg->arr_root = v;
    memcpy(hg->chain_fields + hg->chain_n, path, sizeof path);
    hg->chain_n += 3;
    return true;
}

static bool read_header_slot(const NatLoop *outer, IrValue *bits, HoistGroup *hg) {
    if (!bits->def || bits->def->op != IR_LOAD_OP || bits->def->operand_count != 1)
        return false;
    IrValue *p2a = bits->def->operands[0];
    if (!p2a->def || p2a->def->op != IR_POINTER_TO_ADDRESS_OP || p2a->def->operand_count != 1)
        return false;
    IrValue *a2p = p2a->def->operands[0];
    if (!a2p->def || a2p->def->op != IR_ADDRESS_TO_POINTER_OP || a2p->def->operand_count != 1)
        return false;
    IrValue *raw_addr = a2p->def->operands[0];
    if (!record_field_chain_addr(raw_addr, &hg->arr_root, hg->chain_fields, &hg->chain_n)) return false;
    IrValue *arr_root = hg->arr_root;
    /* Verify `arr_root` is read-only and invariant across all of `outer`. */
    for (uint32_t oi = 0; oi < outer->block_count; oi++) {
        IrBlock *ob = outer->blocks[oi];
        for (const IrInst *it = ob->first; it; it = it->next) {
            if ((it->op == IR_STORE_OP || it->op == IR_COPY_ADDR_OP) && it->operand_count == 2) {
                IrValue *dst = strip_addr_root(it->operands[1]);
                if (dst == arr_root || !addrs_disjoint(dst, arr_root)) return false;
                continue;
            }
            if (it->op == IR_IS_UNIQUE_OP) continue;
            if (ir_may_call(it) || ir_may_suspend(it) || ir_may_yield(it)) {
                if (it->op == IR_APPLY_OP && it->operand_count >= 1 &&
                    is_fp_lit_init_callee(it->operands[0])) {
                    continue;
                }
                IrValue *ro_r = NULL;
                if (is_readonly_array_call(it, &ro_r)) continue;
                if (is_disjoint_array_mut_call(it, arr_root)) continue;
                return false;
            }
        }
    }
    return true;
}

/* Different inner loops may use the same projection. Reuse both results
 * together, only when the earlier join dominates the new use. */
static bool reuse_read_header(IrModule *m, IrFunc *f, IrDom *dom, IrBlock *head, HoistGroup *hg) {
    for (uint32_t k = 0; k < f->blocks.count; k++) {
        IrInst *term = f->blocks.items[k]->last;
        IrValue *bits;
        IrBlock *done = read_header_join(term, &bits);
        if (!done || done == head || !is_bi(bits->def, "castBitPatternFromBridgeObject") ||
            !ir_dominates(dom, done, head) || !ir_dominates(dom, hg->arr_root->block, done)) continue;
        HoistGroup other = {0};
        if (!read_header_value(m, f, bits, &other) || other.arr_root != hg->arr_root ||
            other.chain_n != hg->chain_n ||
            memcmp(other.chain_fields, hg->chain_fields, hg->chain_n * sizeof(const Dcl *))) continue;
        hg->hoisted_base = done->params.items[0];
        hg->hoisted_count = done->params.items[1];
        return true;
    }
    return false;
}

static bool hoist_ro_preheader_out(IrModule *m, IrFunc *f, Arena *arena) {
    if (f->blocks.count < 4 || f->blocks.count + 8 > LFP_MAX_BLOCKS) return false;
    const Ty *i64_ty = ty_builtin(m->cx, "Int64");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    const Ty *raw_ptr_ty = ty_builtin(m->cx, "RawPointer");
    if (!i64_ty || !i1_ty || !raw_ptr_ty) return false;

    ir_preds(f);
    IrDom *dom = ir_dom(f, arena);
    if (!dom) return false;
    uint32_t bcap = f->block_count;

    NatLoop loops[LFP_MAX_LOOPS];
    uint32_t loop_count = collect_loops(f, arena, dom, loops, LFP_MAX_LOOPS);
    /* Prefer the outermost loop in which the snapshot is already available. */
    for (uint32_t li = loop_count; li; --li) {
        NatLoop *outer = &loops[li - 1];
        for (uint32_t bi = 0; bi < outer->block_count; bi++) {
            IrBlock *chk_bb = outer->blocks[bi];
            IrInst *term = chk_bb->last;
            IrValue *bits = NULL;
            IrBlock *done_bb = read_header_join(term, &bits);
            if (!done_bb || done_bb == outer->header || !is_in_loop(outer->in_loop, bcap, done_bb) ||
                !is_in_loop(outer->in_loop, bcap, term->at.succs[1].block)) continue;
            HoistGroup hg = {0};
            if (is_bi(bits->def, "castBitPatternFromBridgeObject")) {
                if (!read_header_value(m, f, bits, &hg)) continue;
            } else if (loop_count < 2 || term->operand_count != 1 ||
                       !read_header_slot(outer, bits, &hg)) continue;
            IrBlock *rdb = value_def_block(hg.arr_root);
            if (!rdb || is_in_loop(outer->in_loop, bcap, rdb) ||
                !ir_dominates(dom, rdb, outer->header)) continue;
            if (hg.arr_root->is_addr || !reuse_read_header(m, f, dom, outer->header, &hg)) {
                IrBlock *ph = ensure_preheader(f, arena, outer, bcap);
                if (!ph) continue;
                emit_array_header(m, f, ph, &hg, i64_ty, i1_ty, raw_ptr_ty);
            }
            IrValue *p_base = hg.hoisted_base, *p_cnt = hg.hoisted_count;
            /* Redirect inner chk_bb directly to done_bb passing outer-hoisted (p_base, p_cnt). */
            uint32_t vc = f->value_count;
            IrValue **by = ONE_NEW_N(arena, IrValue *, vc ? vc : 1);
            if (done_bb->params.items[0]->id < vc) by[done_bb->params.items[0]->id] = p_base;
            if (done_bb->params.items[1]->id < vc) by[done_bb->params.items[1]->id] = p_cnt;
            ir_replace_uses(f, by);

            IrInst *old_br = chk_bb->last;
            detach_inst(old_br);
            IrB cb = {.m = m, .f = f, .block = chk_bb, .loc = old_br->loc, .implicit = true};
            irb_br(&cb, done_bb, (IrValue *const[]){p_base, p_cnt}, 2);
            ir_opt_cfg_remove_unreachable(f, arena);
            sweep_dead_header_ops(chk_bb);
            return true;
        }
    }
    return false;
}

/* =========================================================================
 * Sub-pass D: fuse canonical outer row-major matrix-vector multiply loops
 * (whose inner dot loop was lowered to rapid_fp_dot_*) into a single
 * range-guarded rapid_fp_matvec_* call.
 * ========================================================================= */

static bool optimize_fp_matvec_loops(IrModule *m, IrFunc *f, Arena *arena) {
    if (f->blocks.count < 6 || f->blocks.count + 12 > LFP_MAX_BLOCKS) return false;
    const Ty *i64_ty = ty_builtin(m->cx, "Int64");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    const Ty *raw_ptr_ty = ty_builtin(m->cx, "RawPointer");
    if (!i64_ty || !i1_ty || !raw_ptr_ty) return false;

    ir_preds(f);
    IrDom *dom = ir_dom(f, arena);
    if (!dom) return false;
    uint32_t bcap = f->block_count;

    NatLoop loops[LFP_MAX_LOOPS];
    uint32_t loop_count = collect_loops(f, arena, dom, loops, LFP_MAX_LOOPS);
    if (!loop_count) return false;

    for (uint32_t li = 0; li < loop_count; li++) {
        NatLoop *nl = &loops[li];
        IrBlock *hdr = nl->header;
        if (hdr->params.count != 0 || !hdr->last || hdr->last->op != IR_COND_BR_OP ||
            hdr->last->at.succ_count != 2) {
            continue;
        }
        IrBlock *t_blk = hdr->last->at.succs[0].block;
        IrBlock *f_blk = hdr->last->at.succs[1].block;
        IrBlock *body_bb = NULL, *exit_bb = NULL;
        bool exit_on_true = false;
        if (is_in_loop(nl->in_loop, bcap, t_blk) && !is_in_loop(nl->in_loop, bcap, f_blk)) {
            body_bb = t_blk; exit_bb = f_blk; exit_on_true = false;
        } else if (is_in_loop(nl->in_loop, bcap, f_blk) && !is_in_loop(nl->in_loop, bcap, t_blk)) {
            body_bb = f_blk; exit_bb = t_blk; exit_on_true = true;
        } else {
            continue;
        }

        IrBlock *outside_bb = NULL;
        uint32_t out_n = 0;
        for (uint32_t p = 0; p < hdr->preds.count; p++) {
            IrBlock *pb = hdr->preds.items[p];
            if (!is_in_loop(nl->in_loop, bcap, pb)) { outside_bb = pb; out_n++; }
        }
        if (out_n != 1 || !outside_bb->last || outside_bb->last->op != IR_BR_OP ||
            outside_bb->last->operand_count != 0) {
            continue;
        }

        IrValue *cond = hdr->last->operands[0];
        if (!cond->def || cond->def->operand_count != 2) continue;
        bool is_slt = is_bi(cond->def, "cmp_slt_Int64") && !exit_on_true;
        bool is_sge = is_bi(cond->def, "cmp_sge_Int64") && exit_on_true;
        if (!is_slt && !is_sge) continue;

        IrValue *i_slot = slot_of_loaded_int(cond->def->operands[0]);
        IrValue *rows_w = cond->def->operands[1];
        IrValue *rows_root = strip_val_wraps(rows_w);
        if (!i_slot || is_in_loop(nl->in_loop, bcap, value_def_block(rows_root))) continue;

        /* Find the single rapid_fp_dot_* call inside `nl` (in its fast_pre block)
         * and the single hoisted out[i] store block inside `nl`. */
        IrInst *dot_inst = NULL;
        IrBlock *out_chk_bb = NULL, *out_fast_bb = NULL, *out_slow_bb = NULL;
        IrInst *out_store = NULL;
        IrValue *out_base_rp = NULL, *out_count = NULL;
        IrBlock *back_bb = NULL;
        uint32_t dot_count = 0, out_store_count = 0;

        for (uint32_t bi = 0; bi < nl->block_count; bi++) {
            IrBlock *bb = nl->blocks[bi];
            if (bb->last && bb->last->op == IR_BR_OP && bb->last->at.succ_count == 1 &&
                bb->last->at.succs[0].block == hdr) {
                back_bb = bb;
            }
            for (IrInst *it = bb->first; it; it = it->next) {
                if (it->op == IR_BUILTIN_OP &&
                    (sv_eq_cstr(it->at.text, "rapid_fp_dot_FPIEEE64") ||
                     sv_eq_cstr(it->at.text, "rapid_fp_dot_FPIEEE32"))) {
                    dot_inst = it;
                    dot_count++;
                }
            }
            if (bb->last && bb->last->op == IR_COND_BR_OP && bb->last->at.succ_count == 2 &&
                bb->last->operands[0]->def && is_bi(bb->last->operands[0]->def, "cmp_uge_Int64")) {
                IrBlock *sbb = bb->last->at.succs[0].block;
                IrBlock *fbb = bb->last->at.succs[1].block;
                if (is_in_loop(nl->in_loop, bcap, fbb) && is_in_loop(nl->in_loop, bcap, sbb)) {
                    for (IrInst *it = fbb->first; it; it = it->next) {
                        if (it->op == IR_STORE_OP && it->operand_count == 2 &&
                            it->operands[1]->def && it->operands[1]->def->op == IR_INDEX_ADDR_OP &&
                            it->operands[1]->def->operands[0]->def &&
                            it->operands[1]->def->operands[0]->def->op == IR_POINTER_TO_ADDRESS_OP) {
                            out_chk_bb = bb;
                            out_fast_bb = fbb;
                            out_slow_bb = sbb;
                            out_store = it;
                            out_base_rp = it->operands[1]->def->operands[0]->def->operands[0];
                            out_count = bb->last->operands[0]->def->operands[1];
                            out_store_count++;
                        }
                    }
                }
            }
        }
        if (dot_count != 1 || out_store_count != 1 || !back_bb) continue;
        if (!dot_inst || !out_chk_bb || !out_fast_bb || !out_slow_bb || !out_store) continue;
        if (is_in_loop(nl->in_loop, bcap, value_def_block(out_base_rp))) continue;
        if (is_in_loop(nl->in_loop, bcap, value_def_block(out_count))) continue;
        /* Verify out_chk_bb checks i_slot, and out_store writes dot_inst result. */
        IrValue *out_idx = out_chk_bb->last->operands[0]->def->operands[0];
        if (slot_of_loaded_int(out_idx) != i_slot) continue;
        IrValue *out_val_src = strip_val_wraps(out_store->operands[0]);
        if (!out_val_src || !out_val_src->def || out_val_src->def->op != IR_LOAD_OP) continue;
        IrValue *sum_slot = strip_addr_root(out_val_src->def->operands[0]);
        if (!is_local_alloc(sum_slot) || sum_slot == i_slot) continue;
        /* Verify `out` is a unique hoisted local array distinct from `mat` and `vec`. */
        IrValue *out_root = arr_root_of_base_rp(out_base_rp);
        if (!is_local_alloc(out_root)) continue;

        /* Verify dot_inst operands:
         *   op[0] = index_raw_pointer(mat_base, mul(row, elem_size))
         *   op[1] = vec_base (loop-invariant)
         *   op[2] = cols_w (loop-invariant)
         *   op[3] = init_sum (must be 0.0)
         */
        bool is_f64 = sv_eq_cstr(dot_inst->at.text, "rapid_fp_dot_FPIEEE64");
        int64_t esize = is_f64 ? 8 : 4;
        IrValue *d_a = dot_inst->operands[0];
        IrValue *vec_base_rp = dot_inst->operands[1];
        IrValue *cols_w = dot_inst->operands[2];
        IrValue *init_sum = dot_inst->operands[3];
        if (is_in_loop(nl->in_loop, bcap, value_def_block(vec_base_rp))) continue;
        IrValue *cols_root = strip_val_wraps(cols_w);
        if (is_in_loop(nl->in_loop, bcap, value_def_block(cols_root))) continue;
        /* Verify init_sum is loaded from sum_slot and initialized to +0.0 in body_bb. */
        IrValue *init_v = strip_val_wraps(init_sum);
        if (!init_v || !init_v->def || init_v->def->op != IR_LOAD_OP) continue;
        if (strip_addr_root(init_v->def->operands[0]) != sum_slot) continue;
        bool sum_zero_init = false;
        for (const IrInst *it = body_bb->first; it; it = it->next) {
            if (it->op == IR_STORE_OP && it->operand_count == 2 &&
                strip_addr_root(it->operands[1]) == sum_slot) {
                IrValue *sv = it->operands[0];
                if (sv->def && sv->def->op == IR_FLOAT_LITERAL_OP && sv->def->at.number == 0) {
                    sum_zero_init = true;
                    break;
                }
                if (sv->def && sv->def->op == IR_STRUCT_OP && sv->def->operand_count == 1) {
                    IrValue *fl = sv->def->operands[0];
                    if (fl && fl->def && fl->def->op == IR_FLOAT_LITERAL_OP && fl->def->at.number == 0) {
                        sum_zero_init = true;
                        break;
                    }
                }
                if (sv->def && sv->def->op == IR_APPLY_OP && sv->def->operand_count >= 2 &&
                    is_fp_lit_init_callee(sv->def->operands[0])) {
                    IrValue *fl = sv->def->operands[1];
                    if (fl->def && fl->def->op == IR_FLOAT_LITERAL_OP && fl->def->at.number == 0) {
                        sum_zero_init = true;
                        break;
                    }
                }
            }
        }
        if (!sum_zero_init) continue;

        /* Extract mat_base and verify row == i * cols. */
        if (!d_a->def || d_a->def->op != IR_INDEX_RAW_POINTER_OP || d_a->def->operand_count != 2)
            continue;
        IrValue *mat_base_rp = d_a->def->operands[0];
        if (is_in_loop(nl->in_loop, bcap, value_def_block(mat_base_rp))) continue;
        IrValue *mul_byte = d_a->def->operands[1];
        if (!mul_byte->def || !is_bi(mul_byte->def, "mul_Int64") || mul_byte->def->operand_count != 2)
            continue;
        int64_t es = 0;
        if (!is_int_lit(mul_byte->def->operands[1], &es) || es != esize) continue;
        IrValue *row_v = mul_byte->def->operands[0];
        if (!row_v->def || row_v->def->op != IR_TUPLE_EXTRACT_OP || row_v->def->at.index != 0 ||
            row_v->def->operand_count != 1 || !row_v->def->operands[0]->def ||
            !is_bi(row_v->def->operands[0]->def, "smul_with_overflow_Int64")) {
            continue;
        }
        IrInst *smul = row_v->def->operands[0]->def;
        IrValue *sm_a = smul->operands[0], *sm_b = smul->operands[1];
        bool match_row = (slot_of_loaded_int(sm_a) == i_slot && strip_val_wraps(sm_b) == cols_root) ||
                         (slot_of_loaded_int(sm_b) == i_slot && strip_val_wraps(sm_a) == cols_root);
        if (!match_row) continue;

        /* Extract mat_count and vec_count from dot_inst's chk_a_bb and chk_b_bb. */
        IrBlock *fast_pre = dot_inst->block;
        if (!fast_pre || fast_pre->preds.count != 1) continue;
        IrBlock *chk_b_bb = fast_pre->preds.items[0];
        if (!chk_b_bb || !chk_b_bb->last || chk_b_bb->last->op != IR_COND_BR_OP ||
            !chk_b_bb->last->operands[0]->def || !is_bi(chk_b_bb->last->operands[0]->def, "cmp_ule_Int64")) {
            continue;
        }
        IrValue *vec_count = chk_b_bb->last->operands[0]->def->operands[1];
        if (chk_b_bb->preds.count != 1) continue;
        IrBlock *chk_a_bb = chk_b_bb->preds.items[0];
        IrValue *mat_count = NULL;
        for (const IrInst *it = chk_a_bb->first; it; it = it->next) {
            if (is_bi(it, "cmp_ult_Int64") && it->operand_count == 2 && it->operands[0] == row_v) {
                mat_count = it->operands[1];
                break;
            }
        }
        if (!mat_count || is_in_loop(nl->in_loop, bcap, value_def_block(mat_count)) ||
            is_in_loop(nl->in_loop, bcap, value_def_block(vec_count))) {
            continue;
        }

        /* Confirm mat_root, vec_root, and out_root are distinct local alloc_stacks. */
        IrValue *mat_root = arr_root_of_base_rp(mat_base_rp);
        IrValue *vec_root = arr_root_of_base_rp(vec_base_rp);
        if (!mat_root || !vec_root || mat_root == out_root || vec_root == out_root) continue;

        /* Confirm back_bb only increments i_slot by +1 (and deallocs loop-local stack slots). */
        bool saw_i_inc = false;
        for (const IrInst *it = back_bb->first; it; it = it->next) {
            if (it->op == IR_STORE_OP && it->operand_count == 2 &&
                strip_addr_root(it->operands[1]) == i_slot) {
                IrValue *nv = it->operands[0];
                if (nv->def && nv->def->op == IR_STRUCT_OP && nv->def->operand_count == 1)
                    nv = nv->def->operands[0];
                int64_t step = 0;
                if (!nv->def || !is_bi(nv->def, "add_Int64") ||
                    slot_of_loaded_int(nv->def->operands[0]) != i_slot ||
                    !is_int_lit(nv->def->operands[1], &step) || step != 1) {
                    saw_i_inc = false;
                    break;
                }
                saw_i_inc = true;
            } else if (it->op == IR_STORE_OP) {
                saw_i_inc = false;
                break;
            }
        }
        if (!saw_i_inc) continue;

        const Dcl *i_field = NULL, *rows_field = NULL, *cols_field = NULL;
        if (i_slot->ty != i64_ty && !find_single_field(m->cx, i_slot->ty, &i_field)) continue;
        bool rows_in_loop = is_in_loop(nl->in_loop, bcap, value_def_block(rows_w));
        if (rows_in_loop && rows_root->ty != i64_ty &&
            !find_single_field(m->cx, rows_root->ty, &rows_field)) {
            continue;
        }
        bool cols_in_loop = is_in_loop(nl->in_loop, bcap, value_def_block(cols_w));
        if (cols_in_loop && cols_root->ty != i64_ty &&
            !find_single_field(m->cx, cols_root->ty, &cols_field)) {
            continue;
        }

        /* Build preheader guard checking:
         *   i_init == 0 && rows > 0 && cols > 0 &&
         *   rows <= out_count && cols <= vec_count &&
         *   (rows * cols does not overflow && rows * cols <= mat_count)
         */
        SrcLoc loc = hdr->first ? hdr->first->loc : one_no_loc();
        IrB b = {.m = m, .f = f, .block = NULL, .loc = loc, .implicit = true};

        IrBlock *mg_bb = irb_block(&b);
        IrBlock *mv_bb = irb_block(&b);
        outside_bb->last->at.succs[0].block = mg_bb;

        irb_at(&b, mg_bb);
        IrValue *m_v = rows_in_loop
            ? (rows_field ? irb_field(&b, rows_root, rows_field) : rows_root)
            : rows_w;
        IrValue *n_v = cols_in_loop
            ? (cols_field ? irb_field(&b, cols_root, cols_field) : cols_root)
            : cols_w;
        IrValue *zero = irb_int(&b, i64_ty, 0);
        IrValue *z1 = irb_int(&b, i1_ty, 0);
        IrValue *i_init_v = irb_load(&b, i_slot, IR_F_TRIVIAL);
        IrValue *i_init_w = i_field ? irb_field(&b, i_init_v, i_field) : i_init_v;
        IrValue *c0 = emit_bi(&b, "cmp_eq_Int64", i1_ty, (IrValue *const[]){i_init_w, zero}, 2);
        IrValue *c1 = emit_bi(&b, "cmp_sgt_Int64", i1_ty, (IrValue *const[]){m_v, zero}, 2);
        IrValue *c2 = emit_bi(&b, "cmp_sgt_Int64", i1_ty, (IrValue *const[]){n_v, zero}, 2);
        IrValue *c3 = emit_bi(&b, "cmp_ule_Int64", i1_ty, (IrValue *const[]){m_v, out_count}, 2);
        IrValue *c4 = emit_bi(&b, "cmp_ule_Int64", i1_ty, (IrValue *const[]){n_v, vec_count}, 2);
        const TyElem tup_elems[2] = {{.type = i64_ty}, {.type = i1_ty}};
        const Ty *tup_ty = ty_tuple(m->cx, tup_elems, 2);
        IrValue *prod_t = emit_bi(&b, "smul_with_overflow_Int64", tup_ty,
                                  (IrValue *const[]){m_v, n_v, z1}, 3);
        IrValue *mn = irb_inst(&b, IR_TUPLE_EXTRACT_OP, &prod_t, 1,
                               &(IrAttrs){.index = 0}, NULL, 0)->results[0];
        IrValue *ovf = irb_inst(&b, IR_TUPLE_EXTRACT_OP, &prod_t, 1,
                                &(IrAttrs){.index = 1}, NULL, 0)->results[0];
        IrValue *no_ovf = emit_bi(&b, "xor_Int1", i1_ty,
                                  (IrValue *const[]){ovf, irb_int(&b, i1_ty, 1)}, 2);
        IrValue *c5 = emit_bi(&b, "cmp_ule_Int64", i1_ty, (IrValue *const[]){mn, mat_count}, 2);
        IrValue *ok = emit_bi(&b, "and_Int1", i1_ty, (IrValue *const[]){c0, c1}, 2);
        ok = emit_bi(&b, "and_Int1", i1_ty, (IrValue *const[]){ok, c2}, 2);
        ok = emit_bi(&b, "and_Int1", i1_ty, (IrValue *const[]){ok, c3}, 2);
        ok = emit_bi(&b, "and_Int1", i1_ty, (IrValue *const[]){ok, c4}, 2);
        ok = emit_bi(&b, "and_Int1", i1_ty, (IrValue *const[]){ok, no_ovf}, 2);
        ok = emit_bi(&b, "and_Int1", i1_ty, (IrValue *const[]){ok, c5}, 2);
        irb_cond_br(&b, ok, mv_bb, hdr);

        irb_at(&b, mv_bb);
        const char *mv_name = is_f64 ? "rapid_fp_matvec_FPIEEE64" : "rapid_fp_matvec_FPIEEE32";
        irb_inst(&b, IR_BUILTIN_OP,
                 (IrValue *const[]){mat_base_rp, vec_base_rp, out_base_rp, m_v, n_v}, 5,
                 &(IrAttrs){.text = sv_from_cstr(mv_name)}, NULL, 0);
        IrValue *out_i = i_field ? irb_struct(&b, i_slot->ty, &m_v, 1) : m_v;
        irb_store(&b, out_i, i_slot, IR_F_TRIVIAL);
        irb_br(&b, exit_bb, NULL, 0);

        ir_preds(f);
        return true;
    }
    return false;
}

/* =========================================================================
 * Sub-pass D2: fuse flat cond_fail/index_raw_pointer row-major matrix-vector
 * multiply loops (already hoisted by array versioning) into a single
 * range-guarded rapid_fp_matvec_* call.
 * ========================================================================= */

static bool is_zero_int_struct(const IrValue *v) {
    if (!v) return false;
    int64_t z = 1;
    if (is_int_lit(v, &z) && z == 0) return true;
    if (v->def && v->def->op == IR_STRUCT_OP && v->def->operand_count == 1)
        return is_int_lit(v->def->operands[0], &z) && z == 0;
    return false;
}

static bool is_zero_fp_struct(const IrValue *v) {
    if (!v || !v->def) return false;
    if (v->def->op == IR_FLOAT_LITERAL_OP && v->def->at.number == 0) return true;
    if (v->def->op == IR_STRUCT_OP && v->def->operand_count == 1) {
        const IrValue *fl = v->def->operands[0];
        if (fl && fl->def && fl->def->op == IR_FLOAT_LITERAL_OP && fl->def->at.number == 0)
            return true;
    }
    return false;
}

static IrValue *trace_direct_arr_root_from_base(const IrValue *base_rp) {
    if (!base_rp || !base_rp->def || base_rp->def->op != IR_INDEX_RAW_POINTER_OP ||
        base_rp->def->operand_count != 2)
        return NULL;
    int64_t off = 0;
    if (!is_int_lit(base_rp->def->operands[1], &off) || off != k_array_elem_offset) return NULL;
    const IrValue *ptr = base_rp->def->operands[0];
    if (!ptr || !ptr->def || !is_bi(ptr->def, "inttoptr_RawPointer") ||
        ptr->def->operand_count != 1)
        return NULL;
    const IrValue *pi = ptr->def->operands[0];
    if (!pi || !pi->def || !is_bi(pi->def, "and_Int64") || pi->def->operand_count != 2)
        return NULL;
    int64_t mask = 0;
    if (!is_int_lit(pi->def->operands[1], &mask) || mask != k_bridge_ptr_mask) return NULL;
    const IrValue *bits = pi->def->operands[0];
    if (!bits || !bits->def || bits->def->op != IR_LOAD_OP || bits->def->operand_count != 1)
        return NULL;
    const IrValue *p2a = bits->def->operands[0];
    if (!p2a || !p2a->def || p2a->def->op != IR_POINTER_TO_ADDRESS_OP ||
        p2a->def->operand_count != 1)
        return NULL;
    const IrValue *a2p = p2a->def->operands[0];
    if (!a2p || !a2p->def || a2p->def->op != IR_ADDRESS_TO_POINTER_OP ||
        a2p->def->operand_count != 1)
        return NULL;
    IrValue *root = strip_addr_chain(a2p->def->operands[0]);
    return is_local_alloc(root) ? root : NULL;
}

static bool match_scaled_elem_off(const IrValue *v, int64_t esize, const IrValue **idx_out) {
    if (!v || !v->def || v->def->operand_count != 2) return false;
    int64_t k = 0;
    if (is_bi(v->def, "shl_Int64") && is_int_lit(v->def->operands[1], &k)) {
        if ((esize == 8 && k == 3) || (esize == 4 && k == 2)) {
            if (idx_out) *idx_out = v->def->operands[0];
            return true;
        }
    } else if (is_bi(v->def, "mul_Int64") && is_int_lit(v->def->operands[1], &k) && k == esize) {
        if (idx_out) *idx_out = v->def->operands[0];
        return true;
    }
    return false;
}

static bool match_int_val_of_param(const IrValue *v, const IrValue *param) {
    if (!v || !param) return false;
    if (v == param) return true;
    return v->def && v->def->op == IR_STRUCT_EXTRACT_OP && v->def->operand_count == 1 &&
           v->def->operands[0] == param;
}

static bool match_flat_fp_load(const IrInst *ld, int64_t esize,
                               const IrValue **base_out, const IrValue **idx_out) {
    if (!ld || ld->op != IR_LOAD_OP || !(ld->at.flags & IR_F_TRIVIAL) ||
        ld->operand_count != 1 || ld->result_count != 1)
        return false;
    const Ty *ety = ld->results[0]->ty;
    if (esize == 8 && !is_swift_struct(ety, "Double") && !is_builtin_ty(ety, "FPIEEE64"))
        return false;
    if (esize == 4 && !is_swift_struct(ety, "Float") && !is_builtin_ty(ety, "FPIEEE32"))
        return false;
    const IrValue *p2a = ld->operands[0];
    if (!p2a || !p2a->def || p2a->def->op != IR_POINTER_TO_ADDRESS_OP ||
        p2a->def->operand_count != 1)
        return false;
    const IrValue *irp = p2a->def->operands[0];
    if (!irp || !irp->def || irp->def->op != IR_INDEX_RAW_POINTER_OP ||
        irp->def->operand_count != 2)
        return false;
    const IrValue *idx = NULL;
    if (!match_scaled_elem_off(irp->def->operands[1], esize, &idx)) return false;
    if (base_out) *base_out = irp->def->operands[0];
    if (idx_out) *idx_out = idx;
    return true;
}

static bool optimize_fp_flat_matvec_loops(IrModule *m, IrFunc *f, Arena *arena) {
    if (f->blocks.count < 5 || f->blocks.count + 8 > LFP_MAX_BLOCKS) return false;
    const Ty *i64_ty = ty_builtin(m->cx, "Int64");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    if (!i64_ty || !i1_ty) return false;

    ir_preds(f);
    IrDom *dom = ir_dom(f, arena);
    if (!dom) return false;
    uint32_t bcap = f->block_count;

    NatLoop loops[LFP_MAX_LOOPS];
    uint32_t loop_count = collect_loops(f, arena, dom, loops, LFP_MAX_LOOPS);
    if (!loop_count) return false;

    for (uint32_t li = 0; li < loop_count; li++) {
        NatLoop *nl = &loops[li];
        if (nl->block_count != 5) continue;
        IrBlock *hdr = nl->header;
        if (hdr->params.count != 1 || !hdr->last || hdr->last->op != IR_COND_BR_OP ||
            hdr->last->at.succ_count != 2)
            continue;
        IrBlock *body_bb = hdr->last->at.succs[0].block;
        IrBlock *exit_bb = hdr->last->at.succs[1].block;
        if (!is_in_loop(nl->in_loop, bcap, body_bb) || is_in_loop(nl->in_loop, bcap, exit_bb))
            continue;
        IrValue *hcond = hdr->last->operands[0];
        if (!hcond->def || !is_bi(hcond->def, "cmp_slt_Int64") || hcond->def->operand_count != 2)
            continue;
        IrValue *i_param = hdr->params.items[0];
        if (!match_int_val_of_param(hcond->def->operands[0], i_param)) continue;
        IrValue *rows_v = hcond->def->operands[1];
        if (is_in_loop(nl->in_loop, bcap, value_def_block(rows_v))) continue;

        /* Exactly one outside predecessor passing i_init == 0. */
        IrBlock *outside_bb = NULL;
        uint32_t out_n = 0;
        for (uint32_t p = 0; p < hdr->preds.count; p++) {
            IrBlock *pb = hdr->preds.items[p];
            if (!is_in_loop(nl->in_loop, bcap, pb)) { outside_bb = pb; out_n++; }
        }
        if (out_n != 1 || !outside_bb->last || outside_bb->last->op != IR_BR_OP ||
            outside_bb->last->operand_count != 1 ||
            !is_zero_int_struct(outside_bb->last->operands[0]))
            continue;
        IrValue *i_init = outside_bb->last->operands[0];

        /* body_bb -> inner_hdr(0) with sum_slot initialized to +0.0 and row = i * cols. */
        if (!body_bb->last || body_bb->last->op != IR_BR_OP ||
            body_bb->last->operand_count != 1 || !is_zero_int_struct(body_bb->last->operands[0]))
            continue;
        IrBlock *inner_hdr = body_bb->last->at.succs[0].block;
        if (!is_in_loop(nl->in_loop, bcap, inner_hdr) || inner_hdr->params.count != 1) continue;

        IrValue *sum_slot = NULL, *row_v = NULL, *cols_v = NULL;
        const IrInst *row_smul = NULL;
        bool sum_zero = false, row_checked = false;
        for (const IrInst *it = body_bb->first; it; it = it->next) {
            if (it->op == IR_ALLOC_STACK_OP && it->result_count == 1) {
                if (sum_slot) { sum_slot = NULL; break; }
                sum_slot = it->results[0];
            } else if (it->op == IR_STORE_OP && it->operand_count == 2 &&
                       sum_slot && strip_addr_root(it->operands[1]) == sum_slot &&
                       is_zero_fp_struct(it->operands[0])) {
                sum_zero = true;
            } else if (is_bi(it, "smul_with_overflow_Int64") && it->operand_count == 3 &&
                       match_int_val_of_param(it->operands[0], i_param)) {
                cols_v = it->operands[1];
                row_smul = it;
                row_checked = true;
            } else if (it->op == IR_TUPLE_EXTRACT_OP && it->at.index == 0 &&
                       it->operand_count == 1 && it->operands[0]->def == row_smul && row_smul) {
                row_v = it->results[0];
            } else if (is_bi(it, "mul_Int64") && it->operand_count == 2 &&
                       match_int_val_of_param(it->operands[0], i_param) &&
                       it->operands[1] == cols_v) {
                row_v = it->results[0];
            } else if (ir_may_call(it) || ir_may_suspend(it) || ir_may_yield(it) ||
                       it->op == IR_STORE_OP || it->op == IR_COPY_ADDR_OP) {
                sum_slot = NULL;
                break;
            }
        }
        if (!sum_slot || !sum_zero || !row_checked || !row_v || !cols_v) continue;
        if (is_in_loop(nl->in_loop, bcap, value_def_block(cols_v))) continue;

        bool is_f64 = is_swift_struct(sum_slot->ty, "Double") || is_builtin_ty(sum_slot->ty, "FPIEEE64");
        bool is_f32 = is_swift_struct(sum_slot->ty, "Float") || is_builtin_ty(sum_slot->ty, "FPIEEE32");
        if (!is_f64 && !is_f32) continue;
        int64_t esize = is_f64 ? 8 : 4;
        const char *fadd_name = is_f64 ? "fadd_FPIEEE64" : "fadd_FPIEEE32";
        const char *fmul_name = is_f64 ? "fmul_FPIEEE64" : "fmul_FPIEEE32";

        /* inner_hdr: j < cols -> inner_body else outer_latch. */
        if (!inner_hdr->last || inner_hdr->last->op != IR_COND_BR_OP ||
            inner_hdr->last->at.succ_count != 2 || inner_hdr->preds.count != 2)
            continue;
        IrValue *j_param = inner_hdr->params.items[0];
        IrValue *icond = inner_hdr->last->operands[0];
        if (!icond->def || !is_bi(icond->def, "cmp_slt_Int64") ||
            !match_int_val_of_param(icond->def->operands[0], j_param) ||
            icond->def->operands[1] != cols_v)
            continue;
        IrBlock *inner_body = inner_hdr->last->at.succs[0].block;
        IrBlock *outer_latch = inner_hdr->last->at.succs[1].block;
        if (!is_in_loop(nl->in_loop, bcap, inner_body) ||
            !is_in_loop(nl->in_loop, bcap, outer_latch) ||
            inner_body->preds.count != 1 || outer_latch->preds.count != 1)
            continue;
        if (!inner_body->last || inner_body->last->op != IR_BR_OP ||
            inner_body->last->at.succs[0].block != inner_hdr ||
            inner_body->last->operand_count != 1)
            continue;
        if (!outer_latch->last || outer_latch->last->op != IR_BR_OP ||
            outer_latch->last->at.succs[0].block != hdr ||
            outer_latch->last->operand_count != 1)
            continue;

        /* Verify inner_body loads mat[row+j], vec[j], accumulates sum += mat*vec, increments j by 1. */
        IrValue *mat_base = NULL, *vec_base = NULL;
        IrValue *mat_count = NULL, *vec_count = NULL;
        IrValue *mat_idx = NULL, *mat_val = NULL, *vec_val = NULL;
        const IrInst *mat_sadd = NULL;
        bool saw_sum_store = false, body_ok = true;
        for (const IrInst *it = inner_body->first; it && body_ok; it = it->next) {
            if (ir_may_call(it) || ir_may_suspend(it) || ir_may_yield(it) ||
                it->op == IR_COPY_ADDR_OP || it->op == IR_ALLOC_STACK_OP) {
                body_ok = false;
                break;
            }
            if (is_bi(it, "sadd_with_overflow_Int64") && it->operand_count == 3 &&
                it->operands[0] == row_v &&
                match_int_val_of_param(it->operands[1], j_param)) {
                mat_sadd = it;
            } else if (it->op == IR_TUPLE_EXTRACT_OP && it->at.index == 0 &&
                       it->operand_count == 1 && it->operands[0]->def == mat_sadd && mat_sadd) {
                mat_idx = it->results[0];
            } else if (is_bi(it, "add_Int64") && it->operand_count == 2 &&
                       it->operands[0] == row_v &&
                       match_int_val_of_param(it->operands[1], j_param)) {
                mat_idx = it->results[0];
            } else if (is_bi(it, "cmp_uge_Int64") && it->operand_count == 2) {
                if (mat_idx && it->operands[0] == mat_idx) mat_count = it->operands[1];
                else if (match_int_val_of_param(it->operands[0], j_param)) vec_count = it->operands[1];
                else body_ok = false;
            } else if (it->op == IR_LOAD_OP && it->operand_count == 1) {
                if (strip_addr_root(it->operands[0]) == sum_slot) continue;
                const IrValue *base = NULL, *idx = NULL;
                if (!match_flat_fp_load(it, esize, &base, &idx)) { body_ok = false; break; }
                if (mat_idx && idx == mat_idx) { mat_base = (IrValue *)base; mat_val = it->results[0]; }
                else if (match_int_val_of_param(idx, j_param)) { vec_base = (IrValue *)base; vec_val = it->results[0]; }
                else body_ok = false;
            } else if (it->op == IR_STORE_OP && it->operand_count == 2) {
                if (saw_sum_store || !mat_val || !vec_val ||
                    strip_addr_root(it->operands[1]) != sum_slot) {
                    body_ok = false;
                    break;
                }
                const IrValue *sv = it->operands[0];
                if (sv && sv->def && sv->def->op == IR_STRUCT_OP && sv->def->operand_count == 1)
                    sv = sv->def->operands[0];
                if (!sv || !sv->def || !is_bi(sv->def, fadd_name) || sv->def->operand_count != 2) {
                    body_ok = false;
                    break;
                }
                const IrValue *a0 = sv->def->operands[0], *a1 = sv->def->operands[1];
                const IrValue *prod = NULL;
                if (slot_of_loaded_int((IrValue *)a0) == sum_slot) prod = a1;
                else if (slot_of_loaded_int((IrValue *)a1) == sum_slot) prod = a0;
                else { body_ok = false; break; }
                if (!prod->def || !is_bi(prod->def, fmul_name) || prod->def->operand_count != 2) {
                    body_ok = false;
                    break;
                }
                IrValue *p0 = strip_val_wraps(prod->def->operands[0]);
                IrValue *p1 = strip_val_wraps(prod->def->operands[1]);
                if (!((p0 == mat_val && p1 == vec_val) || (p0 == vec_val && p1 == mat_val))) {
                    body_ok = false;
                    break;
                }
                saw_sum_store = true;
            }
        }
        if (!body_ok || !saw_sum_store || !mat_base || !vec_base || !mat_count || !vec_count)
            continue;
        /* Verify j increment is +1. */
        const IrValue *j_next = inner_body->last->operands[0];
        if (!j_next->def || j_next->def->op != IR_STRUCT_OP || j_next->def->operand_count != 1)
            continue;
        const IrValue *j_add = j_next->def->operands[0];
        int64_t step1 = 0;
        if (!j_add->def || !is_bi(j_add->def, "add_Int64") || j_add->def->operand_count != 2 ||
            !match_int_val_of_param(j_add->def->operands[0], j_param) ||
            !is_int_lit(j_add->def->operands[1], &step1) || step1 != 1)
            continue;

        /* Verify outer_latch stores sum_slot to out[i] and increments i by +1. */
        IrValue *out_base = NULL, *out_count = NULL;
        bool saw_out_store = false, latch_ok = true;
        for (const IrInst *it = outer_latch->first; it && latch_ok; it = it->next) {
            if (ir_may_call(it) || ir_may_suspend(it) || ir_may_yield(it) ||
                it->op == IR_COPY_ADDR_OP) {
                latch_ok = false;
                break;
            }
            if (is_bi(it, "cmp_uge_Int64") && it->operand_count == 2 &&
                match_int_val_of_param(it->operands[0], i_param)) {
                out_count = it->operands[1];
            } else if (it->op == IR_STORE_OP && it->operand_count == 2) {
                if (saw_out_store) { latch_ok = false; break; }
                const IrValue *sv = strip_val_wraps(it->operands[0]);
                if (!sv || !sv->def || sv->def->op != IR_LOAD_OP ||
                    strip_addr_root(sv->def->operands[0]) != sum_slot) {
                    latch_ok = false;
                    break;
                }
                const IrValue *p2a = it->operands[1];
                if (!p2a || !p2a->def || p2a->def->op != IR_POINTER_TO_ADDRESS_OP ||
                    p2a->def->operand_count != 1) { latch_ok = false; break; }
                const IrValue *irp = p2a->def->operands[0];
                if (!irp || !irp->def || irp->def->op != IR_INDEX_RAW_POINTER_OP ||
                    irp->def->operand_count != 2) { latch_ok = false; break; }
                const IrValue *oidx = NULL;
                if (!match_scaled_elem_off(irp->def->operands[1], esize, &oidx) ||
                    !match_int_val_of_param(oidx, i_param)) {
                    latch_ok = false;
                    break;
                }
                out_base = irp->def->operands[0];
                saw_out_store = true;
            }
        }
        if (!latch_ok || !saw_out_store || !out_base || !out_count) continue;
        const IrValue *i_next = outer_latch->last->operands[0];
        if (!i_next->def || i_next->def->op != IR_STRUCT_OP || i_next->def->operand_count != 1)
            continue;
        const IrValue *i_add = i_next->def->operands[0];
        step1 = 0;
        if (!i_add->def || !is_bi(i_add->def, "add_Int64") || i_add->def->operand_count != 2 ||
            !match_int_val_of_param(i_add->def->operands[0], i_param) ||
            !is_int_lit(i_add->def->operands[1], &step1) || step1 != 1)
            continue;

        /* Confirm all base pointers & counts are loop-invariant and roots are disjoint from out. */
        if (is_in_loop(nl->in_loop, bcap, value_def_block(mat_base)) ||
            is_in_loop(nl->in_loop, bcap, value_def_block(vec_base)) ||
            is_in_loop(nl->in_loop, bcap, value_def_block(out_base)) ||
            is_in_loop(nl->in_loop, bcap, value_def_block(mat_count)) ||
            is_in_loop(nl->in_loop, bcap, value_def_block(vec_count)) ||
            is_in_loop(nl->in_loop, bcap, value_def_block(out_count)))
            continue;
        IrValue *mat_root = trace_direct_arr_root_from_base(mat_base);
        IrValue *vec_root = trace_direct_arr_root_from_base(vec_base);
        IrValue *out_root = trace_direct_arr_root_from_base(out_base);
        if (!mat_root || !vec_root || !out_root || mat_root == out_root || vec_root == out_root)
            continue;

        /* Emit exact overflow-free preheader guard -> rapid_fp_matvec_*. */
        SrcLoc loc = hdr->first ? hdr->first->loc : one_no_loc();
        IrB b = {.m = m, .f = f, .block = NULL, .loc = loc, .implicit = true};
        IrBlock *mg_bb = irb_block(&b);
        IrBlock *mv_bb = irb_block(&b);

        IrInst *old_br = outside_bb->last;
        detach_inst(old_br);
        irb_at(&b, outside_bb);
        irb_br(&b, mg_bb, NULL, 0);

        irb_at(&b, mg_bb);
        IrValue *zero = irb_int(&b, i64_ty, 0);
        IrValue *z1 = irb_int(&b, i1_ty, 0);
        IrValue *c1 = emit_bi(&b, "cmp_sgt_Int64", i1_ty, (IrValue *const[]){rows_v, zero}, 2);
        IrValue *c2 = emit_bi(&b, "cmp_sgt_Int64", i1_ty, (IrValue *const[]){cols_v, zero}, 2);
        IrValue *c3 = emit_bi(&b, "cmp_ule_Int64", i1_ty, (IrValue *const[]){rows_v, out_count}, 2);
        IrValue *c4 = emit_bi(&b, "cmp_ule_Int64", i1_ty, (IrValue *const[]){cols_v, vec_count}, 2);
        const TyElem tup_elems[2] = {{.type = i64_ty}, {.type = i1_ty}};
        const Ty *tup_ty = ty_tuple(m->cx, tup_elems, 2);
        IrValue *prod_t = emit_bi(&b, "smul_with_overflow_Int64", tup_ty,
                                  (IrValue *const[]){rows_v, cols_v, z1}, 3);
        IrValue *mn = irb_inst(&b, IR_TUPLE_EXTRACT_OP, &prod_t, 1,
                               &(IrAttrs){.index = 0}, NULL, 0)->results[0];
        IrValue *ovf = irb_inst(&b, IR_TUPLE_EXTRACT_OP, &prod_t, 1,
                                &(IrAttrs){.index = 1}, NULL, 0)->results[0];
        IrValue *no_ovf = emit_bi(&b, "xor_Int1", i1_ty,
                                  (IrValue *const[]){ovf, irb_int(&b, i1_ty, 1)}, 2);
        IrValue *c5 = emit_bi(&b, "cmp_ule_Int64", i1_ty, (IrValue *const[]){mn, mat_count}, 2);
        IrValue *ok = emit_bi(&b, "and_Int1", i1_ty, (IrValue *const[]){c1, c2}, 2);
        ok = emit_bi(&b, "and_Int1", i1_ty, (IrValue *const[]){ok, c3}, 2);
        ok = emit_bi(&b, "and_Int1", i1_ty, (IrValue *const[]){ok, c4}, 2);
        ok = emit_bi(&b, "and_Int1", i1_ty, (IrValue *const[]){ok, no_ovf}, 2);
        ok = emit_bi(&b, "and_Int1", i1_ty, (IrValue *const[]){ok, c5}, 2);
        IrSucc ss[2] = {{.block = mv_bb, .first = 1, .count = 0},
                        {.block = hdr, .first = 1, .count = 1}};
        (void)irb_inst(&b, IR_COND_BR_OP, (IrValue *const[]){ok, i_init}, 2,
                       &(IrAttrs){.succs = ss, .succ_count = 2}, NULL, 0);

        irb_at(&b, mv_bb);
        const char *mv_name = is_f64 ? "rapid_fp_matvec_FPIEEE64" : "rapid_fp_matvec_FPIEEE32";
        irb_inst(&b, IR_BUILTIN_OP,
                 (IrValue *const[]){mat_base, vec_base, out_base, rows_v, cols_v}, 5,
                 &(IrAttrs){.text = sv_from_cstr(mv_name)}, NULL, 0);
        irb_br(&b, exit_bb, NULL, 0);

        ir_preds(f);
        return true;
    }
    return false;
}

/* =========================================================================
 * Sub-pass E: fuse canonical counted affine map loops
 *   i = 0; while i < n { dst[i] = src[i] * alpha + beta; i &+= 1 }
 * into a single range-guarded rapid_fp_affine_map_* call.
 * ========================================================================= */

static bool extract_fp_const_attr(IrValue *v, const Ty *fp_ty, IrAttrs *attr_out) {
    v = strip_val_wraps(v);
    if (!v || !v->def) return false;
    if (v->def->op == IR_FLOAT_LITERAL_OP && v->ty == fp_ty) {
        *attr_out = v->def->at;
        return true;
    }
    if (v->def->op == IR_STRUCT_OP && v->def->operand_count == 1) {
        IrValue *fl = v->def->operands[0];
        if (fl && fl->def && fl->def->op == IR_FLOAT_LITERAL_OP && fl->ty == fp_ty) {
            *attr_out = fl->def->at;
            return true;
        }
    }
    if (v->def->op == IR_APPLY_OP && v->def->operand_count >= 2 &&
        is_fp_lit_init_callee(v->def->operands[0])) {
        IrValue *fl = v->def->operands[1];
        if (fl->def && fl->def->op == IR_FLOAT_LITERAL_OP && fl->ty == fp_ty) {
            *attr_out = fl->def->at;
            return true;
        }
    }
    return false;
}

static IrFunc *map_leaf(IrModule *m, Arena *arena, const Ty *lane, char kind,
                        const char *expr, uint32_t streams, uint32_t scalars);

/* The slot-based form updates the induction variable only once on the
 * fast edge. Its address must not have escaped into either buffer. */
static bool affine_local_index(const IrFunc *f, const IrValue *slot) {
    for (uint32_t k = 0; k < f->blocks.count; ++k) {
        for (IrInst *i = f->blocks.items[k]->first; i; i = i->next) {
            for (uint32_t j = 0; j < i->operand_count; ++j) {
                if (!i->operands[j]->is_addr) continue;
                IrValue *root = strip_addr_root(i->operands[j]);
                /* Do not mistake reaching the walk limit for a disjoint root. */
                if (root->def && root->def->op == IR_BEGIN_ACCESS_OP) return false;
                if (root != slot) continue;
                if (i->op == IR_DEBUG_VALUE_OP || i->op == IR_DEALLOC_STACK_OP ||
                    i->op == IR_END_ACCESS_OP || i->op == IR_FIX_LIFETIME_OP ||
                    (i->op == IR_BEGIN_ACCESS_OP && !(i->at.flags & IR_F_DYNAMIC)) ||
                    (i->op == IR_LOAD_OP && (i->at.flags & IR_F_TRIVIAL)) ||
                    (i->op == IR_STORE_OP && j == 1 && (i->at.flags & IR_F_TRIVIAL))) continue;
                return false;
            }
        }
    }
    return true;
}

static bool affine_safe_inst(const IrInst *i, const IrInst *load, const IrValue *slot) {
    switch (i->op) {
    case IR_BR_OP: case IR_COND_BR_OP: case IR_DEBUG_VALUE_OP:
    case IR_STRUCT_OP: case IR_STRUCT_EXTRACT_OP: case IR_POINTER_TO_ADDRESS_OP:
    case IR_INDEX_ADDR_OP: case IR_INTEGER_LITERAL_OP: case IR_FLOAT_LITERAL_OP:
    case IR_FUNCTION_REF_OP: case IR_END_ACCESS_OP: return true;
    case IR_BEGIN_ACCESS_OP: return !(i->at.flags & IR_F_DYNAMIC);
    case IR_LOAD_OP:
        return (i->at.flags & IR_F_TRIVIAL) && (i == load || strip_addr_root(i->operands[0]) == slot);
    case IR_STORE_OP: return (i->at.flags & IR_F_TRIVIAL) != 0;
    case IR_APPLY_OP: return is_fp_lit_init_callee(i->operands[0]) && !(i->at.flags & IR_F_AWAIT);
    case IR_BUILTIN_OP:
        return is_bi(i, "cmp_slt_Int64") || is_bi(i, "cmp_sge_Int64") || is_bi(i, "cmp_uge_Int64") ||
               is_bi(i, "add_Int64") || is_bi(i, "fadd_FPIEEE32") || is_bi(i, "fadd_FPIEEE64") ||
               is_bi(i, "fmul_FPIEEE32") || is_bi(i, "fmul_FPIEEE64");
    default: return false;
    }
}

static bool optimize_fp_affine_map_loops(IrModule *m, IrFunc *f, Arena *arena) {
    if (f->blocks.count < 4 || f->blocks.count + 8 > LFP_MAX_BLOCKS) return false;
    const Ty *i64_ty = ty_builtin(m->cx, "Int64");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    if (!i64_ty || !i1_ty) return false;

    ir_preds(f);
    IrDom *dom = ir_dom(f, arena);
    if (!dom) return false;
    uint32_t bcap = f->block_count;

    NatLoop loops[LFP_MAX_LOOPS];
    uint32_t loop_count = collect_loops(f, arena, dom, loops, LFP_MAX_LOOPS);
    if (!loop_count) return false;

    for (uint32_t li = 0; li < loop_count; li++) {
        NatLoop *nl = &loops[li];
        IrBlock *hdr = nl->header;
        if (hdr->params.count != 0 || !hdr->last || hdr->last->op != IR_COND_BR_OP ||
            hdr->last->at.succ_count != 2) {
            continue;
        }
        IrBlock *t_blk = hdr->last->at.succs[0].block;
        IrBlock *f_blk = hdr->last->at.succs[1].block;
        IrBlock *body_bb = NULL;
        bool exit_on_true = false;
        if (is_in_loop(nl->in_loop, bcap, t_blk) && !is_in_loop(nl->in_loop, bcap, f_blk)) {
            body_bb = t_blk;
        } else if (is_in_loop(nl->in_loop, bcap, f_blk) && !is_in_loop(nl->in_loop, bcap, t_blk)) {
            body_bb = f_blk; exit_on_true = true;
        } else {
            continue;
        }

        IrBlock *outside_bb = NULL;
        uint32_t out_n = 0;
        for (uint32_t p = 0; p < hdr->preds.count; p++) {
            IrBlock *pb = hdr->preds.items[p];
            if (!is_in_loop(nl->in_loop, bcap, pb)) { outside_bb = pb; out_n++; }
        }
        if (out_n != 1 || !outside_bb->last || outside_bb->last->op != IR_BR_OP ||
            outside_bb->last->operand_count != 0) {
            continue;
        }

        IrValue *cond = hdr->last->operands[0];
        if (!cond->def || cond->def->operand_count != 2) continue;
        bool is_slt = is_bi(cond->def, "cmp_slt_Int64") && !exit_on_true;
        bool is_sge = is_bi(cond->def, "cmp_sge_Int64") && exit_on_true;
        if (!is_slt && !is_sge) continue;

        IrValue *i_slot = slot_of_loaded_int(cond->def->operands[0]);
        IrValue *limit_w = cond->def->operands[1];
        IrValue *limit_root = strip_val_wraps(limit_w);
        if (!i_slot || is_in_loop(nl->in_loop, bcap, value_def_block(limit_root))) continue;

        /* Match hoisted read (src[i]) in body_bb and hoisted store (dst[i]) in src.cont_bb. */
        HoistedRead src_r;
        if (!match_hoisted_fp_read_slot(body_bb, i_slot, nl, bcap, &src_r)) continue;
        if (src_r.base_off != NULL) continue;

        IrBlock *dst_chk_bb = src_r.cont_bb;
        if (!dst_chk_bb->last || dst_chk_bb->last->op != IR_COND_BR_OP ||
            dst_chk_bb->last->at.succ_count != 2 || !dst_chk_bb->last->operands[0]->def ||
            !is_bi(dst_chk_bb->last->operands[0]->def, "cmp_uge_Int64")) {
            continue;
        }
        IrValue *dst_idx = dst_chk_bb->last->operands[0]->def->operands[0];
        IrValue *dst_count = dst_chk_bb->last->operands[0]->def->operands[1];
        if (slot_of_loaded_int(dst_idx) != i_slot ||
            is_in_loop(nl->in_loop, bcap, value_def_block(dst_count))) {
            continue;
        }
        IrBlock *dst_fast_bb = dst_chk_bb->last->at.succs[1].block;
        IrBlock *dst_slow_bb = dst_chk_bb->last->at.succs[0].block;
        if (!is_in_loop(nl->in_loop, bcap, dst_fast_bb) ||
            !is_in_loop(nl->in_loop, bcap, dst_slow_bb) ||
            !dst_fast_bb->last || dst_fast_bb->last->op != IR_BR_OP) {
            continue;
        }
        IrBlock *back_bb = dst_fast_bb->last->at.succs[0].block;
        if (!back_bb->last || back_bb->last->op != IR_BR_OP ||
            back_bb->last->at.succs[0].block != hdr) {
            continue;
        }

        /* Find the single dst[i] store in dst_fast_bb and verify dst[i] = src[i] * alpha + beta. */
        IrInst *dst_store = NULL;
        for (IrInst *it = dst_fast_bb->first; it; it = it->next) {
            if (it->op == IR_STORE_OP && it->operand_count == 2) {
                if (dst_store) { dst_store = NULL; break; }
                dst_store = it;
            }
        }
        if (!dst_store || !(dst_store->at.flags & IR_F_TRIVIAL) ||
            dst_store->operands[0]->ty != src_r.res_val->ty || !dst_store->operands[1]->def ||
            dst_store->operands[1]->def->op != IR_INDEX_ADDR_OP ||
            !dst_store->operands[1]->def->operands[0]->def ||
            dst_store->operands[1]->def->operands[0]->def->op != IR_POINTER_TO_ADDRESS_OP) {
            continue;
        }
        IrValue *dst_base_rp = dst_store->operands[1]->def->operands[0]->def->operands[0];
        if (is_in_loop(nl->in_loop, bcap, value_def_block(dst_base_rp))) continue;
        if (dst_store->operands[1]->def->operands[1] != dst_idx) continue;
        if (!is_in_loop(nl->in_loop, bcap, value_def_block(strip_val_wraps(cond->def->operands[0]))) ||
            !is_in_loop(nl->in_loop, bcap, value_def_block(strip_val_wraps(src_r.idx_w))) ||
            !is_in_loop(nl->in_loop, bcap, value_def_block(strip_val_wraps(dst_idx))) ||
            !affine_local_index(f, i_slot)) continue;
        /* The read matcher admits only builtin lanes and the two
         * standard floating wrappers. Verify the latter's storage. */
        if (src_r.res_val->ty != src_r.fp_ty) {
            const Ty *const *parts;
            uint32_t count;
            if (!tl_parts(m->cx, src_r.res_val->ty, f->generics, &parts, &count) ||
                count != 1 || parts[0] != src_r.fp_ty) continue;
        }

        /* Confirm no other stores/calls in hot blocks. */
        IrBlock *src_old_slow = (src_r.slow_bb->last && src_r.slow_bb->last->at.succ_count == 1 &&
                                 src_r.slow_bb->last->at.succs[0].block != src_r.cont_bb)
                                ? src_r.slow_bb->last->at.succs[0].block : NULL;
        IrBlock *dst_old_slow = (dst_slow_bb->last && dst_slow_bb->last->at.succ_count == 1 &&
                                 dst_slow_bb->last->at.succs[0].block != back_bb)
                                ? dst_slow_bb->last->at.succs[0].block : NULL;
        bool clean = true;
        for (uint32_t bi = 0; bi < nl->block_count && clean; bi++) {
            IrBlock *bb = nl->blocks[bi];
            if (bb != hdr && bb != body_bb && bb != src_r.fast_bb && bb != dst_chk_bb &&
                bb != dst_fast_bb && bb != back_bb) {
                if (bb == src_r.slow_bb || bb == src_old_slow ||
                    bb == dst_slow_bb || bb == dst_old_slow) continue;
                /* Skip unreachable dead blocks (0 preds) left by earlier hoisting. */
                if (bb->preds.count == 0) continue;
                clean = false; break;
            }
            for (const IrInst *it = bb->first; it; it = it->next) {
                if (!affine_safe_inst(it, src_r.fast_bb->last->operands[0]->def, i_slot) ||
                    (it->op == IR_STORE_OP && it != dst_store && bb != back_bb)) {
                    clean = false; break;
                }
            }
        }
        if (!clean) continue;

        const char *fadd_name = src_r.elem_size == 8 ? "fadd_FPIEEE64" : "fadd_FPIEEE32";
        const char *fmul_name = src_r.elem_size == 8 ? "fmul_FPIEEE64" : "fmul_FPIEEE32";
        IrValue *sv = dst_store->operands[0];
        if (sv->def && sv->def->op == IR_STRUCT_OP && sv->def->operand_count == 1)
            sv = sv->def->operands[0];
        if (!sv->def || !is_bi(sv->def, fadd_name) || sv->def->operand_count != 2) continue;

        IrValue *mul_v = NULL, *beta_v = NULL;
        if (sv->def->operands[0]->def && is_bi(sv->def->operands[0]->def, fmul_name)) {
            mul_v = sv->def->operands[0]; beta_v = sv->def->operands[1];
        } else if (sv->def->operands[1]->def && is_bi(sv->def->operands[1]->def, fmul_name)) {
            mul_v = sv->def->operands[1]; beta_v = sv->def->operands[0];
        } else {
            continue;
        }
        if (mul_v->def->operand_count != 2) continue;
        IrValue *alpha_v = NULL;
        if (strip_val_wraps(mul_v->def->operands[0]) == src_r.res_val)
            alpha_v = mul_v->def->operands[1];
        else if (strip_val_wraps(mul_v->def->operands[1]) == src_r.res_val)
            alpha_v = mul_v->def->operands[0];
        else
            continue;

        IrAttrs alpha_attr = {0}, beta_attr = {0};
        if (!extract_fp_const_attr(alpha_v, src_r.fp_ty, &alpha_attr) ||
            !extract_fp_const_attr(beta_v, src_r.fp_ty, &beta_attr)) {
            continue;
        }

        /* Confirm back_bb only increments i_slot by +1. */
        bool saw_i_inc = false;
        for (const IrInst *it = back_bb->first; it; it = it->next) {
            if (it->op == IR_STORE_OP && it->operand_count == 2) {
                if (saw_i_inc || strip_addr_root(it->operands[1]) != i_slot) { saw_i_inc = false; break; }
                IrValue *nv = it->operands[0];
                if (nv->def && nv->def->op == IR_STRUCT_OP && nv->def->operand_count == 1)
                    nv = nv->def->operands[0];
                int64_t step = 0;
                if (!nv->def || !is_bi(nv->def, "add_Int64") ||
                    slot_of_loaded_int(nv->def->operands[0]) != i_slot ||
                    !is_in_loop(nl->in_loop, bcap, value_def_block(strip_val_wraps(nv->def->operands[0]))) ||
                    !is_int_lit(nv->def->operands[1], &step) || step != 1) {
                    saw_i_inc = false; break;
                }
                saw_i_inc = true;
            }
        }
        if (!saw_i_inc) continue;

        /* Confirm dst is a unique hoisted local array. */
        if (!is_local_alloc(arr_root_of_base_rp(dst_base_rp))) continue;

        const Dcl *i_field = NULL, *limit_field = NULL;
        if (i_slot->ty != i64_ty && !find_single_field(m->cx, i_slot->ty, &i_field)) continue;
        bool limit_in_loop = is_in_loop(nl->in_loop, bcap, value_def_block(limit_w));
        if (limit_in_loop && limit_root->ty != i64_ty &&
            !find_single_field(m->cx, limit_root->ty, &limit_field)) {
            continue;
        }

        /* Preserve both operand orders, including the choice of NaN when
         * both operands are NaNs. The scalar builtin has one fixed order. */
        bool scale_first = mul_v->def->operands[0] == alpha_v;
        bool bias_first = sv->def->operands[0] == beta_v;
        IrFunc *leaf = NULL;
        if (m->cx->options && m->cx->options->optimize == ONE_LEVEL_SPEED) {
            const char *expr = bias_first ? (scale_first ? "xy1ma" : "x1yma")
                                          : (scale_first ? "x1mya" : "1xmya");
            leaf = map_leaf(m, arena, src_r.fp_ty, src_r.elem_size == 8 ? 'd' : 'f', expr, 2, 2);
        }
        if (!leaf && (scale_first || bias_first)) continue;

        SrcLoc loc = hdr->first ? hdr->first->loc : one_no_loc();
        IrB b = {.m = m, .f = f, .block = NULL, .loc = loc, .implicit = true};
        IrBlock *ag_bb = irb_block(&b);
        IrBlock *am_bb = irb_block(&b);
        outside_bb->last->at.succs[0].block = ag_bb;

        irb_at(&b, ag_bb);
        IrValue *lim_v = limit_in_loop
            ? (limit_field ? irb_field(&b, limit_root, limit_field) : limit_root)
            : limit_w;
        IrValue *zero = irb_int(&b, i64_ty, 0);
        IrValue *i_init_v = irb_load(&b, i_slot, IR_F_TRIVIAL);
        IrValue *i_init_w = i_field ? irb_field(&b, i_init_v, i_field) : i_init_v;
        IrValue *c0 = emit_bi(&b, "cmp_eq_Int64", i1_ty, (IrValue *const[]){i_init_w, zero}, 2);
        IrValue *c1 = emit_bi(&b, "cmp_sgt_Int64", i1_ty, (IrValue *const[]){lim_v, zero}, 2);
        IrValue *c2 = emit_bi(&b, "cmp_ule_Int64", i1_ty, (IrValue *const[]){lim_v, src_r.count}, 2);
        IrValue *c3 = emit_bi(&b, "cmp_ule_Int64", i1_ty, (IrValue *const[]){lim_v, dst_count}, 2);
        IrValue *ok = emit_bi(&b, "and_Int1", i1_ty, (IrValue *const[]){c0, c1}, 2);
        ok = emit_bi(&b, "and_Int1", i1_ty, (IrValue *const[]){ok, c2}, 2);
        ok = emit_bi(&b, "and_Int1", i1_ty, (IrValue *const[]){ok, c3}, 2);
        if (leaf) {
            IrValue *max = irb_int(&b, i64_ty, INT64_MAX / src_r.elem_size);
            IrValue *fits = emit_bi(&b, "cmp_ule_Int64", i1_ty, (IrValue *[]){lim_v, max}, 2);
            ok = emit_bi(&b, "and_Int1", i1_ty, (IrValue *[]){ok, fits}, 2);
        }
        irb_cond_br(&b, ok, am_bb, hdr);

        irb_at(&b, am_bb);
        IrValue *a_lit = irb_inst(&b, IR_FLOAT_LITERAL_OP, NULL, 0,
                                  &alpha_attr, NULL, 0)->results[0];
        IrValue *b_lit = irb_inst(&b, IR_FLOAT_LITERAL_OP, NULL, 0,
                                  &beta_attr, NULL, 0)->results[0];
        const char *am_name = src_r.elem_size == 8
            ? "rapid_fp_affine_map_FPIEEE64" : "rapid_fp_affine_map_FPIEEE32";
        if (leaf) {
            IrValue *args[] = {dst_base_rp, lim_v, src_r.base_rp,
                               bias_first ? b_lit : a_lit, bias_first ? a_lit : b_lit};
            irb_apply(&b, irb_func_ref(&b, leaf), NULL, args, 5, 0);
        } else {
            irb_inst(&b, IR_BUILTIN_OP,
                     (IrValue *const[]){src_r.base_rp, dst_base_rp, lim_v, a_lit, b_lit}, 5,
                     &(IrAttrs){.text = sv_from_cstr(am_name)}, NULL, 0);
        }
        IrValue *out_i = i_field ? irb_struct(&b, i_slot->ty, &lim_v, 1) : lim_v;
        irb_store(&b, out_i, i_slot, IR_F_TRIVIAL);
        /* Recompute header values that may be live on the exit edge. */
        irb_br(&b, hdr, NULL, 0);

        ir_preds(f);
        return true;
    }
    return false;
}

static bool narrow_single_field_struct_params(IrModule *m, IrFunc *f, Arena *arena) {
    bool changed = false;
    ir_preds(f);
    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        IrBlock *bb = f->blocks.items[bi];
        if (!bb->params.count || !bb->preds.count) continue;
        for (uint32_t pi = 0; pi < bb->params.count; pi++) {
            IrValue *param = bb->params.items[pi];
            if (!param || param->is_addr || param->own != IR_NONE || !param->uses) continue;
            if (!is_lfp_trivial_struct_elem(m->cx, f->generics, param->ty)) continue;

            /* All uses of param must be struct_extract of the exact same field. */
            const Dcl *fld = NULL;
            const Ty *fld_ty = NULL;
            uint32_t extract_count = 0;
            bool ok = true;
            for (uint32_t b2 = 0; b2 < f->blocks.count && ok; b2++) {
                for (IrInst *it = f->blocks.items[b2]->first; it && ok; it = it->next) {
                    for (uint32_t k = 0; k < it->operand_count; k++) {
                        if (it->operands[k] != param) continue;
                        if (it->op == IR_STRUCT_EXTRACT_OP && it->operand_count == 1 &&
                            it->result_count == 1 && it->at.decl && k == 0) {
                            if (!fld) { fld = it->at.decl; fld_ty = it->results[0]->ty; }
                            else if (fld != it->at.decl) { ok = false; break; }
                            extract_count++;
                        } else if (it->op == IR_DEBUG_VALUE_OP || it->op == IR_FIX_LIFETIME_OP) {
                            continue;
                        } else {
                            ok = false;
                            break;
                        }
                    }
                }
            }
            if (!ok || !fld || !fld_ty || !extract_count) continue;

            /* Verify every predecessor supplies param via an unconditional BR. */
            IrInst *pred_brs[16];
            uint32_t n_preds = 0;
            for (uint32_t b2 = 0; b2 < f->blocks.count && ok; b2++) {
                IrInst *term = f->blocks.items[b2]->last;
                if (!term || !term->at.succs) continue;
                for (uint32_t s = 0; s < term->at.succ_count; s++) {
                    if (term->at.succs[s].block != bb) continue;
                    if (term->op != IR_BR_OP || s != 0 || pi >= term->at.succs[s].count ||
                        term->at.succs[s].first + pi >= term->operand_count || n_preds >= 16) {
                        ok = false;
                        break;
                    }
                    pred_brs[n_preds++] = term;
                }
            }
            if (!ok || !n_preds) continue;

            ONE_VEC(IrInst *) extracts = {0};
            for (uint32_t b2 = 0; b2 < f->blocks.count; b2++) {
                for (IrInst *it = f->blocks.items[b2]->first; it; it = it->next) {
                    if (it->op == IR_STRUCT_EXTRACT_OP && it->operand_count == 1 &&
                        it->operands[0] == param && it->result_count == 1 && it->at.decl == fld) {
                        *ONE_PUSH(arena, &extracts) = it;
                    }
                }
            }

            /* Project each predecessor's incoming struct argument to #fld before the BR. */
            for (uint32_t p = 0; p < n_preds; p++) {
                IrInst *br = pred_brs[p];
                uint32_t opi = br->at.succs[0].first + pi;
                IrValue *arg = br->operands[opi];
                IrValue *proj = NULL;
                if (arg && arg->def && arg->def->block == br->block &&
                    arg->def->op == IR_LOAD_OP && (arg->def->at.flags & IR_F_TRIVIAL) &&
                    arg->def->operand_count == 1 && arg->uses == 1) {
                    IrValue *src_ad = arg->def->operands[0];
                    IrInst *sea = ir_insert_before(arg->def, IR_STRUCT_ELEMENT_ADDR_OP, &src_ad, 1,
                                                   &(IrAttrs){.decl = fld}, NULL, 0);
                    IrInst *fld_ld = sea && sea->result_count == 1
                        ? ir_insert_before(arg->def, IR_LOAD_OP, sea->results, 1,
                                           &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)
                        : NULL;
                    if (fld_ld && fld_ld->result_count == 1) {
                        proj = fld_ld->results[0];
                        detach_inst(arg->def);
                    }
                }
                if (!proj) {
                    IrInst *ex = ir_insert_before(br, IR_STRUCT_EXTRACT_OP, &arg, 1,
                                                  &(IrAttrs){.decl = fld}, NULL, 0);
                    if (!ex || ex->result_count != 1) { ok = false; break; }
                    proj = ex->results[0];
                }
                if (arg && arg->uses) arg->uses--;
                br->operands[opi] = proj;
                proj->uses++;
            }
            if (!ok) continue;

            param->ty = fld_ty;
            uint32_t vc = f->value_count;
            IrValue **by = ONE_NEW_N(arena, IrValue *, vc ? vc : 1);
            for (uint32_t ei = 0; ei < extracts.count; ei++) {
                IrInst *ex = extracts.items[ei];
                if (ex->results[0]->id < vc) by[ex->results[0]->id] = param;
            }
            ir_replace_uses(f, by);
            for (uint32_t ei = 0; ei < extracts.count; ei++) detach_inst(extracts.items[ei]);
            changed = true;
        }
    }
    return changed;
}

static IrValue *canon_idx_key(IrValue *v) {
    for (int step = 0; step < 8 && v && v->def; step++) {
        IrOp op = v->def->op;
        if ((op == IR_STRUCT_EXTRACT_OP || op == IR_COPY_VALUE_OP ||
             op == IR_MOVE_VALUE_OP || op == IR_BEGIN_BORROW_OP ||
             op == IR_UNCHECKED_OWNERSHIP_OP) && v->def->operand_count == 1) {
            v = v->def->operands[0];
            continue;
        }
        break;
    }
    return v;
}

/* Matches a hoisted bounds-check site:
 *   bb:      %oob = builtin "cmp_uge_Int64"(%idx, %hoisted_cnt)
 *            cond_br %oob, %trap_bb, %fast_bb
 *   fast_bb: %base_ad = pointer_to_address %hoisted_base
 *            %elem_ad = index_addr %base_ad, %idx
 *            ...
 *            br %cont_bb(%res?)
 * Also sweeps dead header loads left behind in `bb` after hoisting. */
static bool match_hoisted_check_bb(IrBlock *bb, IrValue **base_rp_out, IrValue **cnt_out,
                                   IrValue **idx_out, IrBlock **trap_out,
                                   IrBlock **fast_out, IrValue **elem_ad_out) {
    if (!bb || !bb->last || bb->last->op != IR_COND_BR_OP || bb->last->at.succ_count != 2)
        return false;
    IrValue *cond = bb->last->operands[0];
    if (!cond || !cond->def || !is_bi(cond->def, "cmp_uge_Int64") ||
        cond->def->operand_count != 2) {
        return false;
    }
    IrBlock *trap_bb = bb->last->at.succs[0].block;
    IrBlock *fast_bb = bb->last->at.succs[1].block;
    if (!trap_bb || !fast_bb || fast_bb->preds.count == 0 || fast_bb->params.count)
        return false;
    if (!trap_bb->first || !fast_bb->last || fast_bb->last->op != IR_BR_OP) return false;
    /* Confirm fast_bb computes index_addr(pointer_to_address(base_rp), idx). */
    IrValue *elem_ad = NULL;
    IrValue *base_rp = NULL;
    for (IrInst *it = fast_bb->first; it; it = it->next) {
        if (it->op == IR_INDEX_ADDR_OP && it->operand_count == 2 && it->result_count == 1) {
            IrValue *ba = it->operands[0];
            if (ba && ba->def && ba->def->op == IR_POINTER_TO_ADDRESS_OP &&
                ba->def->operand_count == 1) {
                elem_ad = it->results[0];
                base_rp = ba->def->operands[0];
                break;
            }
        }
    }
    if (!elem_ad || !base_rp) return false;
    /* Only match hoisted checks (base_rp is a block param from preheader, not local fast_bb). */
    if (value_def_block(base_rp) == fast_bb || value_def_block(base_rp) == bb) return false;
    *base_rp_out = base_rp;
    *cnt_out = cond->def->operands[1];
    *idx_out = cond->def->operands[0];
    *trap_out = trap_bb;
    *fast_out = fast_bb;
    *elem_ad_out = elem_ad;
    return true;
}

static bool sweep_dead_header_ops(IrBlock *bb) {
    bool any = false;
    for (int pass = 0; pass < 16; pass++) {
        bool removed = false;
        for (IrInst *it = bb->last; it; ) {
            IrInst *prev = it->prev;
            if (it->op == IR_END_BORROW_OP && it->operand_count == 1 &&
                it->operands[0] && it->operands[0]->def &&
                (it->operands[0]->def->op == IR_LOAD_BORROW_OP ||
                 it->operands[0]->def->op == IR_BEGIN_BORROW_OP) &&
                it->operands[0]->def->block == bb &&
                it->operands[0]->uses == 1) {
                detach_inst(it);
                removed = true;
                any = true;
                it = prev;
                continue;
            }
            if (it->result_count == 1 && it->results[0]->uses == 0 &&
                (it->results[0]->own == IR_NONE || it->results[0]->own == IR_GUARANTEED) &&
                (it->op == IR_INDEX_RAW_POINTER_OP || it->op == IR_POINTER_TO_ADDRESS_OP ||
                 it->op == IR_ADDRESS_TO_POINTER_OP || it->op == IR_STRUCT_ELEMENT_ADDR_OP ||
                 it->op == IR_STRUCT_EXTRACT_OP || it->op == IR_COPY_VALUE_OP ||
                 it->op == IR_MOVE_VALUE_OP || it->op == IR_INTEGER_LITERAL_OP ||
                 it->op == IR_BEGIN_BORROW_OP || it->op == IR_UNCHECKED_OWNERSHIP_OP ||
                 it->op == IR_LOAD_BORROW_OP ||
                 (it->op == IR_BUILTIN_OP &&
                  (is_bi(it, "castBitPatternFromBridgeObject") || is_bi(it, "and_Int64") ||
                   is_bi(it, "cmp_ne_Int64") || is_bi(it, "cmp_eq_Int64") ||
                   is_bi(it, "cmp_uge_Int64") || is_bi(it, "or_Int1") ||
                   is_bi(it, "inttoptr_RawPointer") || is_bi(it, "ptrtoint_Int64"))) ||
                 (it->op == IR_LOAD_OP && (it->at.flags & IR_F_TRIVIAL) != 0))) {
                detach_inst(it);
                removed = true;
                any = true;
            }
            it = prev;
        }
        if (!removed) break;
    }
    return any;
}

typedef struct ChainSeg {
    IrBlock *bb;
    IrBlock *fast_bb;
    IrBlock *cont_bb;
    IrValue *base_rp;
    IrValue *cnt;
    IrValue *idx;
    IrValue *idx_key;
    IrValue *elem_ad;
} ChainSeg;

typedef struct UniqCheck {
    IrValue *base_rp;
    IrValue *cnt;
    IrValue *idx;
    IrValue *idx_key;
    IrValue *fast_elem;
} UniqCheck;

static bool clone_seg_inst(IrB *b, const IrInst *src, IrValue *const *vmap, uint32_t vc,
                           IrValue **new_map) {
    if (src->op == IR_FUNCTION_REF_OP || src->op == IR_ALLOC_STACK_OP ||
        src->op == IR_DEALLOC_STACK_OP) {
        /* Dead leftovers from lowered slow-path calls (all live uses are in slow_bb). */
        return true;
    }
    if (src->op == IR_BEGIN_ACCESS_OP || src->op == IR_END_ACCESS_OP ||
        src->op == IR_END_BORROW_OP || src->op == IR_DEBUG_VALUE_OP ||
        src->op == IR_FIX_LIFETIME_OP || src->op == IR_COPY_VALUE_OP ||
        src->op == IR_MOVE_VALUE_OP || src->op == IR_BEGIN_BORROW_OP ||
        src->op == IR_UNCHECKED_OWNERSHIP_OP) {
        if (src->result_count == 1 && src->operand_count == 1 &&
            src->operands[0] && src->operands[0]->id < vc &&
            src->operands[0]->is_addr == src->results[0]->is_addr) {
            IrValue *mapped = vmap[src->operands[0]->id];
            if (!mapped) mapped = src->operands[0];
            if (src->results[0]->id < vc) new_map[src->results[0]->id] = mapped;
        }
        return true;
    }
    IrValue *ops[16];
    if (src->operand_count > 16) return false;
    for (uint32_t k = 0; k < src->operand_count; k++) {
        IrValue *ov = src->operands[k];
        ops[k] = (ov && ov->id < vc && vmap[ov->id]) ? vmap[ov->id] : ov;
    }
    IrInst *ci = NULL;
    switch (src->op) {
    case IR_STRUCT_ELEMENT_ADDR_OP:
    case IR_STRUCT_EXTRACT_OP:
    case IR_TUPLE_EXTRACT_OP:
    case IR_LOAD_OP:
    case IR_STORE_OP:
    case IR_STRUCT_OP:
    case IR_POINTER_TO_ADDRESS_OP:
    case IR_ADDRESS_TO_POINTER_OP:
    case IR_INDEX_ADDR_OP:
    case IR_INDEX_RAW_POINTER_OP:
    case IR_INTEGER_LITERAL_OP:
    case IR_FLOAT_LITERAL_OP:
    case IR_LOAD_BORROW_OP:
        ci = irb_inst(b, src->op, ops, src->operand_count, &src->at, NULL, 0);
        break;
    default: {
        const Ty *rtys[4];
        bool pass_rt = (src->op == IR_BUILTIN_OP || src->op == IR_OBJC_PROTOCOL_OP);
        if (pass_rt && src->result_count > 4) return false;
        if (pass_rt)
            for (uint32_t j = 0; j < src->result_count; j++) rtys[j] = src->results[j]->ty;
        ci = irb_inst(b, src->op, ops, src->operand_count, &src->at,
                      pass_rt ? rtys : NULL, pass_rt ? src->result_count : 0);
        break;
    }
    }
    if (!ci) return false;
    for (uint32_t j = 0; j < src->result_count && j < ci->result_count; j++) {
        if (src->results[j]->id < vc) new_map[src->results[j]->id] = ci->results[j];
    }
    return true;
}

static bool inst_safe_to_clone(const IrInst *it) {
    if (ir_may_call(it) || ir_may_suspend(it) || ir_may_yield(it)) return false;
    switch (it->op) {
    case IR_BEGIN_ACCESS_OP: case IR_END_ACCESS_OP:
    case IR_BEGIN_BORROW_OP: case IR_END_BORROW_OP:
    case IR_LOAD_BORROW_OP: case IR_COPY_VALUE_OP:
    case IR_MOVE_VALUE_OP: case IR_UNCHECKED_OWNERSHIP_OP:
    case IR_DEBUG_VALUE_OP: case IR_FIX_LIFETIME_OP:
    case IR_STRUCT_ELEMENT_ADDR_OP: case IR_STRUCT_EXTRACT_OP:
    case IR_TUPLE_EXTRACT_OP: case IR_STRUCT_OP: case IR_TUPLE_OP:
    case IR_ADDRESS_TO_POINTER_OP: case IR_POINTER_TO_ADDRESS_OP:
    case IR_INDEX_RAW_POINTER_OP: case IR_INDEX_ADDR_OP:
    case IR_BUILTIN_OP: case IR_INTEGER_LITERAL_OP: case IR_FLOAT_LITERAL_OP:
        return true;
    case IR_LOAD_OP:
    case IR_STORE_OP:
        return (it->at.flags & IR_F_TRIVIAL) != 0;
    case IR_FUNCTION_REF_OP:
        /* Only safe to skip if unused inside the fast body (slow_bb keeps the original). */
        return true;
    case IR_ALLOC_STACK_OP:
    case IR_DEALLOC_STACK_OP:
        return true;
    default:
        return false;
    }
}

/* Versions straight-line chains of >= 2 hoisted bounds-checked array accesses
 * behind a single deduplicated in-bounds guard, collapsing N diamonds + N block
 * param bounces + redundant madd/bounds checks into ONE straight-line fast block. */
static bool version_checked_array_chains(IrModule *m, IrFunc *f, Arena *arena) {
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    if (!i1_ty || f->blocks.count + 8 > LFP_MAX_BLOCKS) return false;
    ir_preds(f);
    IrDom *dom = ir_dom(f, arena);
    if (!dom) return false;

    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        IrBlock *start_bb = f->blocks.items[bi];
        if (!start_bb->preds.count || start_bb->params.count) continue;
        /* Only start at the head of a maximal chain (don't start mid-chain). */
        IrValue *b0 = NULL, *c0 = NULL, *i0 = NULL, *e0 = NULL;
        IrBlock *t0 = NULL, *f0 = NULL;
        if (!match_hoisted_check_bb(start_bb, &b0, &c0, &i0, &t0, &f0, &e0)) continue;
        /* Skip if start_bb is already the cont_bb of a predecessor hoisted check. */
        bool mid_chain = false;
        for (uint32_t pb = 0; pb < f->blocks.count && !mid_chain; pb++) {
            IrBlock *p = f->blocks.items[pb];
            IrValue *pb0 = NULL, *pc0 = NULL, *pi0 = NULL, *pe0 = NULL;
            IrBlock *pt0 = NULL, *pf0 = NULL;
            if (!match_hoisted_check_bb(p, &pb0, &pc0, &pi0, &pt0, &pf0, &pe0)) continue;
            if (pf0->last && pf0->last->op == IR_BR_OP && pf0->last->at.succ_count == 1 &&
                pf0->last->at.succs[0].block == start_bb && pb0 == b0) {
                mid_chain = true;
            }
        }
        if (mid_chain) continue;

        /* Skip if we already versioned this chain (any pred is a check_bb guarding start_bb). */
        bool already_versioned = false;
        for (uint32_t pi = 0; pi < start_bb->preds.count; pi++) {
            IrBlock *pr = start_bb->preds.items[pi];
            if (pr && pr->last && pr->last->op == IR_COND_BR_OP && pr->last->at.succ_count == 2 &&
                pr->last->at.succs[1].block == start_bb && pr->last->operands[0]->def &&
                (is_bi(pr->last->operands[0]->def, "and_Int1") ||
                 is_bi(pr->last->operands[0]->def, "xor_Int1"))) {
                already_versioned = true;
                break;
            }
        }
        if (already_versioned) continue;

        ChainSeg segs[32];
        uint32_t nseg = 0;
        IrBlock *cur = start_bb;
        while (cur && nseg < 32) {
            IrValue *brp = NULL, *cnt = NULL, *idx = NULL, *ead = NULL;
            IrBlock *trp = NULL, *fst = NULL;
            if (!match_hoisted_check_bb(cur, &brp, &cnt, &idx, &trp, &fst, &ead)) break;
            if (cur != start_bb && cur->preds.count != 2) break;
            if (cur != start_bb && cur->params.count > 1) break;
            IrInst *fbr = fst->last;
            if (!fbr || fbr->op != IR_BR_OP || fbr->at.succ_count != 1) break;
            IrBlock *cont = fbr->at.succs[0].block;
            if (!cont || cont->params.count > 1 || fbr->at.succs[0].count != cont->params.count)
                break;
            if (cont->preds.count != 2) break;

            /* All instructions in cur (except term) and fst (except term) must be safe to clone. */
            bool safe = true;
            for (IrInst *it = cur->first; it && it != cur->last; it = it->next) {
                if (!inst_safe_to_clone(it)) { safe = false; break; }
                /* Only allow alloc_stack / function_ref if never referenced by live ops in cur/fst
                 * (dealloc_stack / debug_value / fix_lifetime are safe to skip). */
                if ((it->op == IR_ALLOC_STACK_OP || it->op == IR_FUNCTION_REF_OP) &&
                    it->result_count == 1) {
                    for (IrInst *u = it->next; u && u != cur->last; u = u->next) {
                        if (u->op == IR_DEALLOC_STACK_OP || u->op == IR_DEBUG_VALUE_OP ||
                            u->op == IR_FIX_LIFETIME_OP) {
                            continue;
                        }
                        for (uint32_t ok = 0; ok < u->operand_count; ok++)
                            if (u->operands[ok] == it->results[0]) safe = false;
                    }
                    for (IrInst *u = fst->first; u && u != fst->last && safe; u = u->next) {
                        if (u->op == IR_DEALLOC_STACK_OP || u->op == IR_DEBUG_VALUE_OP ||
                            u->op == IR_FIX_LIFETIME_OP) {
                            continue;
                        }
                        for (uint32_t ok = 0; ok < u->operand_count; ok++)
                            if (u->operands[ok] == it->results[0]) safe = false;
                    }
                }
            }
            for (IrInst *it = fst->first; it && it != fst->last && safe; it = it->next) {
                if (!inst_safe_to_clone(it)) { safe = false; break; }
                if (it->op == IR_ALLOC_STACK_OP || it->op == IR_DEALLOC_STACK_OP ||
                    it->op == IR_FUNCTION_REF_OP) {
                    safe = false; break;
                }
            }
            if (!safe) break;

            segs[nseg++] = (ChainSeg){
                .bb = cur, .fast_bb = fst, .cont_bb = cont,
                .base_rp = brp, .cnt = cnt, .idx = idx,
                .idx_key = canon_idx_key(idx), .elem_ad = ead,
            };
            cur = cont;
        }
        if (nseg < 2) continue;

        /* Collect unique (base_rp, cnt, idx_key) checks. All must dominate start_bb so
         * the single combined guard can sit right before start_bb. */
        UniqCheck checks[8];
        uint32_t nchk = 0;
        bool all_dom = true;
        for (uint32_t s = 0; s < nseg; s++) {
            IrBlock *bdb = value_def_block(segs[s].base_rp);
            IrBlock *cdb = value_def_block(segs[s].cnt);
            IrBlock *idb = value_def_block(segs[s].idx_key);
            if (!bdb || bdb == start_bb || !ir_dominates(dom, bdb, start_bb) ||
                !cdb || cdb == start_bb || !ir_dominates(dom, cdb, start_bb)) {
                all_dom = false;
                break;
            }
            bool idx_ok = (idb && idb != start_bb && ir_dominates(dom, idb, start_bb));
            if (!idx_ok && idb == start_bb && segs[s].idx_key->def &&
                segs[s].idx_key->def->op == IR_LOAD_OP &&
                (segs[s].idx_key->def->at.flags & IR_F_TRIVIAL) &&
                segs[s].idx_key->def->operand_count == 1) {
                IrValue *sl = strip_addr_root(segs[s].idx_key->def->operands[0]);
                IrBlock *sdb = value_def_block(sl);
                if (is_local_alloc(sl) && sdb && sdb != start_bb &&
                    ir_dominates(dom, sdb, start_bb)) {
                    bool clob = false;
                    for (IrInst *it = start_bb->first; it && it != segs[s].idx_key->def; it = it->next) {
                        if (it->op == IR_STORE_OP && it->operand_count == 2 &&
                            strip_addr_root(it->operands[1]) == sl) {
                            clob = true; break;
                        }
                    }
                    if (!clob) idx_ok = true;
                }
            }
            if (!idx_ok) {
                all_dom = false;
                break;
            }
            bool found = false;
            for (uint32_t k = 0; k < nchk; k++) {
                if (checks[k].base_rp == segs[s].base_rp &&
                    checks[k].cnt == segs[s].cnt &&
                    checks[k].idx_key == segs[s].idx_key) {
                    found = true;
                    break;
                }
            }
            if (!found) {
                if (nchk >= 8) { all_dom = false; break; }
                checks[nchk++] = (UniqCheck){
                    .base_rp = segs[s].base_rp, .cnt = segs[s].cnt,
                    .idx = segs[s].idx, .idx_key = segs[s].idx_key,
                };
            }
        }
        if (!all_dom || !nchk) continue;

        /* Also verify no value produced inside the chain is defined by a seg != end
         * and used after end_bb unless it is an input to later segs (allowed via vmap). */
        IrBlock *end_bb = segs[nseg - 1].cont_bb;
        PtrSet in_chain = {0};
        for (uint32_t s = 0; s < nseg; s++) {
            ptrset_add(arena, &in_chain, segs[s].bb);
            ptrset_add(arena, &in_chain, segs[s].fast_bb);
            if (s + 1 < nseg) ptrset_add(arena, &in_chain, segs[s].cont_bb);
            /* BFS each segment's fallback subgraph starting at trap_bb, stopping at cont_bb. */
            IrInst *cbr = segs[s].bb->last;
            if (cbr && cbr->op == IR_COND_BR_OP && cbr->at.succ_count == 2 && cbr->at.succs[0].block) {
                IrBlock *q[16];
                uint32_t qh = 0, qt = 0;
                q[qt++] = cbr->at.succs[0].block;
                ptrset_add(arena, &in_chain, cbr->at.succs[0].block);
                while (qh < qt) {
                    IrBlock *fb = q[qh++];
                    if (!fb->last || !fb->last->at.succs) continue;
                    for (uint32_t ts = 0; ts < fb->last->at.succ_count; ts++) {
                        IrBlock *sb = fb->last->at.succs[ts].block;
                        if (!sb || sb == segs[s].cont_bb || sb == end_bb || ptrset_has(&in_chain, sb))
                            continue;
                        if (qt < 16) {
                            ptrset_add(arena, &in_chain, sb);
                            q[qt++] = sb;
                        }
                    }
                }
            }
        }
        /* If end_bb begins with an end_borrow (or end_access) whose operand was defined
         * inside in_chain and is only used inside in_chain + that end_borrow, we can push
         * that end_borrow into the last segment's fast_bb and slow_bb so nothing escapes. */
        PtrSet sink_ends = {0};
        for (IrInst *it = end_bb->first; it; it = it->next) {
            if (it->op != IR_END_BORROW_OP && it->op != IR_END_ACCESS_OP &&
                it->op != IR_DEALLOC_STACK_OP) {
                break;
            }
            if (it->operand_count != 1) break;
            IrBlock *db = value_def_block(it->operands[0]);
            if (db && ptrset_has(&in_chain, db)) {
                ptrset_add(arena, &sink_ends, it);
            }
        }
        /* Collect trivial non-address live-out values defined inside in_chain and used
         * outside in_chain (only valid when every external use is dominated by end_bb
         * and the value is defined on a dominating path to end_bb). */
        PtrSet live_out = {0};
        bool escapes = false;
        for (uint32_t b2 = 0; b2 < f->blocks.count && !escapes; b2++) {
            IrBlock *ob = f->blocks.items[b2];
            if (ptrset_has(&in_chain, ob) || (ob != f->blocks.items[0] && ob->preds.count == 0)) continue;
            for (IrInst *it = ob->first; it && !escapes; it = it->next) {
                if (ob == end_bb && ptrset_has(&sink_ends, it)) continue;
                for (uint32_t k = 0; k < it->operand_count; k++) {
                    IrValue *ov = it->operands[k];
                    IrBlock *db = value_def_block(ov);
                    if (!db || !ptrset_has(&in_chain, db)) continue;
                    if (!ov || ov->is_addr || ov->own != IR_NONE ||
                        !ir_dominates(dom, end_bb, ob) ||
                        !ir_dominates(dom, db, end_bb) ||
                        live_out.items.count >= 16) {
                        escapes = true;
                        break;
                    }
                    ptrset_add(arena, &live_out, ov);
                }
            }
        }
        if (escapes) continue;
        /* Only allow live-out forwarding when end_bb has 0 or 1 existing param. */
        if (live_out.items.count && end_bb->params.count > 1) continue;

        /* Sink those end_borrows/end_accesses right before segs[nseg-1].fast_bb/slow_bb terminators. */
            if (sink_ends.items.count) {
                ChainSeg *last_sg = &segs[nseg - 1];
                IrBlock *last_slow = NULL;
                for (uint32_t pi = 0; pi < end_bb->preds.count; pi++) {
                    IrBlock *pr = end_bb->preds.items[pi];
                    if (pr && pr != last_sg->fast_bb && pr->last && pr->last->op == IR_BR_OP) {
                        last_slow = pr;
                        break;
                    }
                }
                if (!last_slow || !last_slow->last || !last_sg->fast_bb->last) continue;
                for (uint32_t ei = 0; ei < sink_ends.items.count; ei++) {
                    IrInst *einst = (IrInst *)(uintptr_t)sink_ends.items.items[ei];
                    IrValue *eop = einst->operands[0];
                    unlink_inst(einst);
                    IrInst *fterm = last_sg->fast_bb->last;
                    einst->block = last_sg->fast_bb;
                    einst->prev = fterm->prev;
                    einst->next = fterm;
                    if (fterm->prev) fterm->prev->next = einst;
                    else last_sg->fast_bb->first = einst;
                    fterm->prev = einst;
                    ir_insert_before(last_slow->last, einst->op, &eop, 1, &einst->at, NULL, 0);
                }
            }

        /* Build check_bb (single deduplicated in-bounds guard) + fast_body (1 straight-line block). */
        SrcLoc loc = start_bb->first ? start_bb->first->loc : one_no_loc();
        IrB b = {.m = m, .f = f, .block = NULL, .loc = loc, .implicit = true};
        IrBlock *check_bb = irb_block(&b);
        IrBlock *fast_body = irb_block(&b);

        /* Redirect all incoming edges to start_bb to check_bb (preserving block args if any). */
        bool redir_ok = false;
        for (uint32_t b2 = 0; b2 < f->blocks.count; b2++) {
            IrBlock *pb = f->blocks.items[b2];
            if (pb == check_bb || pb == fast_body) continue;
            IrInst *term = pb->last;
            if (!term || !term->at.succs) continue;
            for (uint32_t sc = 0; sc < term->at.succ_count; sc++) {
                if (term->at.succs[sc].block == start_bb) {
                    term->at.succs[sc].block = check_bb;
                    redir_ok = true;
                }
            }
        }
        if (!redir_ok) continue;

        /* Emit deduplicated in-bounds checks in check_bb. */
        irb_at(&b, check_bb);
        IrValue *all_ok = NULL;
        const Ty *i64_ty = ty_builtin(m->cx, "Int64");
        IrValue *reloaded_key[8] = {0};
        for (uint32_t k = 0; k < nchk; k++) {
            IrValue *idx_w = checks[k].idx;
            IrValue *ik = checks[k].idx_key;
            if (value_def_block(ik) == start_bb && ik->def &&
                ik->def->op == IR_LOAD_OP && ik->def->operand_count == 1) {
                IrValue *sl = strip_addr_root(ik->def->operands[0]);
                IrValue *lv = irb_load(&b, sl, IR_F_TRIVIAL);
                reloaded_key[k] = lv;
                ik = lv;
                idx_w = lv;
            }
            if (value_def_block(idx_w) != NULL &&
                (value_def_block(idx_w) == start_bb ||
                 !ir_dominates(dom, value_def_block(idx_w), start_bb))) {
                /* Unwrap to idx_key's single Int._value field inside check_bb. */
                const Dcl *fld = NULL;
                if (ik->ty == i64_ty) idx_w = ik;
                else if (find_single_field(m->cx, ik->ty, &fld))
                    idx_w = irb_field(&b, ik, fld);
                else { all_dom = false; break; }
            }
            checks[k].idx = idx_w;
            IrValue *oob = emit_bi(&b, "cmp_uge_Int64", i1_ty,
                                   (IrValue *const[]){idx_w, checks[k].cnt}, 2);
            IrValue *one_lit = irb_int(&b, i1_ty, 1);
            IrValue *ok = emit_bi(&b, "xor_Int1", i1_ty, (IrValue *const[]){oob, one_lit}, 2);
            all_ok = all_ok ? emit_bi(&b, "and_Int1", i1_ty, (IrValue *const[]){all_ok, ok}, 2) : ok;
        }
        if (!all_dom || !all_ok) {
            /* Undo redirect if anything unexpected failed. */
            for (uint32_t b2 = 0; b2 < f->blocks.count; b2++) {
                IrInst *term = f->blocks.items[b2]->last;
                if (!term || !term->at.succs) continue;
                for (uint32_t sc = 0; sc < term->at.succ_count; sc++)
                    if (term->at.succs[sc].block == check_bb) term->at.succs[sc].block = start_bb;
            }
            continue;
        }
        irb_cond_br(&b, all_ok, fast_body, start_bb);

        /* Build straight-line fast_body: compute each unique element address once. */
        irb_at(&b, fast_body);
        uint32_t vc = f->value_count;
        IrValue **vmap = ONE_NEW_N(arena, IrValue *, vc ? vc : 1);
        for (uint32_t k = 0; k < nchk; k++) {
            if (reloaded_key[k] && checks[k].idx_key->id < vc) {
                vmap[checks[k].idx_key->id] = reloaded_key[k];
            }
            if (reloaded_key[k] && checks[k].idx->id < vc) {
                for (uint32_t s = 0; s < nseg; s++) {
                    if (segs[s].idx_key == checks[k].idx_key && segs[s].idx->id < vc) {
                        vmap[segs[s].idx->id] = checks[k].idx;
                    }
                }
            }
        }
        for (uint32_t k = 0; k < nchk; k++) {
            /* Use the element type from the first matching segment. */
            const Ty *elem_ty = NULL;
            for (uint32_t s = 0; s < nseg; s++) {
                if (segs[s].base_rp == checks[k].base_rp &&
                    segs[s].cnt == checks[k].cnt &&
                    segs[s].idx_key == checks[k].idx_key) {
                    elem_ty = segs[s].elem_ad->ty;
                    break;
                }
            }
            IrValue *ba = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, checks[k].base_rp, elem_ty);
            checks[k].fast_elem = irb_inst(&b, IR_INDEX_ADDR_OP,
                                           (IrValue *const[]){ba, checks[k].idx}, 2,
                                           NULL, NULL, 0)->results[0];
        }

        bool clone_ok = true;
        IrValue *final_arg = NULL;
        ONE_VEC(IrValue *) open_borrows = {0};
        for (uint32_t s = 0; s < nseg && clone_ok; s++) {
            ChainSeg *sg = &segs[s];
            IrValue *cached_elem = NULL;
            for (uint32_t k = 0; k < nchk; k++) {
                if (checks[k].base_rp == sg->base_rp &&
                    checks[k].cnt == sg->cnt &&
                    checks[k].idx_key == sg->idx_key) {
                    cached_elem = checks[k].fast_elem;
                    break;
                }
            }
            /* Map sg->elem_ad directly to the single hoisted/cached element address! */
            if (sg->elem_ad->id < vc) vmap[sg->elem_ad->id] = cached_elem;

            /* Clone sg->bb instructions (skip cmp_uge; dead header ops swept below). */
            for (IrInst *it = sg->bb->first; it && it != sg->bb->last; it = it->next) {
                if (it->op == IR_BUILTIN_OP && is_bi(it, "cmp_uge_Int64")) continue;
                if (!clone_seg_inst(&b, it, vmap, vc, vmap)) { clone_ok = false; break; }
                if (it->op == IR_LOAD_BORROW_OP && it->result_count == 1 &&
                    it->results[0]->id < vc && vmap[it->results[0]->id]) {
                    *ONE_PUSH(arena, &open_borrows) = vmap[it->results[0]->id];
                }
            }
            /* Clone sg->fast_bb instructions (skip pointer_to_address/index_addr for sg->elem_ad). */
            for (IrInst *it = sg->fast_bb->first; it && it != sg->fast_bb->last && clone_ok; it = it->next) {
                if (it->result_count == 1 && it->results[0] == sg->elem_ad) continue;
                if (it->op == IR_POINTER_TO_ADDRESS_OP && it->result_count == 1 &&
                    it->operands[0] == sg->base_rp) {
                    continue;
                }
                if (!clone_seg_inst(&b, it, vmap, vc, vmap)) { clone_ok = false; break; }
            }
            /* Map sg->cont_bb's single param directly to fast_bb's outgoing arg (zero block param!). */
            if (sg->cont_bb->params.count == 1) {
                IrValue *raw_arg = sg->fast_bb->last->operands[sg->fast_bb->last->at.succs[0].first];
                IrValue *mapped_arg = (raw_arg && raw_arg->id < vc && vmap[raw_arg->id])
                                          ? vmap[raw_arg->id] : raw_arg;
                if (s + 1 < nseg) {
                    if (sg->cont_bb->params.items[0]->id < vc)
                        vmap[sg->cont_bb->params.items[0]->id] = mapped_arg;
                } else {
                    final_arg = mapped_arg;
                }
            }
        }
        if (!clone_ok) {
            for (uint32_t b2 = 0; b2 < f->blocks.count; b2++) {
                IrInst *term = f->blocks.items[b2]->last;
                if (!term || !term->at.succs) continue;
                for (uint32_t sc = 0; sc < term->at.succ_count; sc++)
                    if (term->at.succs[sc].block == check_bb) term->at.succs[sc].block = start_bb;
            }
            continue;
        }
        for (uint32_t bi2 = 0; bi2 < open_borrows.count; bi2++) {
            irb_inst(&b, IR_END_BORROW_OP, &open_borrows.items[bi2], 1, NULL, NULL, 0);
        }
        if (live_out.items.count) {
            ChainSeg *last_sg = &segs[nseg - 1];
            IrBlock *last_slow = NULL;
            for (uint32_t pi = 0; pi < end_bb->preds.count; pi++) {
                IrBlock *pr = end_bb->preds.items[pi];
                if (pr && pr != last_sg->fast_bb && pr != fast_body &&
                    pr->last && pr->last->op == IR_BR_OP) {
                    last_slow = pr;
                    break;
                }
            }
            if (!last_slow || !last_slow->last || last_slow->last->op != IR_BR_OP ||
                !last_sg->fast_bb->last || last_sg->fast_bb->last->op != IR_BR_OP) {
                for (uint32_t b2 = 0; b2 < f->blocks.count; b2++) {
                    IrInst *term = f->blocks.items[b2]->last;
                    if (!term || !term->at.succs) continue;
                    for (uint32_t sc = 0; sc < term->at.succ_count; sc++)
                        if (term->at.succs[sc].block == check_bb) term->at.succs[sc].block = start_bb;
                }
                continue;
            }
            uint32_t nlo = live_out.items.count;
            uint32_t nbase = end_bb->params.count;
            if (nbase + nlo > 16) continue;
            IrValue *fast_args[16], *orig_f_args[16], *orig_s_args[16], *orig_lo[16], *new_params[16];
            for (uint32_t bi2 = 0; bi2 < nbase; bi2++) {
                orig_f_args[bi2] = last_sg->fast_bb->last->operands[last_sg->fast_bb->last->at.succs[0].first + bi2];
                orig_s_args[bi2] = last_slow->last->operands[last_slow->last->at.succs[0].first + bi2];
                fast_args[bi2] = (bi2 == 0 && final_arg) ? final_arg : orig_f_args[bi2];
            }
            for (uint32_t li = 0; li < nlo; li++) {
                IrValue *ov = (IrValue *)(uintptr_t)live_out.items.items[li];
                IrValue *fv = (ov->id < vc && vmap[ov->id]) ? vmap[ov->id] : ov;
                fast_args[nbase + li] = fv;
                orig_f_args[nbase + li] = ov;
                orig_s_args[nbase + li] = ov;
                orig_lo[li] = ov;
                new_params[li] = irb_param(&b, end_bb, ov->ty, false, IR_NONE);
            }
            /* Replace external uses of each live-out value with its new end_bb param. */
            for (uint32_t b2 = 0; b2 < f->blocks.count; b2++) {
                IrBlock *ob = f->blocks.items[b2];
                if (ptrset_has(&in_chain, ob) || ob == fast_body || ob == check_bb ||
                    (ob != f->blocks.items[0] && ob->preds.count == 0)) continue;
                for (IrInst *it = ob->first; it; it = it->next) {
                    for (uint32_t k = 0; k < it->operand_count; k++) {
                        for (uint32_t li = 0; li < nlo; li++) {
                            if (it->operands[k] == orig_lo[li]) {
                                it->operands[k] = new_params[li];
                                if (orig_lo[li]->uses) orig_lo[li]->uses--;
                                new_params[li]->uses++;
                            }
                        }
                    }
                }
            }
            irb_at(&b, fast_body);
            irb_br(&b, end_bb, fast_args, nbase + nlo);

            SrcLoc fl = last_sg->fast_bb->last->loc;
            detach_inst(last_sg->fast_bb->last);
            IrB fbb = {.m = m, .f = f, .block = last_sg->fast_bb, .loc = fl, .implicit = true};
            irb_br(&fbb, end_bb, orig_f_args, nbase + nlo);

            SrcLoc sl = last_slow->last->loc;
            detach_inst(last_slow->last);
            IrB sbb = {.m = m, .f = f, .block = last_slow, .loc = sl, .implicit = true};
            irb_br(&sbb, end_bb, orig_s_args, nbase + nlo);
        } else if (end_bb->params.count == 1 && final_arg) {
            irb_br(&b, end_bb, &final_arg, 1);
        } else {
            irb_br(&b, end_bb, NULL, 0);
        }

        /* Sweep any dead header loads copied into fast_body. */
        sweep_dead_header_ops(fast_body);
        ir_preds(f);
        return true;
    }
    return false;
}

/* =========================================================================
 * Sub-pass E: hoist invariant bounds checks out of canonical inner loops
 * (`hdr -> check_bb -> body_bb -> latch_bb -> hdr`) and scalar-replace
 * read-only / read-modify-write fields of a loop-invariant array element
 * when all other stores in the loop are provably non-aliasing (`j > i`).
 * ========================================================================= */

typedef struct InnerChk {
    IrValue *idx;
    IrValue *cnt;
    bool is_iv;
} InnerChk;

typedef struct PromotedField {
    const Dcl *field;
    const Ty *ty;
    const Ty *raw_ty;
    const Dcl *raw_fld;
    bool is_written;
    IrValue *init_val;
    IrValue *slot;
    IrValue *cur_val;
} PromotedField;

static bool collect_and_checks(IrValue *v, InnerChk *out, uint32_t *count, uint32_t max_n) {
    if (!v || !v->def) return false;
    if (is_bi(v->def, "and_Int1") && v->def->operand_count == 2) {
        return collect_and_checks(v->def->operands[0], out, count, max_n) &&
               collect_and_checks(v->def->operands[1], out, count, max_n);
    }
    if (is_bi(v->def, "xor_Int1") && v->def->operand_count == 2) {
        int64_t one = 0;
        IrValue *cmp = NULL;
        if (is_int_lit(v->def->operands[1], &one) && (one & 1)) cmp = v->def->operands[0];
        else if (is_int_lit(v->def->operands[0], &one) && (one & 1)) cmp = v->def->operands[1];
        if (cmp && cmp->def && is_bi(cmp->def, "cmp_uge_Int64") && cmp->def->operand_count == 2) {
            if (*count >= max_n) return false;
            out[*count].idx = cmp->def->operands[0];
            out[*count].cnt = cmp->def->operands[1];
            out[*count].is_iv = false;
            (*count)++;
            return true;
        }
    }
    return false;
}

static bool inst_has_no_call_or_trap(const IrInst *it) {
    if (ir_may_call(it) || ir_may_suspend(it) || ir_may_yield(it)) return false;
    switch (it->op) {
    case IR_BEGIN_ACCESS_OP: case IR_END_ACCESS_OP:
    case IR_BEGIN_BORROW_OP: case IR_END_BORROW_OP:
    case IR_COPY_VALUE_OP: case IR_MOVE_VALUE_OP:
    case IR_UNCHECKED_OWNERSHIP_OP: case IR_DEBUG_VALUE_OP:
    case IR_FIX_LIFETIME_OP: case IR_STRUCT_ELEMENT_ADDR_OP:
    case IR_STRUCT_EXTRACT_OP: case IR_TUPLE_EXTRACT_OP:
    case IR_STRUCT_OP: case IR_TUPLE_OP:
    case IR_POINTER_TO_ADDRESS_OP: case IR_INDEX_ADDR_OP:
    case IR_INDEX_RAW_POINTER_OP: case IR_BUILTIN_OP:
    case IR_INTEGER_LITERAL_OP: case IR_FLOAT_LITERAL_OP:
    case IR_LOAD_OP: case IR_STORE_OP:
        return true;
    default:
        return false;
    }
}

static bool is_loop_invariant_or_slot_load(const NatLoop *nl, uint32_t bcap,
                                           const IrDom *dom, const IrBlock *hdr,
                                           IrValue *v, const IrValue *j_slot) {
    IrBlock *db = value_def_block(v);
    if (!db) return true;
    if (!is_in_loop(nl->in_loop, bcap, db) && ir_dominates(dom, db, hdr)) return true;
    if (v->def && (v->def->op == IR_STRUCT_EXTRACT_OP || v->def->op == IR_COPY_VALUE_OP ||
                   v->def->op == IR_MOVE_VALUE_OP) && v->def->operand_count == 1) {
        return is_loop_invariant_or_slot_load(nl, bcap, dom, hdr, v->def->operands[0], j_slot);
    }
    if (v->def && v->def->op == IR_LOAD_OP && v->def->operand_count == 1 &&
        (v->def->at.flags & IR_F_TRIVIAL)) {
        IrValue *sl = strip_addr_root(v->def->operands[0]);
        if (is_local_alloc(sl) && sl != j_slot &&
            !is_in_loop(nl->in_loop, bcap, value_def_block(sl)) &&
            ir_dominates(dom, value_def_block(sl), hdr)) {
            for (uint32_t bi = 0; bi < nl->block_count; bi++) {
                for (const IrInst *it = nl->blocks[bi]->first; it; it = it->next) {
                    if (it->op == IR_STORE_OP && it->operand_count == 2 &&
                        strip_addr_root(it->operands[1]) == sl) {
                        return false;
                    }
                }
            }
            return true;
        }
    }
    return false;
}

static IrValue *emit_in_block_val(IrB *b, const NatLoop *nl, uint32_t bcap,
                                  const IrDom *dom, const IrBlock *hdr, IrValue *v) {
    IrBlock *db = value_def_block(v);
    if (!db || (!is_in_loop(nl->in_loop, bcap, db) && ir_dominates(dom, db, hdr))) return v;
    if (v->def && v->def->op == IR_STRUCT_EXTRACT_OP && v->def->operand_count == 1) {
        IrValue *inner = emit_in_block_val(b, nl, bcap, dom, hdr, v->def->operands[0]);
        return inner ? irb_field(b, inner, v->def->at.decl) : NULL;
    }
    if (v->def && v->def->op == IR_LOAD_OP && v->def->operand_count == 1) {
        IrValue *sl = strip_addr_root(v->def->operands[0]);
        return irb_load(b, sl, IR_F_TRIVIAL);
    }
    return NULL;
}

static bool promote_inner_loop_array_elems(IrModule *m, IrFunc *f, Arena *arena) {
    const Ty *i64_ty = ty_builtin(m->cx, "Int64");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    if (!i64_ty || !i1_ty || f->blocks.count < 4 || f->blocks.count + 12 > LFP_MAX_BLOCKS)
        return false;

    ir_preds(f);
    IrDom *dom = ir_dom(f, arena);
    if (!dom) return false;
    uint32_t bcap = f->block_count;

    NatLoop loops[LFP_MAX_LOOPS];
    uint32_t loop_count = collect_loops(f, arena, dom, loops, LFP_MAX_LOOPS);
    if (!loop_count) return false;

    bool any_changed = false;
    for (uint32_t li = 0; li < loop_count; li++) {
        if (f->blocks.count + 12 > LFP_MAX_BLOCKS) break;
        NatLoop *nl = &loops[li];
        IrBlock *hdr = nl->header;
        if (hdr->params.count || hdr->preds.count != 2) continue;
        if (!hdr->last || hdr->last->op != IR_COND_BR_OP || hdr->last->at.succ_count != 2)
            continue;

        IrBlock *pre_bb = NULL, *latch_bb = NULL;
        for (uint32_t p = 0; p < hdr->preds.count; p++) {
            IrBlock *pb = hdr->preds.items[p];
            if (is_in_loop(nl->in_loop, bcap, pb)) latch_bb = pb;
            else pre_bb = pb;
        }
        if (!pre_bb || !latch_bb || !pre_bb->last || !is_safe_edge_op(pre_bb->last->op)) continue;
        if (!latch_bb->last || latch_bb->last->op != IR_BR_OP ||
            latch_bb->last->at.succ_count != 1 || latch_bb->last->at.succs[0].block != hdr) {
            continue;
        }

        IrBlock *check_bb = hdr->last->at.succs[0].block;
        IrBlock *exit_bb = hdr->last->at.succs[1].block;
        if (!is_in_loop(nl->in_loop, bcap, check_bb) || is_in_loop(nl->in_loop, bcap, exit_bb))
            continue;
        if (check_bb->params.count || check_bb->preds.count != 1 || exit_bb->params.count)
            continue;
        if (!check_bb->last || check_bb->last->op != IR_COND_BR_OP ||
            check_bb->last->at.succ_count != 2) {
            continue;
        }

        /* Skip if already preceded by our fast_pre guard. */
        if (pre_bb->last->op == IR_COND_BR_OP && pre_bb->last->at.succ_count == 2 &&
            pre_bb->last->at.succs[1].block == hdr && pre_bb->preds.count == 1) {
            IrBlock *pp = pre_bb->preds.items[0];
            if (pp && pp->last && pp->last->op == IR_COND_BR_OP &&
                pp->last->at.succ_count == 2 && pp->last->at.succs[0].block == exit_bb) {
                continue;
            }
        }

        IrValue *cond = hdr->last->operands[0];
        if (!cond || !cond->def || !is_bi(cond->def, "cmp_slt_Int64") ||
            cond->def->operand_count != 2) {
            continue;
        }
        IrValue *iv_val = cond->def->operands[0];
        IrValue *limit = cond->def->operands[1];
        IrValue *j_slot = slot_of_loaded_int(iv_val);
        if (!j_slot || !limit || is_in_loop(nl->in_loop, bcap, value_def_block(limit))) continue;
        if (!ir_dominates(dom, value_def_block(limit), hdr)) continue;
        if (is_in_loop(nl->in_loop, bcap, value_def_block(j_slot))) continue;
        if (!ir_dominates(dom, value_def_block(j_slot), hdr)) continue;

        InnerChk chks[4];
        uint32_t nchk = 0;
        if (!collect_and_checks(check_bb->last->operands[0], chks, &nchk, 4) || !nchk) continue;

        IrBlock *body_bb = check_bb->last->at.succs[0].block;
        if (!is_in_loop(nl->in_loop, bcap, body_bb) || body_bb->params.count ||
            body_bb->preds.count != 1) {
            continue;
        }
        if (body_bb != latch_bb) {
            if (!body_bb->last || body_bb->last->op != IR_BR_OP ||
                body_bb->last->at.succ_count != 1 || body_bb->last->at.succs[0].block != latch_bb) {
                continue;
            }
        }

        bool safe = true;
        for (const IrInst *it = hdr->first; it && it != hdr->last && safe; it = it->next)
            if (!inst_has_no_call_or_trap(it)) safe = false;
        for (const IrInst *it = check_bb->first; it && it != check_bb->last && safe; it = it->next)
            if (!inst_has_no_call_or_trap(it)) safe = false;
        for (const IrInst *it = body_bb->first; it && it != body_bb->last && safe; it = it->next)
            if (!inst_has_no_call_or_trap(it)) safe = false;
        if (latch_bb != body_bb) {
            for (const IrInst *it = latch_bb->first; it && it != latch_bb->last && safe; it = it->next) {
                switch (it->op) {
                case IR_BEGIN_ACCESS_OP: case IR_END_ACCESS_OP:
                case IR_DEBUG_VALUE_OP: case IR_INTEGER_LITERAL_OP:
                case IR_STRUCT_OP:
                    break;
                case IR_BUILTIN_OP:
                    if (!is_bi(it, "add_Int64")) safe = false;
                    break;
                case IR_STORE_OP:
                    if (it->operand_count != 2 || strip_addr_root(it->operands[1]) != j_slot)
                        safe = false;
                    break;
                default:
                    safe = false;
                    break;
                }
            }
        }
        if (!safe) continue;

        uint32_t j_stores = 0;
        bool j_inc_ok = false;
        IrBlock *j_blocks[3] = {hdr, check_bb, body_bb};
        for (int kb = 0; kb < 3 && safe; kb++) {
            for (const IrInst *it = j_blocks[kb]->first; it; it = it->next) {
                if (it->op == IR_STORE_OP && it->operand_count == 2 &&
                    strip_addr_root(it->operands[1]) == j_slot) {
                    if (j_blocks[kb] != latch_bb) { safe = false; break; }
                    j_stores++;
                }
            }
        }
        for (const IrInst *it = latch_bb->first; it && safe; it = it->next) {
            if (it->op != IR_STORE_OP || it->operand_count != 2 ||
                strip_addr_root(it->operands[1]) != j_slot) {
                continue;
            }
            if (latch_bb != body_bb) j_stores++;
            IrValue *sv = it->operands[0];
            if (sv->def && sv->def->op == IR_STRUCT_OP && sv->def->operand_count == 1)
                sv = sv->def->operands[0];
            if (sv->def && is_bi(sv->def, "add_Int64") && sv->def->operand_count == 2) {
                int64_t one = 0;
                if (sv->def->operands[0] == iv_val && is_int_lit(sv->def->operands[1], &one) && one == 1)
                    j_inc_ok = true;
            }
        }
        if (!safe || j_stores != 1 || !j_inc_ok) continue;

        bool chks_ok = true;
        for (uint32_t k = 0; k < nchk; k++) {
            IrBlock *cdb = value_def_block(chks[k].cnt);
            if (cdb && (is_in_loop(nl->in_loop, bcap, cdb) || !ir_dominates(dom, cdb, hdr))) {
                chks_ok = false; break;
            }
            if (chks[k].idx == iv_val) {
                chks[k].is_iv = true;
            } else if (is_loop_invariant_or_slot_load(nl, bcap, dom, hdr, chks[k].idx, j_slot)) {
                chks[k].is_iv = false;
            } else {
                chks_ok = false; break;
            }
        }
        if (!chks_ok) continue;

        IrValue *promo_elem = NULL;
        IrValue *promo_base = NULL;
        IrValue *promo_idx = NULL;
        PromotedField pfields[16];
        uint32_t npf = 0;
        for (IrInst *it = body_bb->first; it && it != body_bb->last; it = it->next) {
            if (it->op != IR_INDEX_ADDR_OP || it->operand_count != 2 || it->result_count != 1)
                continue;
            IrValue *ba = it->operands[0];
            if (!ba->def || ba->def->op != IR_POINTER_TO_ADDRESS_OP || ba->def->operand_count != 1)
                continue;
            IrValue *brp = ba->def->operands[0];
            IrValue *idx = it->operands[1];
            if (idx == iv_val) continue;
            if (is_in_loop(nl->in_loop, bcap, value_def_block(brp)) ||
                !ir_dominates(dom, value_def_block(brp), hdr)) {
                continue;
            }
            bool idx_checked = false;
            for (uint32_t k = 0; k < nchk; k++) {
                if (!chks[k].is_iv && chks[k].idx == idx) { idx_checked = true; break; }
            }
            if (!idx_checked) continue;

            bool elem_ok = true;
            uint32_t local_npf = 0;
            PromotedField local_pf[16];
            for (IrInst *u = body_bb->first; u && u != body_bb->last && elem_ok; u = u->next) {
                if (u->op == IR_STRUCT_ELEMENT_ADDR_OP && u->operand_count == 1 &&
                    u->operands[0] == it->results[0] && u->result_count == 1 && u->at.decl) {
                    bool is_w = false;
                    IrValue *fa = u->results[0];
                    for (IrInst *fu = body_bb->first; fu && fu != body_bb->last && elem_ok; fu = fu->next) {
                        for (uint32_t ok = 0; ok < fu->operand_count; ok++) {
                            if (fu->operands[ok] != fa) continue;
                            if (fu->op == IR_LOAD_OP && ok == 0 && (fu->at.flags & IR_F_TRIVIAL))
                                continue;
                            if (fu->op == IR_STORE_OP && ok == 1 && (fu->at.flags & IR_F_TRIVIAL)) {
                                is_w = true; continue;
                            }
                            elem_ok = false; break;
                        }
                    }
                    if (!elem_ok) break;
                    bool found = false;
                    for (uint32_t fi = 0; fi < local_npf; fi++) {
                        if (local_pf[fi].field == u->at.decl) {
                            if (is_w) local_pf[fi].is_written = true;
                            found = true; break;
                        }
                    }
                    if (!found) {
                        if (local_npf >= 16) { elem_ok = false; break; }
                        const char *fp_name = NULL;
                        const Dcl *fp_fld = NULL;
                        const Ty *raw_ty = NULL;
                        if (is_fp_struct_ty(m->cx, fa->ty, &fp_name, &fp_fld))
                            raw_ty = ty_builtin(m->cx, fp_name);
                        local_pf[local_npf++] = (PromotedField){
                            .field = u->at.decl, .ty = fa->ty,
                            .raw_ty = raw_ty, .raw_fld = raw_ty ? fp_fld : NULL,
                            .is_written = is_w,
                        };
                    }
                    continue;
                }
                for (uint32_t ok = 0; ok < u->operand_count; ok++) {
                    if (u->operands[ok] == it->results[0]) { elem_ok = false; break; }
                }
            }
            if (!elem_ok || !local_npf) continue;

            bool alias_ok = true;
            for (const IrInst *u = body_bb->first; u && u != body_bb->last && alias_ok; u = u->next) {
                if (u->op != IR_STORE_OP || u->operand_count != 2) continue;
                IrValue *dst = u->operands[1];
                if (dst->def && dst->def->op == IR_STRUCT_ELEMENT_ADDR_OP &&
                    dst->def->operand_count == 1) {
                    dst = dst->def->operands[0];
                }
                if (dst == it->results[0]) continue;
                if (is_local_alloc(strip_addr_root(dst))) continue;
                if (dst->def && dst->def->op == IR_INDEX_ADDR_OP &&
                    dst->def->operand_count == 2 &&
                    dst->def->operands[0]->def &&
                    dst->def->operands[0]->def->op == IR_POINTER_TO_ADDRESS_OP &&
                    dst->def->operands[0]->def->operand_count == 1 &&
                    dst->def->operands[0]->def->operands[0] == brp &&
                    dst->def->operands[1] == iv_val) {
                    continue;
                }
                alias_ok = false;
            }
            if (!alias_ok) continue;

            promo_elem = it->results[0];
            promo_base = brp;
            promo_idx = idx;
            npf = local_npf;
            memcpy(pfields, local_pf, npf * sizeof(PromotedField));
            break;
        }

        bool escapes = false;
        for (uint32_t b2 = 0; b2 < f->blocks.count && !escapes; b2++) {
            IrBlock *ob = f->blocks.items[b2];
            if (is_in_loop(nl->in_loop, bcap, ob)) continue;
            for (const IrInst *it = ob->first; it && !escapes; it = it->next) {
                for (uint32_t ok = 0; ok < it->operand_count; ok++) {
                    IrBlock *db = value_def_block(it->operands[ok]);
                    if (db && (db == check_bb || db == body_bb || (latch_bb != body_bb && db == latch_bb))) {
                        escapes = true; break;
                    }
                }
            }
        }
        if (escapes) continue;

        SrcLoc loc = hdr->first ? hdr->first->loc : one_no_loc();
        IrB b = {.m = m, .f = f, .block = NULL, .loc = loc, .implicit = true};
        IrBlock *fast_pre = irb_block(&b);
        IrBlock *fast_guard = irb_block(&b);
        IrBlock *fast_entry = irb_block(&b);
        IrBlock *fast_loop = irb_block(&b);
        IrBlock *fast_exit = irb_block(&b);

        IrInst *pterm = pre_bb->last;
        for (uint32_t s = 0; s < pterm->at.succ_count; s++) {
            if (pterm->at.succs[s].block == hdr) pterm->at.succs[s].block = fast_pre;
        }

        irb_at(&b, fast_pre);
        IrValue *j_init_s = irb_load(&b, j_slot, IR_F_TRIVIAL);
        IrValue *j_init = irb_field(&b, j_init_s, iv_val->def->at.decl);
        IrValue *empty_loop = emit_bi(&b, "cmp_sge_Int64", i1_ty,
                                      (IrValue *const[]){j_init, limit}, 2);
        irb_cond_br(&b, empty_loop, exit_bb, fast_guard);

        irb_at(&b, fast_guard);
        IrValue *zero = irb_int(&b, i64_ty, 0);
        IrValue *one_b = irb_int(&b, i1_ty, 1);
        IrValue *g_ok = emit_bi(&b, "cmp_sge_Int64", i1_ty, (IrValue *const[]){j_init, zero}, 2);
        IrValue *lim_nn = emit_bi(&b, "cmp_sge_Int64", i1_ty, (IrValue *const[]){limit, zero}, 2);
        g_ok = emit_bi(&b, "and_Int1", i1_ty, (IrValue *const[]){g_ok, lim_nn}, 2);
        bool guard_ok = true;
        IrValue *reloaded_promo_idx = NULL;
        for (uint32_t k = 0; k < nchk; k++) {
            if (chks[k].is_iv) {
                IrValue *lim_le = emit_bi(&b, "cmp_ule_Int64", i1_ty,
                                          (IrValue *const[]){limit, chks[k].cnt}, 2);
                g_ok = emit_bi(&b, "and_Int1", i1_ty, (IrValue *const[]){g_ok, lim_le}, 2);
            } else {
                IrValue *iv_k = emit_in_block_val(&b, nl, bcap, dom, hdr, chks[k].idx);
                if (!iv_k) { guard_ok = false; break; }
                if (promo_elem && chks[k].idx == promo_idx) reloaded_promo_idx = iv_k;
                IrValue *oob_k = emit_bi(&b, "cmp_uge_Int64", i1_ty,
                                         (IrValue *const[]){iv_k, chks[k].cnt}, 2);
                IrValue *ok_k = emit_bi(&b, "xor_Int1", i1_ty, (IrValue *const[]){oob_k, one_b}, 2);
                g_ok = emit_bi(&b, "and_Int1", i1_ty, (IrValue *const[]){g_ok, ok_k}, 2);
            }
        }
        if (promo_elem && reloaded_promo_idx) {
            IrValue *gt_i = emit_bi(&b, "cmp_sgt_Int64", i1_ty,
                                    (IrValue *const[]){j_init, reloaded_promo_idx}, 2);
            g_ok = emit_bi(&b, "and_Int1", i1_ty, (IrValue *const[]){g_ok, gt_i}, 2);
        } else if (promo_elem) {
            guard_ok = false;
        }
        if (!guard_ok) {
            for (uint32_t s = 0; s < pterm->at.succ_count; s++) {
                if (pterm->at.succs[s].block == fast_pre) pterm->at.succs[s].block = hdr;
            }
            continue;
        }
        irb_cond_br(&b, g_ok, fast_entry, hdr);

        irb_at(&b, fast_entry);
        IrValue *entry_elem_i = NULL;
        IrValue *j_param = irb_param(&b, fast_loop, i64_ty, false, IR_NONE);

        if (promo_elem) {
            IrValue *ba_e = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, promo_base, promo_elem->ty);
            entry_elem_i = irb_inst(&b, IR_INDEX_ADDR_OP,
                                    (IrValue *const[]){ba_e, reloaded_promo_idx}, 2,
                                    NULL, NULL, 0)->results[0];
            for (uint32_t fi = 0; fi < npf; fi++) {
                IrValue *fa = irb_field(&b, entry_elem_i, pfields[fi].field);
                IrValue *lv = irb_load(&b, fa, IR_F_TRIVIAL);
                if (pfields[fi].is_written) {
                    const Ty *sty = pfields[fi].ty;
                    IrValue *sl = irb_inst(&b, IR_ALLOC_STACK_OP, NULL, 0,
                                           &(IrAttrs){.ty = sty}, NULL, 0)->results[0];
                    irb_store(&b, lv, sl, IR_F_TRIVIAL);
                    pfields[fi].slot = sl;
                    pfields[fi].init_val = lv;
                    pfields[fi].cur_val = NULL;
                } else {
                    pfields[fi].slot = NULL;
                    pfields[fi].init_val = pfields[fi].raw_ty
                        ? irb_field(&b, lv, pfields[fi].raw_fld) : lv;
                    pfields[fi].cur_val = pfields[fi].init_val;
                }
            }
        }
        irb_br(&b, fast_loop, &j_init, 1);

        irb_at(&b, fast_loop);
        uint32_t vc = f->value_count;
        IrValue **vmap = ONE_NEW_N(arena, IrValue *, vc ? vc : 1);
        if (iv_val->id < vc) vmap[iv_val->id] = j_param;
        if (promo_elem && promo_idx->id < vc) vmap[promo_idx->id] = reloaded_promo_idx;
        for (uint32_t k = 0; k < nchk; k++) {
            if (!chks[k].is_iv && chks[k].idx->id < vc && !vmap[chks[k].idx->id]) {
                IrValue *ev = emit_in_block_val(&b, nl, bcap, dom, hdr, chks[k].idx);
                if (ev) vmap[chks[k].idx->id] = ev;
            }
        }
        bool clone_ok = true;
        for (const IrInst *it = body_bb->first; it && it != body_bb->last && clone_ok; it = it->next) {
            if (promo_elem && it->result_count == 1 && it->results[0] == promo_elem) continue;
            if (promo_elem && it->op == IR_STRUCT_ELEMENT_ADDR_OP &&
                it->operand_count == 1 && it->operands[0] == promo_elem) {
                continue;
            }
            if (promo_elem && it->op == IR_LOAD_OP && it->operand_count == 1 &&
                it->operands[0]->def && it->operands[0]->def->op == IR_STRUCT_ELEMENT_ADDR_OP &&
                it->operands[0]->def->operands[0] == promo_elem) {
                const Dcl *fld = it->operands[0]->def->at.decl;
                for (uint32_t fi = 0; fi < npf; fi++) {
                    if (pfields[fi].field == fld) {
                        IrValue *rv = NULL;
                        if (pfields[fi].is_written) {
                            rv = irb_load(&b, pfields[fi].slot, IR_F_TRIVIAL);
                        } else {
                            rv = pfields[fi].cur_val;
                            if (pfields[fi].raw_ty) rv = irb_struct(&b, pfields[fi].ty, &rv, 1);
                        }
                        if (it->results[0]->id < vc) vmap[it->results[0]->id] = rv;
                        break;
                    }
                }
                continue;
            }
            if (promo_elem && it->op == IR_STORE_OP && it->operand_count == 2 &&
                it->operands[1]->def && it->operands[1]->def->op == IR_STRUCT_ELEMENT_ADDR_OP &&
                it->operands[1]->def->operands[0] == promo_elem) {
                const Dcl *fld = it->operands[1]->def->at.decl;
                IrValue *sv = it->operands[0];
                IrValue *mv = (sv && sv->id < vc && vmap[sv->id]) ? vmap[sv->id] : sv;
                for (uint32_t fi = 0; fi < npf; fi++) {
                    if (pfields[fi].field == fld) {
                        irb_store(&b, mv, pfields[fi].slot, IR_F_TRIVIAL);
                        break;
                    }
                }
                continue;
            }
            if (it->op == IR_STORE_OP && it->operand_count == 2 &&
                strip_addr_root(it->operands[1]) == j_slot) {
                continue;
            }
            if (!clone_seg_inst(&b, it, vmap, vc, vmap)) {
                clone_ok = false; break;
            }
        }
        if (!clone_ok) {
            for (uint32_t s = 0; s < pterm->at.succ_count; s++) {
                if (pterm->at.succs[s].block == fast_pre) pterm->at.succs[s].block = hdr;
            }
            continue;
        }
        IrValue *one_i = irb_int(&b, i64_ty, 1);
        IrValue *j_next = emit_bi(&b, "add_Int64", i64_ty,
                                  (IrValue *const[]){j_param, one_i}, 2);
        IrValue *more = emit_bi(&b, "cmp_slt_Int64", i1_ty,
                                (IrValue *const[]){j_next, limit}, 2);
        IrValue *cops[3] = {more, j_next, j_next};
        IrSucc csuccs[2] = {
            {.block = fast_loop, .first = 1u, .count = 1u},
            {.block = fast_exit, .first = 2u, .count = 1u},
        };
        IrAttrs cat = {.succs = csuccs, .succ_count = 2};
        (void)irb_inst(&b, IR_COND_BR_OP, cops, 3, &cat, NULL, 0);

        IrValue *j_exit = irb_param(&b, fast_exit, i64_ty, false, IR_NONE);
        irb_at(&b, fast_exit);
        IrValue *j_struct = irb_struct(&b, j_slot->ty, &j_exit, 1);
        irb_store(&b, j_struct, j_slot, IR_F_TRIVIAL);
        if (promo_elem) {
            for (uint32_t fi = 0; fi < npf; fi++) {
                if (!pfields[fi].is_written) continue;
                IrValue *fv = irb_load(&b, pfields[fi].slot, IR_F_TRIVIAL);
                IrValue *fa = irb_field(&b, entry_elem_i, pfields[fi].field);
                irb_store(&b, fv, fa, IR_F_TRIVIAL);
            }
            for (int fi = (int)npf - 1; fi >= 0; fi--) {
                if (!pfields[fi].is_written) continue;
                irb_inst(&b, IR_DEALLOC_STACK_OP, &pfields[fi].slot, 1, NULL, NULL, 0);
            }
        }
        irb_br(&b, exit_bb, NULL, 0);

        ir_preds(f);
        dom = ir_dom(f, arena);
        if (!dom) return true;
        bcap = f->block_count;
        any_changed = true;
    }
    return any_changed;
}

/* A straight-line map has one store, up to three other input streams and
 * two scalar broadcasts. Keep the expression in operand order. The outlined
 * leaf takes (output, trip count, inputs..., scalars...) and has a distinct
 * local symbol for each lane type and postfix expression. Digits name
 * streams (0 reads the output), x and y name scalar parameters. */
enum { MAP_STREAMS = 4, MAP_SCALARS = 2, MAP_OPS = 6, MAP_CHECKS = 12 };

typedef struct MapStream {
    IrValue *base, *bias, *first;
    const Dcl *pointer_field;
} MapStream;

typedef struct MapCheck {
    IrValue *bias, *count;
} MapCheck;

typedef struct MapStorage {
    HoistGroup header;
    IrValue *base, *count;
} MapStorage;

typedef struct MapLoop {
    IrModule *m;
    IrBlock *head, *pre, *path[2 * MAP_STREAMS + 2];
    uint32_t length;
    IrInst *choice, *tail, *unique;
    IrValue *iv, *limit, *start;
    const Dcl *iv_field, *copy_field;
    const Ty *lane;
    IrInst *store;
    MapStorage storage[MAP_STREAMS];
    uint32_t nstorage;
    MapStream streams[MAP_STREAMS];
    IrValue *scalars[MAP_SCALARS];
    MapCheck checks[MAP_CHECKS];
    uint32_t nstreams, nscalars, nchecks, nops, len, shift;
    char kind, expr[2 * MAP_OPS + 2];
    bool fp;
    PtrSet reads, matched, traps;
    Arena *arena;
} MapLoop;

static bool map_outside(const MapLoop *l, const IrValue *v) {
    IrBlock *bb = value_def_block(v);
    if (!bb || bb == l->head) return false;
    for (uint32_t k = 0; k < l->length; ++k)
        if (bb == l->path[k]) return false;
    return true;
}

static bool map_invariant(const MapLoop *l, const IrValue *v) {
    if (!v) return false;
    if (map_outside(l, v)) return true;
    const IrInst *d = v->def;
    return d && (d->op == IR_INTEGER_LITERAL_OP || d->op == IR_FLOAT_LITERAL_OP ||
           (d->op == IR_STRUCT_EXTRACT_OP && d->operand_count == 1 &&
            !d->operands[0]->is_addr && map_outside(l, d->operands[0])));
}

static IrValue *map_hoist(IrB *b, const MapLoop *l, IrValue *v) {
    if (map_outside(l, v)) return v;
    const IrInst *d = v->def;
    return irb_inst(b, d->op, d->operands, d->operand_count, &d->at, NULL, 0)->results[0];
}

static bool map_iv(const MapLoop *l, const IrValue *v) {
    if (v && v == l->iv) return true;
    if (!v || !v->def || v->def->op != IR_STRUCT_EXTRACT_OP || v->ty != l->iv->ty) return false;
    IrValue *box = v->def->operands[0];
    if (l->unique && !box->def && box->block != l->head && !map_outside(l, box) &&
        box->block->preds.count == 1 && box->index == 0) {
        IrInst *br = box->block->preds.items[0]->last;
        if (br->op == IR_BR_OP && br->operand_count == 1) box = br->operands[0];
    }
    if (l->iv_field && v->def->at.decl == l->iv_field && box == l->head->params.items[0]) return true;
    const Dcl *field;
    return box->def && box->def->op == IR_STRUCT_OP && box->def->operand_count == 1 &&
           box->def->operands[0] == l->iv && find_single_field(l->m->cx, box->ty, &field) &&
           field == v->def->at.decl;
}

/* Recognize the value half of checked addition. The range guard proves
 * that neither this sum nor the unit induction step can overflow. */
static IrInst *map_add(IrValue *v) {
    IrInst *i = v->def;
    if (is_bi(i, "add_Int64")) return i;
    if (!i || i->op != IR_TUPLE_EXTRACT_OP || i->at.index != 0) return NULL;
    i = i->operands[0]->def;
    return is_bi(i, "sadd_with_overflow_Int64") ? i : NULL;
}

static bool map_bias(const MapLoop *l, IrInst *add, IrValue **bias) {
    if (!add || add->operand_count < 2) return false;
    IrValue *a = add->operands[0], *b = add->operands[1];
    if (map_iv(l, b)) { IrValue *t = a; a = b; b = t; }
    if (!map_iv(l, a) || !map_invariant(l, b) || !is_builtin_ty(b->ty, "Int64")) return false;
    *bias = b;
    return true;
}

static bool map_index(const MapLoop *l, IrValue *idx, IrValue **bias) {
    *bias = NULL;
    return map_iv(l, idx) || map_bias(l, map_add(idx), bias);
}

static bool map_check(MapLoop *l, IrValue *bias, IrValue *count) {
    if (!count && !bias) return true;
    if (count && bias && !map_check(l, bias, NULL)) return false;
    for (uint32_t k = 0; k < l->nchecks; ++k)
        if (l->checks[k].bias == bias && l->checks[k].count == count) return true;
    if (l->nchecks == MAP_CHECKS) return false;
    l->checks[l->nchecks++] = (MapCheck){bias, count};
    return true;
}

static bool map_prove_trap(MapLoop *l, const IrInst *i) {
    IrInst *c = i->operands[0]->def;
    IrValue *bias;
    if (is_bi(c, "cmp_uge_Int64") && c->operand_count == 2 &&
        map_index(l, c->operands[0], &bias) && map_invariant(l, c->operands[1]))
        return map_check(l, bias, c->operands[1]);
    if (!c || c->op != IR_TUPLE_EXTRACT_OP || c->at.index != 1) return false;
    IrInst *add = c->operands[0]->def;
    return is_bi(add, "sadd_with_overflow_Int64") && map_bias(l, add, &bias) &&
           map_check(l, bias, NULL);
}

static bool map_layout(const MapLoop *l, const Ty *ty) {
    if (ty == l->lane) return true;
    const GenSig *gen = l->head->func->generics;
    const TlInfo *t = tl_info(l->m->cx, ty, gen);
    const Ty *const *parts;
    uint32_t count, offset;
    return t && t->is.known && t->fixed && t->is.trivial && !t->is.address_only &&
           tl_parts(l->m->cx, ty, gen, &parts, &count) && count == 1 && parts[0] == l->lane &&
           tl_field_offset(l->m->cx, ty, NULL, 0, gen, &offset) && offset == 0 &&
           t->size == (1u << l->shift) && t->stride == t->size;
}

/* Keep a single successful uniqueness edge. The store must use this
 * very field, and its checked address must come from the same projection. */
static bool map_unique_edge(MapLoop *l, IrInst *br) {
    IrInst *u = br->operands[0]->def;
    if (l->unique || !u || u->op != IR_IS_UNIQUE_OP || u->operand_count != 1 ||
        u != br->prev || u->results[0]->uses != 1 || br->at.succs[0].block == br->at.succs[1].block)
        return false;
    l->unique = u;
    return true;
}

static bool map_output_storage(MapLoop *l, GuardedSite *site) {
    IrInst *u = l->unique, *load = site->bits_val->def;
    if (!u || u->block->last->at.succs[0].block != site->bb || site->elem_store != l->store ||
        !load || load->op != IR_LOAD_OP || load->block != u->block || !(load->at.flags & IR_F_TRIVIAL))
        return false;
    IrInst *cast = load->operands[0]->def;
    if (!cast || cast->op != IR_POINTER_TO_ADDRESS_OP) return false;
    IrInst *ptr = cast->operands[0]->def;
    if (!ptr || ptr->op != IR_ADDRESS_TO_POINTER_OP || ptr->operands[0] != u->operands[0] ||
        !record_field_chain_addr(u->operands[0], &site->arr_root, site->chain_fields, &site->chain_n) ||
        site->chain_n != 4) return false;
    ptrset_add(l->arena, &l->matched, u);
    return true;
}

/* A directly checked element can share a header with another access to
 * the same field. Keep the exact count, address and checked index together.
 * The caller must prove that nothing on the fast path can replace the field. */
static bool map_storage(MapLoop *l, IrValue **base, IrValue *idx, IrValue *bias, const Ty *elem,
                        bool output) {
    IrInst *rp = (*base)->def;
    if (!rp || rp->op != IR_INDEX_RAW_POINTER_OP) return false;
    IrInst *ptr = rp->operands[0]->def;
    if (!is_bi(ptr, "inttoptr_RawPointer") || ptr->operand_count != 1) return false;
    IrInst *mask = ptr->operands[0]->def;
    if (!is_bi(mask, "and_Int64") || mask->operand_count != 2) return false;
    IrValue *bits = mask->operands[0];
    GuardedSite site = {.bb = rp->block, .bits_val = bits};
    if (!match_fast_bounds_block(site.bb, bits, &site) || site.base_rp != rp || site.idx_w != idx ||
        !(site.count_load->at.flags & IR_F_TRIVIAL)) return false;
    if (output ? !map_output_storage(l, &site) : !borrowed_array_field(&site)) return false;
    IrValue *root = site.arr_root;
    IrFunc *f = l->head->func;
    if (root->def && root->def->op == IR_LOAD_OP && (root->def->at.flags & IR_F_TRIVIAL) &&
        root->def->block == site.bb) {
        ptrset_add(l->arena, &l->reads, root->def);
        root = site.arr_root = strip_addr_root(root->def->operands[0]);
        if (!is_local_alloc(root)) return false;
    }
    if (!map_outside(l, root)) return false;
    if (root->is_addr) {
        if (!initialized_record(root)) return false;
    } else if (root->def ? root->def->op != IR_BEGIN_BORROW_OP : root->block != f->blocks.items[0]) {
        return false;
    }
    const Ty *arr = ty_of_member(l->m->cx, root->ty, site.chain_fields[0], f->generics);
    LfpArrChain chain;
    if (!resolve_lfp_arr_chain(l->m->cx, f->generics, arr, elem, &chain) ||
        arr->as.nominal.arg_count != 1 || site.chain_fields[1] != chain.buffer_field ||
        site.chain_fields[2] != chain.storage_field || site.chain_fields[3] != chain.raw_field)
        return false;
    uint32_t k = 0;
    while (k < l->nstorage && !same_array_path(&l->storage[k].header, &site)) ++k;
    if (k == MAP_STREAMS) return false;
    MapStorage *s = &l->storage[k];
    if (k == l->nstorage) {
        ++l->nstorage;
        s->header.arr_root = root;
        s->header.chain_n = site.chain_n;
        memcpy(s->header.chain_fields, site.chain_fields, sizeof site.chain_fields);
        s->base = *base;
        s->count = site.count_load->results[0];
    }
    if (output) s->header.need_unique = true;
    *base = s->base;
    ptrset_add(l->arena, &l->reads, site.count_load);
    ptrset_add(l->arena, &l->matched, site.oob_fail);
    return map_check(l, bias, s->count);
}

/* Only the checked entry may read the headers. A failed header test gives
 * a zero count, so a nonempty interval always resumes the original loop. */
static void map_headers(MapLoop *l) {
    const Ty *bit = ty_builtin(l->m->cx, "Int1"), *raw = ty_builtin(l->m->cx, "RawPointer");
    for (uint32_t k = 0; k < l->nstorage; ++k) {
        MapStorage *s = &l->storage[k];
        l->pre = emit_array_header(l->m, l->head->func, l->pre, &s->header, l->iv->ty, bit, raw);
        for (uint32_t j = 0; j < l->nstreams; ++j)
            if (l->streams[j].base == s->base) l->streams[j].base = s->header.hoisted_base;
        for (uint32_t j = 0; j < l->nchecks; ++j)
            if (l->checks[j].count == s->count) l->checks[j].count = s->header.hoisted_count;
    }
}

/* The pointer subscript addressors are affine only for their actual
 * element substitution. Check the method identity and both pointer layouts.
 * No other call, even one returning an address, is treated as a projection. */
static bool map_pointer(MapLoop *l, IrInst *raw, const Ty *element, IrValue **base,
                        const Dcl **field, IrValue **idx) {
    if (!raw || raw->op != IR_STRUCT_EXTRACT_OP || raw->operand_count != 1) return false;
    IrInst *call = raw->operands[0]->def;
    if (!call || call->op != IR_APPLY_OP || call->operand_count != 3 || call->result_count != 1 ||
        call->at.flags & IR_F_AWAIT || !call->at.subs || !call->at.subs->sig ||
        call->at.subs->sig->param_count != 1 || !call->at.subs->types ||
        call->at.subs->types[0] != element) return false;
    IrValue *ref = call->operands[0], *arg = call->operands[1], *ptr = call->operands[2];
    if (!callee_is_symbol(ref, "$sSPsRi_zrlEyxSicilu") &&
        !callee_is_symbol(ref, "$sSpsRi_zrlEyxSicilu") &&
        !callee_is_symbol(ref, "$sSpsRi_zrlEyxSiciau")) return false;
    const IrFunc *func = ref->def->at.func;
    bool imported = (func->is_declaration && func->linkage == IR_EXTERNAL) ||
                    (func->linkage == IR_SHARED && func->file == ONE_NO_FILE && func->decl &&
                     (func->is_transparent || func->inlinable_ext == 1));
    if (!imported || func->is_dynamic_replaceable || func->refused ||
        !func->sig || func->sig->rep != IR_REP_METHOD || func->sig->async || func->sig->error ||
        func->sig->coro || func->sig->param_count != 2 || func->sig->result_count != 1 ||
        !map_outside(l, ptr) || ptr->is_addr || !ty_is(ptr->ty, TY_NOMINAL) ||
        ptr->ty->as.nominal.arg_count != 1 || ptr->ty->as.nominal.args[0] != element) return false;
    const Dcl *result_field;
    const GenSig *gen = l->head->func->generics;
    uint32_t off;
    const Ty *const *parts;
    uint32_t count;
    if (!ty_is(raw->operands[0]->ty, TY_NOMINAL) ||
        raw->operands[0]->ty->as.nominal.arg_count != 1 ||
        raw->operands[0]->ty->as.nominal.args[0] != element ||
        !find_single_field(l->m->cx, raw->operands[0]->ty, &result_field) ||
        result_field != raw->at.decl || !find_single_field(l->m->cx, ptr->ty, field) ||
        !tl_field_offset(l->m->cx, ptr->ty, *field, 0, gen, &off) || off ||
        !tl_parts(l->m->cx, ptr->ty, gen, &parts, &count) || count != 1 ||
        !is_builtin_ty(parts[0], "RawPointer")) return false;
    /* A range loop may forward its wrapped induction through a plain edge. */
    if (!arg->def && arg->block != l->head && !map_outside(l, arg) && arg->block->preds.count == 1) {
        IrInst *br = arg->block->preds.items[0]->last;
        if (br->op == IR_BR_OP && br->operand_count == 1) arg = br->operands[0];
    }
    if (arg == l->head->params.items[0] && l->iv_field) *idx = l->iv;
    else if (arg->def && arg->def->op == IR_STRUCT_OP && arg->def->operand_count == 1)
        *idx = arg->def->operands[0];
    else return false;
    *base = ptr;
    ptrset_add(l->arena, &l->matched, ref->def);
    ptrset_add(l->arena, &l->matched, call);
    return true;
}

/* Match addresses in elements or bytes, with a loop-invariant base. */
static int map_stream(MapLoop *l, IrValue *addr) {
    IrInst *p = addr->def;
    IrValue *base, *bias, *idx;
    const Dcl *pointer_field = NULL;
    if (!p || !addr->is_addr || !map_layout(l, addr->ty)) return -1;
    /* A typed pointer subscript may wrap its indexed address and
     * immediately project it again. Preserve the original element stride. */
    if (p->op == IR_POINTER_TO_ADDRESS_OP && p->operands[0]->def &&
        p->operands[0]->def->op == IR_ADDRESS_TO_POINTER_OP) {
        IrValue *inner = p->operands[0]->def->operands[0];
        if (inner->ty != addr->ty || !inner->def || inner->def->op != IR_INDEX_ADDR_OP)
            return -1;
        ptrset_add(l->arena, &l->matched, p->operands[0]->def);
        p = inner->def;
    }
    if (p->op == IR_INDEX_ADDR_OP && p->operand_count == 2) {
        base = p->operands[0];
        idx = p->operands[1];
        if (is_bi(idx->def, "truncOrBitCast_Int64_Word")) {
            const TlInfo *t = tl_info(l->m->cx, idx->ty, l->head->func->generics);
            if (!t || !t->fixed || t->size != 8) return -1;
            ptrset_add(l->arena, &l->matched, idx->def);
            idx = idx->def->operands[0];
        }
        if (base->ty != addr->ty) return -1;
        if (base->def && base->def->op == IR_POINTER_TO_ADDRESS_OP)
            base = base->def->operands[0];
    } else if (p->op == IR_POINTER_TO_ADDRESS_OP && p->operand_count == 1) {
        IrInst *ip = p->operands[0]->def;
        if (ip && ip->op == IR_INDEX_RAW_POINTER_OP && ip->operand_count == 2 &&
            match_scaled_elem_off(ip->operands[1], 1 << l->shift, NULL)) {
            base = ip->operands[0];
            idx = ip->operands[1]->def->operands[0];
        } else if (!map_pointer(l, ip, addr->ty, &base, &pointer_field, &idx)) return -1;
    } else return -1;
    if ((!pointer_field && !base->is_addr && !is_builtin_ty(base->ty, "RawPointer")) ||
        !map_index(l, idx, &bias) || !map_check(l, bias, NULL)) return -1;
    if (!map_invariant(l, base) &&
        (!l->unique || p->op != IR_INDEX_ADDR_OP ||
         !map_storage(l, &base, idx, bias, addr->ty, addr == l->store->operands[1]))) return -1;
    for (uint32_t k = 0; k < l->nstreams; ++k)
        if (l->streams[k].base == base && l->streams[k].bias == bias) return (int)k;
    if (l->nstreams == MAP_STREAMS) return -1;
    l->streams[l->nstreams] = (MapStream){.base = base, .bias = bias, .pointer_field = pointer_field};
    return (int)l->nstreams++;
}

static char map_opcode(IrBuiltin op, bool fp) {
    if (fp) {
        switch (op) {
        case IR_BI_FADD: return 'a';
        case IR_BI_FSUB: return 's';
        case IR_BI_FMUL: return 'm';
        case IR_BI_FDIV: return 'd';
        case IR_BI_FNEG: return 'n';
        case IR_BI_FP_ABS: return 'b';
        case IR_BI_FP_SQRT: return 'r';
        default: return 0;
        }
    }
    switch (op) {
    case IR_BI_ADD: return 'a';
    case IR_BI_SUB: return 's';
    case IR_BI_MUL: return 'm';
    case IR_BI_AND: return 'h';
    case IR_BI_OR: return 'o';
    case IR_BI_XOR: return 'e';
    default: return 0;
    }
}

static bool map_expression(MapLoop *l, IrValue *v) {
    if (v->is_addr || (v->ty != l->lane && !(l->copy_field && v == l->store->operands[0])))
        return false;
    IrInst *i = v->def;
    char token;
    if (map_invariant(l, v)) {
        uint32_t k = 0;
        while (k < l->nscalars && l->scalars[k] != v) ++k;
        if (k == MAP_SCALARS) return false;
        if (k == l->nscalars) l->scalars[l->nscalars++] = v;
        token = (char)('x' + k);
    } else if (i && i->op == IR_BUILTIN_OP) {
        token = map_opcode(ir_find_builtin(i->at.text), l->fp);
        if (!token || ++l->nops > MAP_OPS ||
            i->operand_count != (strchr("nbr", token) ? 1u : 2u)) return false;
        for (uint32_t k = 0; k < i->operand_count; ++k)
            if (!map_expression(l, i->operands[k])) return false;
        ptrset_add(l->arena, &l->matched, i);
    } else {
        IrValue *src = v;
        if (i && i->op == IR_STRUCT_EXTRACT_OP && i->operand_count == 1) {
            const Dcl *field;
            if (!find_single_field(l->m->cx, i->operands[0]->ty, &field) || field != i->at.decl)
                return false;
            src = i->operands[0];
        }
        /* The selected edge of a checked read carries the element to a
         * join shared with the original slow getter. */
        if (l->tail && !src->def && src->index == 0) {
            for (uint32_t k = 1; k < l->length; ++k) {
                if (src->block != l->path[k]) continue;
                IrInst *t = l->path[k - 1]->last;
                if (t->op != IR_BR_OP || t->operand_count != 1) return false;
                src = t->operands[0];
                break;
            }
        }
        i = src->def;
        if (!i || i->op != IR_LOAD_OP || map_outside(l, src) || !(i->at.flags & IR_F_TRIVIAL))
            return false;
        int stream = map_stream(l, i->operands[0]);
        if (stream < 0) return false;
        ptrset_add(l->arena, &l->reads, i);
        token = (char)('0' + stream);
    }
    l->expr[l->len++] = token;
    l->expr[l->len] = 0;
    return true;
}

/* Both arms of an ordered comparison must carry the compared values
 * themselves to the very same continuation. In particular this is not
 * permission to speculate control-dependent loads. */
static bool map_same_lane(const MapLoop *l, IrValue *edge, IrValue *v) {
    if (edge == v) return true;
    if (edge->is_addr || !map_layout(l, edge->ty)) return false;
    if (edge->def && edge->def->op == IR_STRUCT_OP && edge->def->operand_count == 1)
        return edge->def->operands[0] == v;
    const Dcl *field;
    return v->def && v->def->op == IR_STRUCT_EXTRACT_OP && v->def->operands[0] == edge &&
           find_single_field(l->m->cx, edge->ty, &field) && v->def->at.decl == field;
}

static bool map_choice(MapLoop *l) {
    IrInst *t = l->choice;
    IrInst *cmp = t->operands[0]->def;
    IrValue *a = cmp->operands[0], *b = cmp->operands[1];
    StrView text = cmp->at.text, lane = l->lane->as.builtin;
    unsigned prefix = l->fp ? 5 : 4;
    if (text.len != prefix + 4 + lane.len || memcmp(text.ptr, l->fp ? "fcmp_" : "cmp_", prefix) ||
        memcmp(text.ptr + prefix + 4, lane.ptr, lane.len)) return false;
    const char *p = text.ptr + prefix;
    if ((l->fp ? p[0] != 'o' : (p[0] != 's' && p[0] != 'u')) ||
        (p[1] != 'l' && p[1] != 'g') || (p[2] != 't' && p[2] != 'e') || p[3] != '_') return false;
    if (p[1] == 'g') { IrValue *v = a; a = b; b = v; }
    uint32_t selected = l->store->operands[0]->index;
    uint32_t count = t->at.succs[0].count;
    IrValue **yes_args = t->operands + 1, **no_args = yes_args + count;
    for (uint32_t j = 0; j < count; ++j)
        if (j != selected && yes_args[j] != no_args[j]) return false;
    IrValue *yes = yes_args[selected], *no = no_args[selected];
    bool take_less = map_same_lane(l, yes, a) && map_same_lane(l, no, b);
    if (!take_less && !(map_same_lane(l, yes, b) && map_same_lane(l, no, a))) return false;
    ++l->nops;
    if (!map_expression(l, a) || !map_expression(l, b)) return false;
    /* Equal integers have identical bits. Equal floating values can be
     * opposite signed zeros, and the false arm also handles unordered. */
    char op = take_less ? 'l' : 'g';
    if (p[0] == 'u') op = take_less ? 'u' : 'v';
    if (l->fp && p[2] == 'e') op = take_less ? 'L' : 'G';
    l->expr[l->len++] = op;
    l->expr[l->len] = 0;
    ptrset_add(l->arena, &l->matched, cmp);
    return true;
}

/* Follow straight-line forwarding and a checked store to the backedge.
 * A same-target conditional is accepted only as the final stored select. */
static IrBlock *map_path(MapLoop *l, IrBlock *bb, IrDom *dom) {
    if (bb->params.count || bb->preds.count != 1) return NULL;
    while (l->length < 4) {
        if (bb == l->head || !bb->last || !ir_dominates(dom, l->head, bb)) return NULL;
        for (uint32_t k = 0; k < l->length; ++k)
            if (bb == l->path[k]) return NULL;
        l->path[l->length++] = bb;
        IrInst *t = bb->last;
        if (t->op == IR_BR_OP && t->at.succ_count == 1) {
            IrBlock *next = t->at.succs[0].block;
            if (next == l->head) return t->operand_count == 1 ? bb : NULL;
            if (l->choice) return NULL;
            if (next->preds.count != 1) {
                if (!l->unique || next->preds.count != 2 || next->params.count) return NULL;
                IrInst *guard = l->unique->block->last;
                IrInst *slow = guard->at.succs[1].block->last;
                if (guard->at.succs[0].block != bb || !slow || slow->op != IR_BR_OP ||
                    slow->at.succs[0].block != next) return NULL;
            }
            bb = next;
        } else if (t->op == IR_COND_BR_OP && t->operand_count == 1 && !l->choice &&
                   !l->m->cx->options->debug_variables && map_unique_edge(l, t)) {
            bb = t->at.succs[0].block;
            if (bb->preds.count != 1) return NULL;
        } else if (t->op == IR_COND_BR_OP && t->at.succ_count == 2 && !l->choice &&
                   t->at.succs[0].block == t->at.succs[1].block) {
            bb = t->at.succs[0].block;
            uint32_t count = bb->params.count;
            if (bb == l->head || bb->preds.count != 2 || !count || t->operand_count != 1 + 2 * count ||
                t->at.succs[0].first != 1 || t->at.succs[0].count != count ||
                t->at.succs[1].first != 1 + count || t->at.succs[1].count != count) return NULL;
            l->choice = t;
        } else return NULL;
        for (uint32_t k = 0; k < bb->params.count; ++k)
            if (bb->params.items[k]->is_addr || bb->params.items[k]->own != IR_NONE) return NULL;
    }
    return NULL;
}

/* Only the recognized memory accesses and proven checks may have effects.
 * In particular, checked arithmetic on element data is not wrapping math. */
static bool map_clean(const MapLoop *l, const IrInst *i) {
    for (uint32_t k = 0; k < i->result_count; ++k)
        if (i->results[k]->own != IR_NONE) return false;
    switch (i->op) {
    case IR_INTEGER_LITERAL_OP: case IR_FLOAT_LITERAL_OP:
    case IR_STRUCT_OP: case IR_STRUCT_EXTRACT_OP: case IR_TUPLE_EXTRACT_OP:
    case IR_INDEX_RAW_POINTER_OP: case IR_INDEX_ADDR_OP: case IR_POINTER_TO_ADDRESS_OP:
    case IR_DEBUG_VALUE_OP: return true;
    case IR_LOAD_OP: return ptrset_has(&l->reads, i);
    case IR_ADDRESS_TO_POINTER_OP:
    case IR_FUNCTION_REF_OP: case IR_APPLY_OP: return ptrset_has(&l->matched, i);
    case IR_STORE_OP: return i == l->store;
    case IR_BUILTIN_OP: {
        IrBuiltin id = ir_find_builtin(i->at.text);
        if (id == IR_BI_NONE || (ir_builtins[id].flags & IR_BIF_CALL)) return false;
        return ptrset_has(&l->matched, i) || is_bi(i, "cmp_uge_Int64") || is_bi(i, "shl_Int64") ||
               is_bi(i, "mul_Int64") || is_bi(i, "add_Int64") || is_bi(i, "sadd_with_overflow_Int64");
    }
    default: return false;
    }
}

/* On a proven in-bounds edge the getter temporaries, static accesses and
 * tag projections serve only the bypassed fallback. Do not remove an
 * enclosing scope or an arbitrary speculative load. */
static bool map_guard_op(const MapLoop *l, IrInst *i) {
    switch (i->op) {
    case IR_ALLOC_STACK_OP: case IR_FUNCTION_REF_OP: case IR_STRUCT_ELEMENT_ADDR_OP:
    case IR_ADDRESS_TO_POINTER_OP: case IR_STRUCT_EXTRACT_OP: return true;
    case IR_BEGIN_ACCESS_OP: return !(i->at.flags & IR_F_DYNAMIC);
    case IR_LOAD_BORROW_OP: return is_local_alloc(strip_addr_chain(i->operands[0]));
    case IR_LOAD_OP: {
        IrInst *cast = i->operands[0]->def;
        if (!cast || cast->op != IR_POINTER_TO_ADDRESS_OP || !(i->at.flags & IR_F_TRIVIAL) ||
            !is_builtin_ty(i->results[0]->ty, "Int64")) return false;
        IrInst *ptr = cast->operands[0]->def;
        return ptr && ptr->op == IR_ADDRESS_TO_POINTER_OP &&
               is_builtin_ty(ptr->operands[0]->ty, "BridgeObject") &&
               is_local_alloc(strip_addr_chain(ptr->operands[0]));
    }
    case IR_END_ACCESS_OP: case IR_END_BORROW_OP: case IR_DEALLOC_STACK_OP: {
        IrValue *v = i->operands[0];
        IrOp start = i->op == IR_END_ACCESS_OP ? IR_BEGIN_ACCESS_OP :
                     i->op == IR_END_BORROW_OP ? IR_LOAD_BORROW_OP : IR_ALLOC_STACK_OP;
        return v->def && v->def->op == start && !map_outside(l, v);
    }
    case IR_IS_UNIQUE_OP: return i == l->unique;
    case IR_BUILTIN_OP:
        return (l->tail && i == l->tail->operands[0]->def) || is_bi(i, "castBitPatternFromBridgeObject") ||
               is_bi(i, "and_Int64") || is_bi(i, "inttoptr_RawPointer") ||
               is_bi(i, "cmp_ne_Int64") || is_bi(i, "cmp_eq_Int64") || is_bi(i, "or_Int1");
    default: return false;
    }
}

static bool map_body(MapLoop *l);

/* Bypassing a dedicated exit's sole predecessor must not strand a
 * directly used body definition. Walk from that exit until control
 * leaves the header's dominance region or starts the loop again. */
static bool map_exit_independent(const MapLoop *l, IrDom *dom, IrBlock *exit) {
    if (exit == l->head) return false;
    if (!ir_dominates(dom, l->head, exit)) return true;
    uint32_t cap = l->head->func->block_count;
    bool *seen = ONE_NEW_N(l->arena, bool, cap);
    IrBlock **work = ONE_NEW_N(l->arena, IrBlock *, cap);
    work[0] = exit;
    seen[exit->id] = true;
    uint32_t n = 1;
    for (uint32_t k = 0; k < n; ++k) {
        IrBlock *bb = work[k];
        for (IrInst *i = bb->first; i; i = i->next)
            for (uint32_t j = 0; j < i->operand_count; ++j)
                if (!map_outside(l, i->operands[j])) return false;
        for (uint32_t j = 0; j < bb->last->at.succ_count; ++j) {
            IrBlock *to = bb->last->at.succs[j].block;
            if (to == l->head || seen[to->id] || !ir_dominates(dom, l->head, to)) continue;
            seen[to->id] = true;
            work[n++] = to;
        }
    }
    return true;
}

/* Follow the successful side of a chain of checked accesses. A fold may
 * have a conditional entry. A map may guard its only write with a uniqueness
 * test. Every omitted edge must be impossible for the entire interval. */
static bool map_guarded_path(MapLoop *l, IrDom *dom, bool fold) {
    IrBlock *h = l->head, *bb = h;
    while (l->length < sizeof l->path / sizeof l->path[0]) {
        if (!bb->last || !ir_dominates(dom, h, bb) || bb->params.count > 1) return false;
        if (bb->params.count && (bb->params.items[0]->is_addr || bb->params.items[0]->own != IR_NONE))
            return false;
        for (uint32_t k = 0; k < l->length; ++k)
            if (bb == l->path[k]) return false;
        l->path[l->length++] = bb;
        IrInst *t = bb->last;
        if (t->op == IR_BR_OP) {
            bb = t->at.succs[0].block;
            continue;
        }
        if (t->op != IR_COND_BR_OP || t->at.succ_count != 2) return false;
        if (t->at.succs[0].block == h) {
            l->tail = t;
            break;
        }
        if (t->operand_count != 1) return false;
        if (is_bi(t->operands[0]->def, "cmp_uge_Int64")) bb = t->at.succs[1].block;
        else if (!fold && map_unique_edge(l, t)) bb = t->at.succs[0].block;
        else return false;
    }
    IrInst *t = l->tail;
    if (!t || t->at.succs[0].count != 1 || t->at.succs[0].first != 1) return false;
    IrBlock *pre = h->preds.items[0] == bb ? h->preds.items[1] : h->preds.items[0];
    IrInst *entry = pre->last;
    if (!entry || !ir_dominates(dom, pre, h) || pre == h) return false;
    if (entry->op != IR_BR_OP &&
        (!fold || entry->op != IR_COND_BR_OP || entry->at.number != IR_OPEN ||
         entry->at.succs[0].block != h || entry->at.succs[1].block == h)) return false;
    if (entry->at.succs[0].count != 1) return false;
    IrSucc exit = t->at.succs[1];
    if (!map_exit_independent(l, dom, exit.block)) return false;
    for (uint32_t k = 0; k < exit.count; ++k) {
        IrValue *v = t->operands[exit.first + k];
        if (v->is_addr || v->own != IR_NONE || !ir_dominates(dom, value_def_block(v), pre)) return false;
    }
    IrInst *cmp = t->operands[0]->def;
    if (!is_bi(cmp, "cmp_slt_Int64")) return false;
    IrValue *next = t->operands[1];
    l->iv = h->params.items[0];
    if (next != cmp->operands[0]) {
        if (!next->def || next->def->op != IR_STRUCT_OP || next->def->operand_count != 1 ||
            next->def->operands[0] != cmp->operands[0] ||
            !find_single_field(l->m->cx, l->iv->ty, &l->iv_field)) return false;
        next = cmp->operands[0];
        IrInst *add = map_add(next);
        if (!add || add->operand_count < 2) return false;
        IrValue *v = add->operands[0];
        if (!match_int_val_of_param(v, l->iv)) v = add->operands[1];
        if (!v->def || v->def->op != IR_STRUCT_EXTRACT_OP || v->def->at.decl != l->iv_field ||
            v->def->operands[0] != l->iv) return false;
        l->iv = v;
    }
    l->pre = pre;
    l->start = entry->operands[entry->at.succs[0].first];
    l->limit = cmp->operands[1];
    IrValue *inc;
    int64_t step;
    if (!is_builtin_ty(l->iv->ty, "Int64") || !map_invariant(l, l->limit) ||
        !map_bias(l, map_add(next), &inc) || !is_int_lit(inc, &step) || step != 1)
        return false;
    for (uint32_t k = 0; k < l->length; ++k) {
        IrBlock *part = l->path[k];
        if (part != bb && part->last->op == IR_COND_BR_OP &&
            part->last->operands[0]->def != l->unique && !map_prove_trap(l, part->last)) return false;
        for (IrInst *i = part->first; i != part->last; i = i->next) {
            if (i->op != IR_STORE_OP) continue;
            if (l->store || !(i->at.flags & IR_F_TRIVIAL)) return false;
            l->store = i;
        }
    }
    return l->store != NULL;
}

static bool map_guarded(MapLoop *l, IrDom *dom) {
    return map_guarded_path(l, dom, false) && map_body(l);
}

static bool map_match(MapLoop *l, IrDom *dom) {
    IrBlock *h = l->head;
    if (!h->last || h->preds.count != 2 || h->params.count != 1 ||
        h->params.items[0]->is_addr || h->params.items[0]->own != IR_NONE) return false;
    if (!l->m->cx->options->debug_variables) {
        IrInst *check = h->last;
        if (check->op == IR_BR_OP) check = check->at.succs[0].block->last;
        if (check && check->op == IR_COND_BR_OP && check->operand_count == 1 &&
            check->operands[0]->def && check->operands[0]->def->op == IR_IS_UNIQUE_OP)
            return map_guarded(l, dom);
    }
    if (h->last->op != IR_COND_BR_OP || h->last->at.succ_count != 2) return false;
    if (h->last->at.succs[0].block == h && !l->m->cx->options->debug_variables)
        return map_guarded(l, dom);
    if (h->last->operand_count != 1) return false;
    IrInst *cmp = h->last->operands[0]->def;
    if (!cmp || cmp->block != h || cmp->operand_count != 2) return false;
    if (is_bi(cmp, "cmp_uge_Int64") && !l->m->cx->options->debug_variables) {
        for (unsigned k = 0; k < 2; ++k) {
            IrInst *t = h->preds.items[k]->last;
            if (t && t->op == IR_COND_BR_OP && t->at.succs[0].block == h)
                return map_guarded(l, dom);
        }
    }
    /* The entry guard restricts both endpoints to the nonnegative signed
     * range and requires an increasing interval, so unsigned and != tests
     * have the same trip count on the fast edge. */
    bool reverse = match_int_val_of_param(cmp->operands[1], h->params.items[0]);
    bool inverted = is_bi(cmp, "cmp_eq_Int64") ||
                    is_bi(cmp, reverse ? "cmp_sle_Int64" : "cmp_sge_Int64") ||
                    is_bi(cmp, reverse ? "cmp_ule_Int64" : "cmp_uge_Int64");
    if (!inverted && !is_bi(cmp, "cmp_ne_Int64") &&
        !is_bi(cmp, reverse ? "cmp_sgt_Int64" : "cmp_slt_Int64") &&
        !is_bi(cmp, reverse ? "cmp_ugt_Int64" : "cmp_ult_Int64")) return false;
    IrBlock *latch = map_path(l, h->last->at.succs[inverted].block, dom);
    if (!latch) return false;
    IrBlock *pre = h->preds.items[0] == latch ? h->preds.items[1] : h->preds.items[0];
    if (pre == h || !pre->last || pre->last->op != IR_BR_OP ||
        pre->last->operand_count != 1 || !ir_dominates(dom, pre, h)) return false;
    l->pre = pre;
    l->iv = cmp->operands[reverse];
    l->limit = cmp->operands[!reverse];
    l->start = pre->last->operands[0];
    if (!map_invariant(l, l->limit) || !is_builtin_ty(l->iv->ty, "Int64") ||
        l->iv->ty != l->limit->ty) return false;
    IrValue *param = h->params.items[0], *next = latch->last->operands[0];
    if (l->choice && !next->def && next->block == latch) {
        /* A join may carry the step and invariant values beside the
         * selected element. Never accept a conditional induction step. */
        IrValue **args = l->choice->operands + 1;
        if (args[next->index] != args[next->index + latch->params.count]) return false;
        next = args[next->index];
    }
    if (l->iv != param) {
        if (!find_single_field(l->m->cx, param->ty, &l->iv_field) ||
            !match_int_val_of_param(l->iv, param) || l->iv->def->at.decl != l->iv_field ||
            !next->def || next->def->op != IR_STRUCT_OP || next->def->operand_count != 1)
            return false;
        next = next->def->operands[0];
    }
    IrValue *inc;
    int64_t step;
    if (!map_bias(l, map_add(next), &inc) || !is_int_lit(inc, &step) || step != 1)
        return false;
    for (IrInst *i = h->first; i != h->last; i = i->next)
        if (i != cmp && i->op != IR_STRUCT_EXTRACT_OP && i->op != IR_INTEGER_LITERAL_OP &&
            i->op != IR_DEBUG_VALUE_OP) return false;
    IrBlock *writer = latch;
    if (l->unique) {
        if (reverse || !is_bi(cmp, "cmp_slt_Int64")) return false;
        writer = l->unique->block->last->at.succs[0].block;
    }
    for (IrInst *i = writer->first; i != writer->last; i = i->next) {
        if (i->op != IR_STORE_OP) continue;
        if (l->store || !(i->at.flags & IR_F_TRIVIAL)) return false;
        l->store = i;
    }
    return l->store && map_body(l);
}

static bool map_body(MapLoop *l) {
    IrBlock *h = l->head;
    IrValue *value = l->store->operands[0];
    if (l->choice) {
        IrBlock *latch = l->store->block;
        IrInst *test = l->choice->operands[0]->def;
        if (value->def || value->block != latch || value->index >= latch->params.count ||
            !test || test->op != IR_BUILTIN_OP ||
            test->operand_count != 2 || test->block != l->choice->block) return false;
        value = test->operands[0];
    } else if (value->def && value->def->op == IR_STRUCT_OP && value->def->operand_count == 1)
        value = value->def->operands[0];
    l->lane = value->ty;
    /* A copy or fill can store a whole single-field value, with no
     * arithmetic to expose its lane. Require the same layout as a load. */
    if (!ty_is(l->lane, TY_BUILTIN)) {
        const Ty *const *parts;
        uint32_t count;
        if (l->choice || value != l->store->operands[0] ||
            !(map_invariant(l, value) || (value->def && value->def->op == IR_LOAD_OP)) ||
            !find_single_field(l->m->cx, l->lane, &l->copy_field) ||
            !tl_parts(l->m->cx, l->lane, h->func->generics, &parts, &count) || count != 1) return false;
        l->lane = parts[0];
    }
    if (is_builtin_ty(l->lane, "FPIEEE64")) l->kind = 'd';
    else if (is_builtin_ty(l->lane, "FPIEEE32")) l->kind = 'f';
    else if (is_builtin_ty(l->lane, "Int64")) l->kind = 'l';
    else if (is_builtin_ty(l->lane, "Int32")) l->kind = 'i';
    else return false;
    l->fp = l->kind == 'd' || l->kind == 'f';
    l->shift = (l->kind == 'd' || l->kind == 'l') ? 3 : 2;
    if (map_stream(l, l->store->operands[1]) != 0 ||
        !(l->choice ? map_choice(l) : map_expression(l, value))) return false;
    if (l->unique && !ptrset_has(&l->matched, l->unique)) return false;
    if (l->nops && !l->reads.items.count) return false;
    if (!l->nops && l->expr[0] != '1' && l->expr[0] != 'x') return false;
    for (uint32_t k = 0; k < l->length; ++k) {
        IrBlock *bb = l->path[k];
        for (IrInst *i = bb->first; i != bb->last; i = i->next) {
            if (i->op == IR_COND_FAIL_OP) {
                if ((l->tail || l->unique) && map_outside(l, i->operands[0]))
                    ptrset_add(l->arena, &l->traps, i->operands[0]);
                else if (!ptrset_has(&l->matched, i) && !map_prove_trap(l, i)) return false;
            } else if (!map_clean(l, i) && !((l->tail || l->unique) && map_guard_op(l, i))) return false;
        }
    }
    return true;
}

static IrFunc *map_leaf(IrModule *m, Arena *arena, const Ty *lane, char kind,
                        const char *expr, uint32_t streams, uint32_t scalars) {
    const char *symbol = one_printf(arena, "__one_map_v1_%c_%s", kind, expr);
    IrSlotTy params[1 + MAP_STREAMS + MAP_SCALARS];
    const Ty *raw = ty_builtin(m->cx, "RawPointer");
    params[0] = (IrSlotTy){.ty = raw, .conv = IR_IN_TRIVIAL};
    params[1] = (IrSlotTy){.ty = ty_builtin(m->cx, "Int64"), .conv = IR_IN_TRIVIAL};
    uint32_t n = 2;
    for (uint32_t k = 1; k < streams; ++k) params[n++] = params[0];
    for (uint32_t k = 0; k < scalars; ++k)
        params[n++] = (IrSlotTy){.ty = lane, .conv = IR_IN_TRIVIAL};
    const IrSig *sig = ir_sig(m->cx, &(IrSig){.rep = IR_REP_THIN, .params = params, .param_count = n});
    if (!sig) return NULL;
    IrFunc *fn = ir_find_func(m, symbol);
    if (fn) return fn->sig == sig && fn->linkage == IR_EXTERNAL && fn->is_declaration &&
                   fn->is_thunk && !fn->decl && !fn->refused ? fn : NULL;
    for (uint32_t k = 0; k < m->globals.count; ++k)
        if (!strcmp(m->globals.items[k]->symbol, symbol)) return NULL;
    fn = ir_func(m, symbol, IR_EXTERNAL, sig, NULL);
    if (fn) fn->is_thunk = true;
    return fn;
}

static IrValue *map_binary(IrB *b, const char *name, const Ty *ty, IrValue *x, IrValue *y) {
    return emit_bi(b, name, ty, (IrValue *[]){x, y}, 2);
}

static IrValue *map_first(IrB *b, const MapLoop *l, const MapStream *s, IrValue *start) {
    IrValue *base = map_hoist(b, l, s->base);
    if (s->pointer_field) base = irb_field(b, base, s->pointer_field);
    if (base->is_addr)
        base = irb_inst(b, IR_ADDRESS_TO_POINTER_OP, &base, 1, NULL, NULL, 0)->results[0];
    const Ty *ty = start->ty;
    IrValue *idx = s->first ? s->first : start;
    IrValue *bytes = map_binary(b, "shl_Int64", ty, idx, irb_int(b, ty, l->shift));
    return irb_inst(b, IR_INDEX_RAW_POINTER_OP, (IrValue *[]){base, bytes}, 2, NULL, NULL, 0)->results[0];
}

/* These non-trapping checks cover the induction interval, every biased
 * index and the arithmetic used to compute the element addresses. */
static IrValue *map_interval(MapLoop *l, IrB b, IrValue *start, IrValue *end, IrValue *n, int minimum) {
    const Ty *word = l->iv->ty, *bit = ty_builtin(l->m->cx, "Int1");
    IrValue *zero = irb_int(&b, word, 0);
    IrValue *max = irb_int(&b, word, INT64_MAX >> l->shift);
    IrValue *ok = map_binary(&b, "cmp_sge_Int64", bit, start, zero);
    IrValue *fits = map_binary(&b, "cmp_ule_Int64", bit, end, max);
    ok = map_binary(&b, "and_Int1", bit, ok, fits);
    IrValue *enough = map_binary(&b, "cmp_sge_Int64", bit, n, irb_int(&b, word, minimum));
    ok = map_binary(&b, "and_Int1", bit, ok, enough);
    if (l->traps.items.count) {
        IrValue *bad = (IrValue *)l->traps.items.items[0];
        for (uint32_t j = 1; j < l->traps.items.count; ++j)
            bad = map_binary(&b, "or_Int1", bit, bad, (IrValue *)l->traps.items.items[j]);
        IrValue *safe = map_binary(&b, "xor_Int1", bit, bad, irb_int(&b, bit, 1));
        ok = map_binary(&b, "and_Int1", bit, ok, safe);
    }
    IrValue *room = NULL;
    for (uint32_t k = 0; k < l->nchecks; ++k) {
        MapCheck *c = &l->checks[k];
        IrValue *limit = end;
        if (c->bias) {
            IrValue *bias = map_hoist(&b, l, c->bias);
            if (!c->count) {
                /* A negative bias is fine when the first index is valid.
                 * Unsigned comparison rejects both negative first indices
                 * and positive sums that overflow signed arithmetic. */
                if (!room) room = map_binary(&b, "sub_Int64", word, max, n);
                IrValue *first = map_binary(&b, "add_Int64", word, start, bias);
                IrValue *safe = map_binary(&b, "cmp_ule_Int64", bit, first, room);
                ok = map_binary(&b, "and_Int1", bit, ok, safe);
                for (uint32_t j = 0; j < l->nstreams; ++j)
                    if (l->streams[j].bias == c->bias) l->streams[j].first = first;
            } else limit = map_binary(&b, "add_Int64", word, end, bias);
        }
        if (c->count) {
            IrValue *count = map_hoist(&b, l, c->count);
            IrValue *safe = map_binary(&b, "cmp_ule_Int64", bit, limit, count);
            ok = map_binary(&b, "and_Int1", bit, ok, safe);
        }
    }
    return ok;
}

/* The slow edge retains every trap and preceding store in program order.
 * Re-enter a pre-tested loop at its limit or forward the original exit
 * arguments for a loop with a bottom test. */
static bool map_version(MapLoop *l) {
    IrFunc *fn = map_leaf(l->m, l->arena, l->lane, l->kind, l->expr, l->nstreams, l->nscalars);
    if (!fn) return false;
    IrB b = {.m = l->m, .f = l->head->func, .loc = l->store->loc, .implicit = true};
    if (l->nstorage) {
        if (!l->tail) {
            /* This header can exit without touching any array. */
            ir_remove(l->pre->last);
            irb_at(&b, l->pre);
            IrValue *first = l->iv_field ? irb_field(&b, l->start, l->iv_field) : l->start;
            IrValue *run = map_binary(&b, "cmp_slt_Int64", ty_builtin(l->m->cx, "Int1"),
                                      first, map_hoist(&b, l, l->limit));
            l->pre = irb_block(&b);
            IrSucc test[] = {{l->pre, 1, 0}, {l->head, 1, 1}};
            irb_inst(&b, IR_COND_BR_OP, (IrValue *[]){run, l->start}, 2,
                     &(IrAttrs){.succs = test, .succ_count = 2}, NULL, 0);
            irb_at(&b, l->pre);
            irb_br(&b, l->head, &l->start, 1);
        }
        map_headers(l);
    }
    IrBlock *fast = irb_block(&b);
    IrInst *old = l->pre->last;
    detach_inst(old);
    irb_at(&b, l->pre);
    IrValue *start = l->iv_field ? irb_field(&b, l->start, l->iv_field) : l->start;
    IrValue *end = map_hoist(&b, l, l->limit);
    IrValue *n = map_binary(&b, "sub_Int64", l->iv->ty, end, start);
    IrValue *ok = map_interval(l, b, start, end, n, 16 >> l->shift);
    IrSucc edges[] = {{fast, 1, 0}, {l->head, 1, 1}};
    irb_inst(&b, IR_COND_BR_OP, (IrValue *[]){ok, l->start}, 2,
             &(IrAttrs){.succs = edges, .succ_count = 2}, NULL, 0);
    irb_at(&b, fast);
    IrValue *args[1 + MAP_STREAMS + MAP_SCALARS];
    args[0] = map_first(&b, l, &l->streams[0], start);
    args[1] = n;
    uint32_t argc = 2;
    for (uint32_t k = 1; k < l->nstreams; ++k)
        args[argc++] = map_first(&b, l, &l->streams[k], start);
    for (uint32_t k = 0; k < l->nscalars; ++k) {
        IrValue *v = map_hoist(&b, l, l->scalars[k]);
        args[argc++] = l->copy_field ? irb_field(&b, v, l->copy_field) : v;
    }
    irb_apply(&b, irb_func_ref(&b, fn), NULL, args, argc, 0);
    if (l->tail) {
        IrSucc exit = l->tail->at.succs[1];
        irb_br(&b, exit.block, l->tail->operands + exit.first, exit.count);
        return true;
    }
    IrValue *final = l->iv_field ? irb_struct(&b, l->start->ty, &end, 1) : end;
    irb_br(&b, l->head, &final, 1);
    return true;
}

static bool version_contiguous_maps(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m->cx->options || m->cx->options->optimize != ONE_LEVEL_SPEED) return false;
    if (f->blocks.count < 3 || f->blocks.count > LFP_ARR_LOWER_MAX_BLOCKS) return false;
    ir_preds(f);
    IrDom *dom = ir_dom(f, arena);
    if (!dom) return false;
    /* Finish all dominance queries before redirecting any edge. */
    ONE_VEC(MapLoop) maps = {0};
    for (uint32_t k = 1; k < f->blocks.count && maps.count < LFP_MAX_HOISTED; ++k) {
        MapLoop l = {.m = m, .arena = arena, .head = f->blocks.items[k]};
        if (map_match(&l, dom)) *ONE_PUSH(arena, &maps) = l;
    }
    bool changed = false;
    for (uint32_t k = 0; k < maps.count; ++k) changed |= map_version(&maps.items[k]);
    return changed;
}

/* An ordered product has two linear streams or one linear stream and
 * a table selected by an index stream. In the second case only the first
 * two ranges are predictable. Resume at an exceptional index to retain
 * the original addition, getter and trap ordering. */
typedef struct DotRead {
    IrValue *base, *index, *count, *bias, *value;
    HoistGroup header;
    const Dcl *field;
} DotRead;

typedef struct IndexedDot {
    MapLoop loop;
    DotRead inputs[3];
    PtrSet checked;
    DotRead *linear, *indices, *table;
    IrValue *slot;
    const Dcl *sum_field;
    bool table_first, direct_exit;
} IndexedDot;

/* Follow only the incoming edge selected for this path. A projection
 * must be the sole field of the forwarded value. */
static IrValue *dot_origin(const MapLoop *l, IrValue *v) {
    const Dcl *field = NULL;
    if (v->def && v->def->op == IR_STRUCT_EXTRACT_OP) {
        if (!find_single_field(l->m->cx, v->def->operands[0]->ty, &field) ||
            v->def->at.decl != field) return NULL;
        v = v->def->operands[0];
    }
    for (uint32_t k = l->length; k > 1 && !v->def && v->block != l->head; --k) {
        if (l->path[k - 1] != v->block) continue;
        IrInst *t = l->path[k - 2]->last;
        if (t->op != IR_BR_OP || t->operand_count != 1 || v->index) return NULL;
        v = t->operands[0];
    }
    if (field && v->def && v->def->op == IR_STRUCT_OP && v->def->operand_count == 1)
        return v->def->operands[0];
    return v;
}

/* The running sum can remain in a register only if its address cannot
 * reach an input stream. Permit a getter to initialize this private slot,
 * but no other call or projection may observe the address. */
static bool dot_private_sum(IrFunc *f, IrValue *slot) {
    if (!is_local_alloc(slot)) return false;
    for (uint32_t j = 0; j < f->blocks.count; ++j) {
        for (IrInst *i = f->blocks.items[j]->first; i; i = i->next) {
            for (uint32_t k = 0; k < i->operand_count; ++k) {
                IrValue *v = i->operands[k];
                if (v != slot && (!v->is_addr || !v->def || v->def->op != IR_BEGIN_ACCESS_OP ||
                                  v->def->operands[0] != slot)) continue;
                if (i->op == IR_LOAD_OP || (i->op == IR_STORE_OP && k == 1) ||
                    i->op == IR_DEBUG_VALUE_OP || i->op == IR_DEALLOC_STACK_OP ||
                    i->op == IR_END_ACCESS_OP) continue;
                if (v == slot && i->op == IR_BEGIN_ACCESS_OP && !(i->at.flags & IR_F_DYNAMIC)) continue;
                if (v == slot && k == 1 && i->op == IR_APPLY_OP && i->operand_count == 4 &&
                    !i->result_count && callee_is_symbol(i->operands[0], "$sSayxSicig")) continue;
                return false;
            }
        }
    }
    return true;
}

/* A bottom-tested fold with one private accumulator and two contiguous
 * input streams. Keep the multiply operands and every addition in order. */
static bool match_guarded_dot(MapLoop *l, IrDom *dom) {
    IrBlock *h = l->head;
    if (h->params.count != 1 || h->preds.count != 2 || h->params.items[0]->is_addr ||
        !is_builtin_ty(h->params.items[0]->ty, "Int64") || !h->last ||
        h->last->op != IR_COND_BR_OP || !is_bi(h->last->operands[0]->def, "cmp_uge_Int64") ||
        !map_guarded_path(l, dom, true)) return false;
    IrValue *addr = l->store->operands[1], *next = l->store->operands[0];
    IrInst *access = addr->def, *end = l->store->next;
    if (!access || access->op != IR_BEGIN_ACCESS_OP || access->at.number != IR_ACCESS_MODIFY ||
        (access->at.flags & IR_F_DYNAMIC) || addr->uses != 3 || access->block != l->store->block ||
        !end || end->op != IR_END_ACCESS_OP || end->operands[0] != addr ||
        !map_outside(l, access->operands[0])) return false;
    uint32_t bytes;
    if (!is_fp_builtin_ty(next->ty, NULL)) {
        if (!is_fp_struct_ty(l->m->cx, next->ty, NULL, &l->copy_field) || !next->def ||
            next->def->op != IR_STRUCT_OP || next->def->operand_count != 1) return false;
        next = next->def->operands[0];
    }
    l->lane = next->ty;
    if (!is_fp_builtin_ty(l->lane, &bytes)) return false;
    l->shift = bytes == 8 ? 3 : 2;
    IrInst *add = next->def;
    if (!map_layout(l, addr->ty) || !is_bi(add, bytes == 8 ? "fadd_FPIEEE64" : "fadd_FPIEEE32"))
        return false;
    IrInst *mul = add->operands[1]->def;
    IrValue *old = dot_origin(l, add->operands[0]);
    if (!is_bi(mul, bytes == 8 ? "fmul_FPIEEE64" : "fmul_FPIEEE32") ||
        !old || !old->def || old->def->op != IR_LOAD_OP || !(old->def->at.flags & IR_F_TRIVIAL) ||
        old->def->operands[0] != addr || old->def->block != access->block) return false;
    ptrset_add(l->arena, &l->matched, mul);
    ptrset_add(l->arena, &l->matched, add);
    ptrset_add(l->arena, &l->matched, l->tail->operands[0]->def);
    ptrset_add(l->arena, &l->reads, old->def);
    for (unsigned k = 0; k < 2; ++k) {
        IrValue *v = dot_origin(l, mul->operands[k]);
        if (!v || map_outside(l, v) || !v->def || v->def->op != IR_LOAD_OP ||
            !(v->def->at.flags & IR_F_TRIVIAL) || map_stream(l, v->def->operands[0]) < 0)
            return false;
        ptrset_add(l->arena, &l->reads, v->def);
    }
    for (uint32_t k = 0; k < l->length; ++k) {
        IrBlock *bb = l->path[k];
        for (IrInst *i = bb->first; i != bb->last; i = i->next) {
            if (i == access || i == end || i->op == IR_ALLOC_STACK_OP) continue;
            if (i->op == IR_DEALLOC_STACK_OP && is_local_alloc(i->operands[0]) &&
                !map_outside(l, i->operands[0])) continue;
            if (i->op == IR_COND_FAIL_OP) {
                if (!map_prove_trap(l, i)) return false;
            } else if (!map_clean(l, i)) return false;
        }
    }
    return dot_private_sum(h->func, access->operands[0]);
}

static void emit_guarded_dot(MapLoop *l) {
    IrInst *entry = l->pre->last;
    IrB b = {.m = l->m, .f = l->head->func, .block = l->pre, .loc = entry->loc, .implicit = true};
    IrBlock *fast = irb_block(&b);
    IrValue *start = l->start;
    if (entry->op == IR_BR_OP) ir_remove(entry);
    else {
        IrBlock *guard = irb_block(&b);
        entry->at.succs[0].block = guard;
        irb_at(&b, guard);
        start = irb_param(&b, guard, l->iv->ty, false, IR_NONE);
    }
    IrValue *limit = map_hoist(&b, l, l->limit);
    IrValue *n = map_binary(&b, "sub_Int64", l->iv->ty, limit, start);
    IrValue *ok = map_interval(l, b, start, limit, n, 1);
    IrSucc edges[] = {{fast, 1, 0}, {l->head, 1, 1}};
    irb_inst(&b, IR_COND_BR_OP, (IrValue *[]){ok, start}, 2,
             &(IrAttrs){.succs = edges, .succ_count = 2}, NULL, 0);
    irb_at(&b, fast);
    IrValue *a = map_first(&b, l, &l->streams[0], start);
    IrValue *c = l->nstreams == 1 ? a : map_first(&b, l, &l->streams[1], start);
    IrValue *slot = l->store->operands[1]->def->operands[0];
    IrValue *seed = irb_load(&b, slot, IR_F_TRIVIAL);
    if (l->copy_field) seed = irb_field(&b, seed, l->copy_field);
    const char *name = l->shift == 3 ? "rapid_fp_dot_FPIEEE64" : "rapid_fp_dot_FPIEEE32";
    IrValue *sum = emit_bi(&b, name, l->lane, (IrValue *[]){a, c, n, seed}, 4);
    if (slot->ty != l->lane) sum = irb_struct(&b, slot->ty, &sum, 1);
    irb_store(&b, sum, slot, IR_F_TRIVIAL);
    IrSucc exit = l->tail->at.succs[1];
    irb_br(&b, exit.block, l->tail->operands + exit.first, exit.count);
}

static bool version_guarded_dots(IrModule *m, IrFunc *f, Arena *arena) {
    if (m->cx->options->debug_variables || f->blocks.count < 3 || f->blocks.count >= LFP_MAX_BLOCKS)
        return false;
    IrDom *dom = NULL;
    ONE_VEC(MapLoop) dots = {0};
    for (uint32_t k = 1; k < f->blocks.count && dots.count < LFP_MAX_HOISTED; ++k) {
        IrBlock *h = f->blocks.items[k];
        if (h->params.count != 1 || h->preds.count != 2) continue;
        if (!dom) dom = ir_dom(f, arena);
        if (!dom) return false;
        MapLoop l = {.m = m, .arena = arena, .head = h};
        if (match_guarded_dot(&l, dom)) *ONE_PUSH(arena, &dots) = l;
    }
    for (uint32_t k = 0; k < dots.count; ++k) emit_guarded_dot(&dots.items[k]);
    return dots.count != 0;
}

static bool dot_offset(const MapLoop *l, DotRead *r, IrValue *source) {
    r->bias = NULL;
    if (dot_origin(l, r->index) == source) return true;
    IrInst *add = map_add(r->index);
    if (!add) return false;
    IrValue *a = add->operands[0], *b = add->operands[1];
    if (dot_origin(l, a) == source) r->bias = b;
    else if (dot_origin(l, b) == source) r->bias = a;
    return r->bias && map_outside(l, r->bias);
}

static bool dot_covered_add(const IndexedDot *d, const IrInst *fail) {
    const IrInst *flag = fail->operands[0]->def;
    if (!flag || flag->op != IR_TUPLE_EXTRACT_OP || flag->at.index != 1) return false;
    const IrInst *sum = flag->operands[0]->def;
    if (!is_bi(sum, "sadd_with_overflow_Int64")) return false;
    for (unsigned k = 0; k < 3; ++k) {
        if (!d->inputs[k].index) break;
        IrInst *add = map_add(d->inputs[k].index);
        if (add && add->operands[0] == sum->operands[0] && add->operands[1] == sum->operands[1])
            return true;
    }
    return false;
}

/* A direct bounds trap can replace a cold getter edge. Pair it only with
 * a later load of exactly the checked index. Other traps still have to be
 * covered by the interval proof or by the indexed product's restart. */
static bool dot_read(IndexedDot *d, uint32_t *n, IrInst *load, IrInst *oob) {
    if (*n == 3 || !is_bi(oob, "cmp_uge_Int64") || oob->operand_count != 2 ||
        !load || load->op != IR_LOAD_OP || !(load->at.flags & IR_F_TRIVIAL) ||
        ptrset_has(&d->loop.reads, load)) return false;
    IrInst *addr = load->operands[0]->def;
    if (!addr || addr->op != IR_INDEX_ADDR_OP || addr->operands[1] != oob->operands[0]) return false;
    DotRead *r = &d->inputs[(*n)++];
    r->value = load->results[0];
    r->index = addr->operands[1];
    r->count = oob->operands[1];
    r->base = addr->operands[0];
    if (r->base->def && r->base->def->op == IR_POINTER_TO_ADDRESS_OP)
        r->base = r->base->def->operands[0];
    ptrset_add(d->loop.arena, &d->loop.reads, load);
    return true;
}

/* Some checked loads obtain both the count and the element pointer from
 * a value inside the loop. Rebuild that pair under a native-storage guard
 * only for an invariant value projection. Never speculate a header load
 * through a borrowed address, or pair counts and data from different roots. */
static bool dot_read_header(IndexedDot *d, DotRead *r, IrDom *dom) {
    MapLoop *l = &d->loop;
    IrInst *base = r->base->def;
    if (!base || base->op != IR_INDEX_RAW_POINTER_OP) return false;
    IrInst *ptr = base->operands[0]->def;
    if (!is_bi(ptr, "inttoptr_RawPointer") || ptr->operand_count != 1) return false;
    IrInst *mask = ptr->operands[0]->def;
    if (!is_bi(mask, "and_Int64") || mask->operand_count != 2) return false;
    IrValue *bits = mask->operands[0];
    GuardedSite site = {0};
    if (!is_bi(bits->def, "castBitPatternFromBridgeObject") ||
        !match_fast_bounds_block(base->block, bits, &site) || site.base_rp != base ||
        site.count_load != r->count->def || !(site.count_load->at.flags & IR_F_TRIVIAL) ||
        site.idx_w != r->index || !ptrset_has(&d->checked, site.oob_fail) ||
        !read_header_value(l->m, l->head->func, bits, &r->header)) return false;
    IrValue *root = r->header.arr_root;
    if (!map_outside(l, root) || !ir_dominates(dom, root->block, l->pre)) return false;
    IrValue *v = bits->def->operands[0];
    for (unsigned k = 0; k < 3; ++k) v = v->def->operands[0];
    if (v->ty->as.nominal.args[0] != r->value->ty) return false;
    /* read_header_value established a finite chain of projections and
     * borrows. Only bypass a local borrow together with its matching end. */
    for (v = bits; v != root; v = v->def->operands[0]) {
        IrInst *i = v->def;
        if (i->op == IR_BEGIN_BORROW_OP && !map_outside(l, v)) {
            IrInst *end = bits->def->next;
            if (!end || end->op != IR_END_BORROW_OP || end->operands[0] != v || end->block != i->block)
                return false;
            ptrset_add(l->arena, &d->checked, end);
        }
        ptrset_add(l->arena, &d->checked, i);
    }
    ptrset_add(l->arena, &d->checked, base);
    ptrset_add(l->arena, &d->checked, ptr);
    ptrset_add(l->arena, &d->checked, mask);
    ptrset_add(l->arena, &d->checked, site.count_load);
    IrInst *count_addr = site.count_load->operands[0]->def;
    ptrset_add(l->arena, &d->checked, count_addr->operands[0]->def);
    return true;
}

static bool dot_path_clean(const IndexedDot *d) {
    const MapLoop *l = &d->loop;
    for (uint32_t k = 0; k < l->length; ++k) {
        IrBlock *bb = l->path[k];
        for (IrInst *i = bb->first; i != bb->last; i = i->next) {
            if (ptrset_has(&d->checked, i)) continue;
            if (i->result_count && i->results[0]->own != IR_NONE) return false;
            switch (i->op) {
            case IR_LOAD_OP:
                if (!ptrset_has(&l->reads, i)) return false;
                break;
            case IR_COND_FAIL_OP: if (!dot_covered_add(d, i)) return false; break;
            case IR_BUILTIN_OP:
                if (!ptrset_has(&l->matched, i) && !is_bi(i, "add_Int64") &&
                    !is_bi(i, "sadd_with_overflow_Int64") && !is_bi(i, "cmp_uge_Int64") &&
                    !is_bi(i, "and_Int64") && !is_bi(i, "or_Int1") &&
                    !is_bi(i, "cmp_eq_Int64") && !is_bi(i, "cmp_ne_Int64")) return false;
                break;
            case IR_DEALLOC_STACK_OP:
                if (!is_local_alloc(i->operands[0]) || map_outside(l, i->operands[0])) return false;
                break;
            case IR_ALLOC_STACK_OP: case IR_STRUCT_OP: case IR_STRUCT_EXTRACT_OP:
            case IR_INTEGER_LITERAL_OP: case IR_TUPLE_EXTRACT_OP: case IR_DEBUG_VALUE_OP:
            case IR_FUNCTION_REF_OP: case IR_POINTER_TO_ADDRESS_OP: case IR_INDEX_ADDR_OP: break;
            default: return false;
            }
        }
    }
    return true;
}

static bool match_indexed_dot(IndexedDot *d, IrDom *dom) {
    MapLoop *l = &d->loop;
    IrBlock *h = l->head;
    if ((h->params.count != 1 && h->params.count != 2) || h->preds.count != 2 || !h->last ||
        h->last->op != IR_COND_BR_OP || h->last->operand_count != 1 || h->first->next != h->last)
        return false;
    l->iv = h->params.items[0];
    IrValue *acc = h->params.count == 2 ? h->params.items[1] : NULL;
    IrInst *cmp = h->last->operands[0]->def;
    if (!is_bi(cmp, "cmp_slt_Int64") || cmp != h->first || cmp->operands[0] != l->iv ||
        !is_builtin_ty(l->iv->ty, "Int64") || l->iv->is_addr || (acc && (acc->is_addr || acc->own != IR_NONE)))
        return false;
    l->limit = cmp->operands[1];
    IrBlock *bb = h->last->at.succs[0].block;
    uint32_t n = 0;
    while (bb != h) {
        if (l->length == sizeof l->path / sizeof l->path[0] || !ir_dominates(dom, h, bb) ||
            !bb->last || bb->params.count > 1 || (bb->params.count &&
            (bb->params.items[0]->is_addr || bb->params.items[0]->own != IR_NONE))) return false;
        l->path[l->length++] = bb;
        IrInst *t = bb->last;
        for (IrInst *p = bb->first; p != t; p = p->next) {
            if (p->op == IR_STORE_OP) {
                if (acc || l->store || !(p->at.flags & IR_F_TRIVIAL)) return false;
                l->store = p;
            }
            if (p->op != IR_COND_FAIL_OP || p->operand_count != 1 ||
                !is_bi(p->operands[0]->def, "cmp_uge_Int64")) continue;
            IrInst *load = p->next;
            while (load != t && load->op != IR_LOAD_OP) load = load->next;
            if (!dot_read(d, &n, load, p->operands[0]->def)) return false;
            ptrset_add(l->arena, &d->checked, p);
        }
        if (t->op == IR_BR_OP) {
            if (t->at.succs[0].block == h) break;
            bb = t->at.succs[0].block;
            continue;
        }
        if (t->op != IR_COND_BR_OP || t->operand_count != 1 || n == 3) return false;
        IrInst *oob = t->operands[0]->def;
        if (!is_bi(oob, "cmp_uge_Int64")) return false;
        bb = t->at.succs[1].block;
        IrInst *br = bb->last;
        if (!br || br->op != IR_BR_OP || br->operand_count != 1) return false;
        IrInst *load = br->operands[0]->def;
        if (!load || load->block != bb || !dot_read(d, &n, load, oob)) return false;
    }
    if (n < 2 || bb == h || bb->last->operand_count != h->params.count || !map_outside(l, l->limit))
        return false;
    l->pre = h->preds.items[0] == bb ? h->preds.items[1] : h->preds.items[0];
    IrInst *entry = l->pre->last;
    if (!entry || entry->op != IR_BR_OP || entry->operand_count != h->params.count ||
        !ir_dominates(dom, l->pre, h)) return false;
    l->start = entry->operands[0];
    IrValue *inc;
    int64_t step;
    if (!map_bias(l, map_add(bb->last->operands[0]), &inc) || !is_int_lit(inc, &step) || step != 1)
        return false;
    /* The input loads must never observe an intermediate sum. Accept
     * one balanced read-modify-write of a private scalar in lieu of a phi. */
    if (!acc) {
        if (n != 2 || !l->store) return false;
        IrValue *addr = l->store->operands[1];
        IrInst *access = addr->def, *end = l->store->next;
        if (!access || access->op != IR_BEGIN_ACCESS_OP || access->at.number != IR_ACCESS_MODIFY ||
            (access->at.flags & IR_F_DYNAMIC) || addr->uses != 3 || access->block != l->store->block ||
            !end || end->op != IR_END_ACCESS_OP || end->operands[0] != addr) return false;
        d->slot = access->operands[0];
        if (!map_outside(l, d->slot) || !dot_private_sum(h->func, d->slot)) return false;
        for (IrInst *i = access->next; i != l->store; i = i->next) {
            if (i->op == IR_LOAD_OP && i->operands[0] == addr && (i->at.flags & IR_F_TRIVIAL)) {
                acc = i->results[0];
                ptrset_add(l->arena, &l->reads, i);
                break;
            }
        }
        if (!acc) return false;
        ptrset_add(l->arena, &d->checked, access);
        ptrset_add(l->arena, &d->checked, end);
        ptrset_add(l->arena, &d->checked, l->store);
    }
    IrValue *next = d->slot ? l->store->operands[0] : bb->last->operands[1];
    l->lane = acc->ty;
    if (!is_fp_builtin_ty(l->lane, NULL)) {
        if (!is_fp_struct_ty(l->m->cx, l->lane, NULL, &d->sum_field) ||
            !next->def || next->def->op != IR_STRUCT_OP || next->def->operand_count != 1) return false;
        next = next->def->operands[0];
        l->lane = next->ty;
    }
    bool wide = is_builtin_ty(l->lane, "FPIEEE64");
    IrInst *add = next->def;
    if (!is_bi(add, wide ? "fadd_FPIEEE64" : "fadd_FPIEEE32") ||
        dot_origin(l, add->operands[0]) != acc) return false;
    IrInst *mul = add->operands[1]->def;
    if (!is_bi(mul, wide ? "fmul_FPIEEE64" : "fmul_FPIEEE32")) return false;
    ptrset_add(l->arena, &l->matched, mul);
    ptrset_add(l->arena, &l->matched, add);
    for (unsigned k = 0; k < n; ++k) {
        DotRead *r = &d->inputs[k];
        if ((!map_outside(l, r->base) || !map_outside(l, r->count)) &&
            !dot_read_header(d, r, dom)) return false;
        const Ty *ty = r->value->ty;
        if (ty_is(ty, TY_NOMINAL)) {
            if (!find_single_field(l->m->cx, ty, &r->field)) return false;
            const GenSig *gen = h->func->generics;
            const TlInfo *info = tl_info(l->m->cx, ty, gen);
            const Ty *member = ty_of_member(l->m->cx, ty, r->field, gen);
            uint32_t offset, size = is_builtin_ty(member, "FPIEEE32") ? 4 : 8;
            if (!info || !info->fixed || !info->is.trivial || info->is.address_only || info->addressable ||
                info->size != size || info->stride != size ||
                !tl_field_offset(l->m->cx, ty, r->field, 0, gen, &offset) || offset) return false;
            ty = member;
        }
        if (ty == l->iv->ty && !d->indices) d->indices = r;
        else if (ty == l->lane && !d->linear && dot_offset(l, r, l->iv)) d->linear = r;
        else if (ty == l->lane && !d->table) d->table = r;
        else return false;
    }
    if (!d->linear || !d->table) return false;
    if (d->indices) {
        if (!dot_offset(l, d->indices, l->iv) || !dot_offset(l, d->table, d->indices->value)) return false;
    } else if (!dot_offset(l, d->table, l->iv)) return false;
    IrValue *a = dot_origin(l, mul->operands[0]), *b = dot_origin(l, mul->operands[1]);
    d->table_first = a == d->table->value;
    if (d->table_first) { IrValue *tmp = a; a = b; b = tmp; }
    DotRead *second = d->indices ? d->indices : d->table;
    l->shift = 3;
    return a == d->linear->value && b == d->table->value &&
           map_check(l, d->linear->bias, d->linear->count) &&
           map_check(l, second->bias, second->count) && dot_path_clean(d);
}

static IrValue *dot_pointer(IrB *b, const DotRead *r, IrValue *index) {
    IrValue *base = r->base;
    if (!base->is_addr) base = irb_cast(b, IR_POINTER_TO_ADDRESS_OP, base, r->value->ty);
    IrValue *addr = irb_index_addr(b, base, index);
    return irb_inst(b, IR_ADDRESS_TO_POINTER_OP, &addr, 1, NULL, NULL, 0)->results[0];
}

/* Several adjacent ordered products may share all but one index. Version
 * the outer loop at the first product, after its ordinary entry checks.
 * A failed proof still runs the checked single-product path. */
typedef struct DotWindows {
    IrValue *iv, *rows, *stride, *offset, *dest, *count, *slot, *slow;
    const Dcl *stride_field, *word_field;
    IrInst *latch;
    PtrSet headers;
} DotWindows;

static bool window_outside(const NatLoop *loop, IrValue *v) {
    return v && !is_in_loop(loop->in_loop, loop->header->func->block_count, value_def_block(v));
}

static bool window_arithmetic(const IrInst *i) {
    for (unsigned k = 0; k < i->result_count; ++k)
        if (i->results[k]->own == IR_OWNED) return false;
    switch (i->op) {
    case IR_INTEGER_LITERAL_OP: case IR_FLOAT_LITERAL_OP: case IR_STRUCT_OP:
    case IR_STRUCT_EXTRACT_OP: case IR_TUPLE_EXTRACT_OP: case IR_INDEX_RAW_POINTER_OP:
    case IR_POINTER_TO_ADDRESS_OP: case IR_FUNCTION_REF_OP: case IR_DEBUG_VALUE_OP:
        return true;
    case IR_BUILTIN_OP:
        return scalar_arithmetic(i) || is_bi(i, "inttoptr_RawPointer") || is_bi(i, "inttoptr_Word") ||
               is_bi(i, "ptrtoint_Int64") || is_bi(i, "castBitPatternFromBridgeObject") ||
               is_bi(i, "zextOrBitCast_Word_Int64");
    default: return false;
    }
}

/* Follow the row argument through a trivial wrapper and its forwarding
 * edge. No other arithmetic on the sliding index is interchangeable. */
static bool window_row(OneCx *cx, IrValue *v, IrValue *iv) {
    if (v == iv) return true;
    if (!v || !v->def || v->def->op != IR_STRUCT_EXTRACT_OP) return false;
    IrValue *box = v->def->operands[0];
    const Dcl *field;
    if (!find_single_field(cx, box->ty, &field) || field != v->def->at.decl) return false;
    if (!box->def && box->block->preds.count == 1) {
        IrInst *br = box->block->preds.items[0]->last;
        if (br->op != IR_BR_OP || box->index >= br->operand_count) return false;
        box = br->operands[box->index];
    }
    return box->def && box->def->op == IR_STRUCT_OP && box->def->operand_count == 1 &&
           box->def->operands[0] == iv;
}

/* The prefix can include a native count diamond. Require its ordinary arm
 * on the first row and show that every input to that arm stays invariant.
 * Remember every header word read so the output guard can exclude aliases. */
static bool window_prefix(IndexedDot *d, DotWindows *w, NatLoop *outer, IrDom *dom) {
    MapLoop *l = &d->loop;
    IrBlock *bb = outer->header;
    IrValue *slot = NULL, *borrow = NULL;
    PtrSet varying = {0};
    ptrset_add(l->arena, &varying, w->iv);
    for (unsigned depth = 0; ; ++depth) {
        if (depth >= 16 || !bb->last || !is_in_loop(outer->in_loop, bb->func->block_count, bb)) return false;
        for (IrInst *i = bb->first; i != bb->last; i = i->next) {
            bool varies = false;
            for (unsigned k = 0; k < i->operand_count; ++k)
                varies |= ptrset_has(&varying, i->operands[k]);
            if (varies) {
                if (!window_arithmetic(i)) return false;
                for (unsigned k = 0; k < i->result_count; ++k) ptrset_add(l->arena, &varying, i->results[k]);
                continue;
            }
            if (window_arithmetic(i)) continue;
            if (i->op == IR_ALLOC_STACK_OP && !slot && i->results[0]->uses == 2) {
                const Ty *ty = i->results[0]->ty;
                LfpArrChain fields;
                if (!ty_is(ty, TY_NOMINAL) || ty->as.nominal.arg_count != 1 ||
                    !resolve_lfp_arr_chain(l->m->cx, bb->func->generics, ty,
                                           ty->as.nominal.args[0], &fields)) return false;
                slot = i->results[0];
                continue;
            }
            if (i->op == IR_STORE_BORROW_OP && !borrow && slot && i->operands[1] == slot) {
                borrow = i->results[0];
                continue;
            }
            if (i->op == IR_ADDRESS_TO_POINTER_OP && i->operands[0] == borrow &&
                i->results[0]->uses == 1 && i->next->op == IR_POINTER_TO_ADDRESS_OP &&
                i->next->operands[0] == i->results[0] && i->next->results[0]->uses == 1 &&
                is_builtin_ty(i->next->results[0]->ty, "Word") &&
                i->next->next->op == IR_LOAD_OP && (i->next->next->at.flags & IR_F_TRIVIAL) &&
                i->next->next->operands[0] == i->next->results[0]) {
                i = i->next->next;
                continue;
            }
            if (i->op == IR_END_BORROW_OP && i->operands[0] == borrow) { borrow = NULL; continue; }
            if (i->op == IR_DEALLOC_STACK_OP && !borrow && i->operands[0] == slot) { slot = NULL; continue; }
            if (i->op != IR_LOAD_OP || !(i->at.flags & IR_F_TRIVIAL) ||
                (!is_builtin_ty(i->results[0]->ty, "Int64") && !is_builtin_ty(i->results[0]->ty, "Word")))
                return false;
            IrInst *addr = i->operands[0]->def;
            if (!addr || addr->op != IR_POINTER_TO_ADDRESS_OP) return false;
            IrInst *idx = addr->operands[0]->def;
            int64_t n;
            if (!idx || idx->op != IR_INDEX_RAW_POINTER_OP ||
                !is_int_lit(idx->operands[1], &n) || n != k_array_count_offset) return false;
            IrInst *ptr = idx->operands[0]->def;
            if (!is_bi(ptr, "inttoptr_RawPointer") && !is_bi(ptr, "inttoptr_Word")) return false;
            IrInst *mask = ptr->operands[0]->def;
            if ((!is_bi(mask, "and_Int64") && !is_bi(mask, "and_Word")) ||
                !is_int_lit(mask->operands[1], &n) || n != k_bridge_ptr_mask ||
                (!is_builtin_ty(mask->operands[0]->ty, "Int64") &&
                 !is_builtin_ty(mask->operands[0]->ty, "Word")) ||
                !ir_dominates(dom, value_def_block(mask->operands[0]), l->pre)) return false;
            ptrset_add(l->arena, &w->headers, mask->operands[0]);
        }
        if (bb == l->pre) break;
        IrInst *t = bb->last;
        unsigned arm = 0;
        if (t->op == IR_COND_BR_OP && !w->slow && t->operand_count == 1 &&
            !ptrset_has(&varying, t->operands[0]) && ir_dominates(dom, bb, l->pre)) {
            w->slow = t->operands[0];
            arm = 1;
        } else if (t->op != IR_BR_OP) return false;
        IrSucc edge = t->at.succs[arm];
        bb = edge.block;
        for (unsigned k = 0; k < edge.count; ++k)
            if (ptrset_has(&varying, t->operands[edge.first + k]))
                ptrset_add(l->arena, &varying, bb->params.items[k]);
    }
    if (slot || borrow || ptrset_has(&varying, l->limit) || ptrset_has(&varying, l->start) ||
        ptrset_has(&varying, l->pre->last->operands[1])) return false;
    for (unsigned k = 0; k < 3; ++k) {
        DotRead *r = &d->inputs[k];
        if (r->header.arr_root && !window_outside(outer, r->header.arr_root)) return false;
        if (ptrset_has(&varying, r->base) || ptrset_has(&varying, r->count) ||
            (r != d->indices && ptrset_has(&varying, r->bias))) return false;
    }
    return true;
}

/* Match the two checked operations in row * stride + offset. A separate
 * trap is redundant only when it checks those same ordered operands. */
static bool window_trap(IrInst *i, IrInst *mul, IrInst *add) {
    IrInst *flag = i->operands[0]->def;
    if (!flag || flag->op != IR_TUPLE_EXTRACT_OP || flag->at.index != 1) return false;
    IrInst *op = flag->operands[0]->def;
    IrInst *match = is_bi(op, "smul_with_overflow_Int64") ? mul :
                    is_bi(op, "sadd_with_overflow_Int64") ? add : NULL;
    int64_t n;
    return match && op->operands[0] == match->operands[0] && op->operands[1] == match->operands[1] &&
           is_int_lit(op->operands[2], &n) && n == 0;
}

static bool window_output(IndexedDot *d, DotWindows *w, NatLoop *outer, IrBlock *write, IrBlock *fast) {
    MapLoop *l = &d->loop;
    IrInst *bad = write->last->operands[0]->def;
    if (!is_bi(bad, "cmp_uge_Int64")) return false;
    IrValue *idx = bad->operands[0];
    IrInst *add = idx->def;
    if (!is_bi(add, "add_Int64")) return false;
    IrInst *mul = add->operands[0]->def;
    if (!is_bi(mul, "mul_Int64") || mul->operands[0] != d->indices->bias) return false;
    w->offset = add->operands[1];
    w->count = bad->operands[1];
    w->stride = mul->operands[1];
    if (!window_outside(outer, w->offset) || !window_outside(outer, w->count)) return false;
    IrInst *read = NULL;
    if (!window_outside(outer, w->stride)) {
        IrInst *field = w->stride->def;
        if (!field || field->op != IR_STRUCT_EXTRACT_OP ||
            !find_single_field(l->m->cx, field->operands[0]->ty, &w->word_field) ||
            field->at.decl != w->word_field) return false;
        read = field->operands[0]->def;
        const Dcl *path[4];
        uint32_t n;
        if (!read || read->op != IR_LOAD_OP || read->block != write || !(read->at.flags & IR_F_TRIVIAL) ||
            !record_field_chain_addr(read->operands[0], &w->slot, path, &n) || n != 1 ||
            !window_outside(outer, w->slot)) return false;
        w->stride_field = path[0];
    }
    IrBlock *path[] = {write, fast, w->latch->block};
    IrValue *scopes[4];
    unsigned depth = 0;
    for (unsigned j = 0; j < 3; ++j) {
        if (path[j]->params.count) return false;
        for (IrInst *i = path[j]->first; i != path[j]->last; i = i->next) {
            if (i == read || window_arithmetic(i)) continue;
            switch (i->op) {
            case IR_BEGIN_ACCESS_OP:
                if (depth == 4 || (i->at.flags & IR_F_DYNAMIC) ||
                    (i->at.number != IR_ACCESS_READ && i->at.number != IR_ACCESS_MODIFY) ||
                    i->operands[0] != (depth ? scopes[depth - 1] : w->slot)) return false;
                scopes[depth++] = i->results[0];
                break;
            case IR_END_ACCESS_OP:
                if (!depth || i->operands[0] != scopes[--depth]) return false;
                break;
            case IR_LOAD_OP: {
                /* A previously hoisted output check may leave an unused
                 * buffer word read. Accept only a field of the same slot. */
                IrInst *addr = i->operands[0]->def;
                if (!w->slot || !(i->at.flags & IR_F_TRIVIAL) || !addr ||
                    addr->op != IR_POINTER_TO_ADDRESS_OP || !is_builtin_ty(i->results[0]->ty, "Int64"))
                    return false;
                IrInst *cast = addr->operands[0]->def;
                IrValue *root;
                const Dcl *fields[4];
                uint32_t n;
                if (!cast || cast->op != IR_ADDRESS_TO_POINTER_OP ||
                    !record_field_chain_addr(cast->operands[0], &root, fields, &n) || root != w->slot)
                    return false;
                break;
            }
            case IR_COND_FAIL_OP:
                if (!window_trap(i, mul, add)) return false;
                break;
            case IR_STORE_OP: {
                if (w->dest || i->block != fast || i->operands[0] != l->head->params.items[1] ||
                    !(i->at.flags & IR_F_TRIVIAL)) return false;
                IrInst *pos = i->operands[1]->def;
                if (!pos || pos->op != IR_INDEX_ADDR_OP || pos->operands[1] != idx) return false;
                IrInst *cast = pos->operands[0]->def;
                if (!cast || cast->op != IR_POINTER_TO_ADDRESS_OP) return false;
                w->dest = cast->operands[0];
                if (!window_outside(outer, w->dest)) return false;
                MapLoop layout = {.m = l->m, .head = l->head, .lane = l->lane,
                                  .shift = is_builtin_ty(l->lane, "FPIEEE64") ? 3u : 2u};
                if (!map_layout(&layout, i->operands[1]->ty)) return false;
                break;
            }
            case IR_STRUCT_ELEMENT_ADDR_OP: case IR_ADDRESS_TO_POINTER_OP: case IR_INDEX_ADDR_OP:
                break;
            default: return false;
            }
        }
    }
    return w->dest && !depth;
}

static bool match_windows(IndexedDot *d, DotWindows *w, IrDom *dom) {
    MapLoop *l = &d->loop;
    IrFunc *f = l->head->func;
    if (!d->indices || !d->indices->bias || f->block_count + 24 >= LFP_MAX_BLOCKS) return false;
    IrBlock *write = l->head->last->at.succs[1].block;
    if (!write->last || write->last->op != IR_COND_BR_OP || write->last->operand_count != 1) return false;
    IrBlock *fast = write->last->at.succs[1].block;
    if (!fast->last || fast->last->op != IR_BR_OP || fast->last->operand_count) return false;
    IrBlock *back = fast->last->at.succs[0].block;
    IrInst *t = back->last;
    if (!t || t->op != IR_COND_BR_OP || t->at.succs[0].count != 1) return false;
    IrBlock *head = t->at.succs[0].block;
    if (head->preds.count != 2 || head->params.count != 1 ||
        !ir_dominates(dom, head, l->pre) || !ir_dominates(dom, head, back)) return false;
    w->iv = head->params.items[0];
    w->latch = t;
    IrInst *test = t->operands[0]->def;
    IrValue *next = t->operands[t->at.succs[0].first];
    int64_t n;
    if (!is_bi(test, "cmp_slt_Int64") || test->operands[0] != next ||
        !is_bi(next->def, "add_Int64") || next->def->operands[0] != w->iv ||
        !is_int_lit(next->def->operands[1], &n) || n != 1 ||
        !window_row(l->m->cx, d->indices->bias, w->iv)) return false;
    w->rows = test->operands[1];
    NatLoop loops[LFP_MAX_LOOPS], *outer = NULL;
    uint32_t count = collect_loops(f, l->arena, dom, loops, LFP_MAX_LOOPS);
    for (uint32_t k = 0; k < count; ++k)
        if (loops[k].header == head) outer = &loops[k];
    if (!outer || !window_outside(outer, w->rows) ||
        is_in_loop(outer->in_loop, f->block_count, t->at.succs[1].block) ||
        !window_output(d, w, outer, write, fast) || !window_prefix(d, w, outer, dom)) return false;

    /* The fast exit bypasses all loop-carried values but the output stores. */
    for (unsigned k = 0; k < t->at.succs[1].count; ++k)
        if (!window_outside(outer, t->operands[t->at.succs[1].first + k])) return false;
    for (unsigned j = 0; j < f->blocks.count; ++j) {
        IrBlock *bb = f->blocks.items[j];
        if (is_in_loop(outer->in_loop, f->block_count, bb)) continue;
        for (IrInst *i = bb->first; i; i = i->next)
            for (unsigned k = 0; k < i->operand_count; ++k)
                if (!window_outside(outer, i->operands[k])) return false;
    }
    return true;
}

static IrValue *window_check(IrB *b, IrValue *ok, const char *cmp, IrValue *a, IrValue *c) {
    return map_binary(b, "and_Int1", ok->ty, ok, map_binary(b, cmp, ok->ty, a, c));
}

static IrValue *window_disjoint(IrB *b, IrValue *ok, IrValue *dest, IrValue *span,
                                IrValue *src, IrValue *bytes) {
    IrValue *a = map_binary(b, "sub_Int64", dest->ty, dest, src);
    IrValue *z = map_binary(b, "sub_Int64", dest->ty, src, dest);
    ok = window_check(b, ok, "cmp_uge_Int64", a, bytes);
    return window_check(b, ok, "cmp_uge_Int64", z, span);
}

static void emit_windows(IrB *b, IndexedDot *d, DotWindows *w, IrValue *linear, IrValue *indices,
                         IrValue *table, IrValue *n, IrValue *room, IrValue *seed) {
    MapLoop *l = &d->loop;
    const Ty *word = n->ty, *bit = ty_builtin(b->m->cx, "Int1");
    bool wide = is_builtin_ty(l->lane, "FPIEEE64");
    IrValue *zero = irb_int(b, word, 0), *one = irb_int(b, word, 1);
    IrValue *max = irb_int(b, word, INT64_MAX >> 3), *shift = irb_int(b, word, wide ? 3 : 2);
    IrBlock *scalar = irb_block(b), *check = irb_block(b), *scan = irb_block(b);
    IrBlock *step = irb_block(b), *output = irb_block(b), *packed = irb_block(b);
    /* Enter only at row zero. Keep the ordinary single-row path cheap on a
     * failed guard and never rescan the suffix of a rejected interval. */
    IrValue *first = map_binary(b, "cmp_eq_Int64", bit, w->iv, zero);
    if (w->slow) first = window_check(b, first, "cmp_eq_Int1", w->slow, irb_int(b, bit, 0));
    irb_cond_br(b, first, check, scalar);
    irb_at(b, check);
    IrValue *ok = map_binary(b, "cmp_sge_Int64", bit, w->rows, irb_int(b, word, 8));
    ok = window_check(b, ok, "cmp_ule_Int64", w->rows, max);
    ok = window_check(b, ok, "cmp_ule_Int64", w->count, max);
    ok = window_check(b, ok, "cmp_ult_Int64", w->offset, w->count);
    IrValue *last = map_binary(b, "sub_Int64", word, w->rows, one);
    IrValue *limit = map_binary(b, "add_Int64", word, l->limit, last);
    ok = window_check(b, ok, "cmp_ule_Int64", limit, d->indices->count);
    ok = window_check(b, ok, "cmp_ule_Int64", limit, max);
    IrValue *length = map_binary(b, "add_Int64", word, n, last);
    IrValue *dst = emit_bi(b, "ptrtoint_Int64", word, &w->dest, 1);
    IrValue *span = map_binary(b, "shl_Int64", word, w->count, shift);
    IrValue *inputs[] = {linear, indices, table}, *sizes[] = {n, length, room};
    for (unsigned j = 0; j < 3; ++j) {
        IrValue *addr = emit_bi(b, "ptrtoint_Int64", word, &inputs[j], 1);
        IrValue *bytes = map_binary(b, "shl_Int64", word, sizes[j], j == 1 ? irb_int(b, word, 3) : shift);
        ok = window_disjoint(b, ok, dst, span, addr, bytes);
    }
    for (unsigned k = 0; k < w->headers.items.count; ++k) {
        IrValue *bits = (IrValue *)w->headers.items.items[k];
        if (bits->ty != word) bits = emit_bi(b, "zextOrBitCast_Word_Int64", word, &bits, 1);
        IrValue *base = map_binary(b, "and_Int64", word, bits, irb_int(b, word, k_bridge_ptr_mask));
        IrValue *addr = map_binary(b, "add_Int64", word, base, irb_int(b, word, k_array_count_offset));
        ok = window_disjoint(b, ok, dst, span, addr, irb_int(b, word, 8));
    }
    /* Validate the union of the index windows before any stores. A negative
     * or out-of-range offset returns to the ordered partial-product loop. */
    IrValue *list = irb_cast(b, IR_POINTER_TO_ADDRESS_OP, indices, word);
    IrValue *k = irb_param(b, scan, word, false, IR_NONE);
    IrSucc enter[] = {{scan, 1, 1}, {scalar, 2, 0}};
    irb_inst(b, IR_COND_BR_OP, (IrValue *[]){ok, zero}, 2,
             &(IrAttrs){.succs = enter, .succ_count = 2}, NULL, 0);
    irb_at(b, scan);
    IrValue *idx = irb_load(b, irb_index_addr(b, list, k), IR_F_TRIVIAL);
    irb_cond_br(b, map_binary(b, "cmp_ult_Int64", bit, idx, room), step, scalar);
    irb_at(b, step);
    IrValue *next = map_binary(b, "add_Int64", word, k, one);
    IrValue *more = map_binary(b, "cmp_ult_Int64", bit, next, length);
    IrSucc back[] = {{scan, 1, 1}, {output, 2, 0}};
    irb_inst(b, IR_COND_BR_OP, (IrValue *[]){more, next}, 2,
             &(IrAttrs){.succs = back, .succ_count = 2}, NULL, 0);
    irb_at(b, output);
    IrValue *stride = w->stride;
    if (w->slot) {
        IrValue *r = irb_begin_access(b, w->slot, IR_ACCESS_READ, false);
        IrValue *field = irb_field(b, irb_field(b, r, w->stride_field), w->word_field);
        stride = irb_load(b, field, IR_F_TRIVIAL);
        IrValue *ptr = irb_inst(b, IR_ADDRESS_TO_POINTER_OP, &field, 1, NULL, NULL, 0)->results[0];
        IrValue *addr = emit_bi(b, "ptrtoint_Int64", word, &ptr, 1);
        irb_end_access(b, r);
        ok = window_disjoint(b, ok, dst, span, addr, irb_int(b, word, 8));
    }
    const Ty *pair = ty_tuple(b->m->cx, (TyElem[]){{.type = word}, {.type = bit}}, 2);
    IrValue *prod = emit_bi(b, "smul_with_overflow_Int64", pair,
                            (IrValue *[]){last, stride, irb_int(b, bit, 0)}, 3);
    IrValue *space = map_binary(b, "sub_Int64", word, w->count, w->offset);
    ok = window_check(b, ok, "cmp_sgt_Int64", stride, zero);
    ok = window_check(b, ok, "cmp_eq_Int1", irb_elem(b, prod, 1), irb_int(b, bit, 0));
    ok = window_check(b, ok, "cmp_ult_Int64", irb_elem(b, prod, 0), space);
    irb_cond_br(b, ok, packed, scalar);
    irb_at(b, packed);
    IrValue *off = map_binary(b, "shl_Int64", word, w->offset, shift);
    IrValue *out = irb_inst(b, IR_INDEX_RAW_POINTER_OP, (IrValue *[]){w->dest, off}, 2,
                            NULL, NULL, 0)->results[0];
    IrValue *bytes = map_binary(b, "shl_Int64", word, stride, shift);
    const Ty *shape = ty_tuple(b->m->cx, (TyElem[]){{.type = word}, {.type = word},
                                                   {.type = word}, {.type = l->lane}}, 4);
    IrValue *state = irb_tuple(b, shape, (IrValue *[]){w->rows, n, bytes, seed}, 4);
    const char *name = one_printf(b->m->cx->arena, "rapid_fp_matvec_windows_%c_FPIEEE%u",
                                  d->table_first ? 'l' : 'r', wide ? 64u : 32u);
    irb_builtin(b, name, NULL, NULL, (IrValue *[]){linear, indices, table, out, state}, 5);
    IrSucc exit = w->latch->at.succs[1];
    irb_br(b, exit.block, w->latch->operands + exit.first, exit.count);
    irb_at(b, scalar);
}

/* A finished linear reduction has no remaining elements. When the
 * sum is in a private slot, bypass the final comparison if no loop
 * parameter or comparison result is needed along the exit edge. */
static bool dot_has_direct_exit(const MapLoop *l, IrDom *dom) {
    IrInst *t = l->head->last;
    IrBlock *first = l->path[0];
    if (t->at.number != IR_OPEN || t->operands[0]->uses != 1 ||
        t->at.succs[1].block == first || first->preds.count != 1 ||
        !ir_dominates(dom, first, l->path[l->length - 1])) return false;
    /* The exit cannot reach a body use without revisiting the header. */
    uint32_t uses = 1;
    for (unsigned k = 0; k < l->length; ++k) {
        for (IrInst *i = l->path[k]->first; i; i = i->next)
            for (unsigned j = 0; j < i->operand_count; ++j) uses += i->operands[j] == l->iv;
    }
    return uses == l->iv->uses;
}

static void emit_indexed_dot(IndexedDot *d, DotWindows *w) {
    MapLoop *l = &d->loop;
    for (unsigned k = 0; k < 3; ++k) {
        DotRead *r = &d->inputs[k];
        HoistGroup *g = &r->header;
        if (!g->arr_root) continue;
        l->pre = emit_array_header(l->m, l->head->func, l->pre, g, l->iv->ty,
                                   ty_builtin(l->m->cx, "Int1"), ty_builtin(l->m->cx, "RawPointer"));
        for (unsigned j = 0; j < l->nchecks; ++j)
            if (l->checks[j].count == r->count) l->checks[j].count = g->hoisted_count;
        r->base = g->hoisted_base;
        r->count = g->hoisted_count;
    }
    IrInst *br = l->pre->last;
    IrValue *seed = d->slot ? NULL : br->operands[1];
    const Ty *word = l->iv->ty, *bit = ty_builtin(l->m->cx, "Int1");
    bool wide = is_builtin_ty(l->lane, "FPIEEE64");
    IrB b = {.m = l->m, .f = l->head->func, .block = l->pre, .loc = br->loc, .implicit = true};
    IrBlock *fast = irb_block(&b);
    ir_remove(br);
    IrValue *n = map_binary(&b, "sub_Int64", word, l->limit, l->start);
    IrValue *ok = map_interval(l, b, l->start, l->limit, n, 1);
    if (!d->indices) {
        unsigned argc = d->slot ? 1 : 2;
        IrSucc enter[] = {{fast, 1, 0}, {l->head, 1, argc}};
        irb_inst(&b, IR_COND_BR_OP, (IrValue *[]){ok, l->start, seed}, 1 + argc,
                 &(IrAttrs){.succs = enter, .succ_count = 2}, NULL, 0);
        irb_at(&b, fast);
        IrValue *ptr[2];
        for (unsigned k = 0; k < 2; ++k) {
            DotRead *r = k ? d->table : d->linear;
            IrValue *idx = r->bias ? map_binary(&b, "add_Int64", word, l->start, r->bias) : l->start;
            ptr[d->table_first ? 1 - k : k] = dot_pointer(&b, r, idx);
        }
        if (d->slot) seed = irb_load(&b, d->slot, IR_F_TRIVIAL);
        IrValue *old = d->sum_field ? irb_field(&b, seed, d->sum_field) : seed;
        const char *name = wide ? "rapid_fp_dot_FPIEEE64" : "rapid_fp_dot_FPIEEE32";
        IrValue *sum = emit_bi(&b, name, l->lane, (IrValue *[]){ptr[0], ptr[1], n, old}, 4);
        if (d->sum_field) sum = irb_struct(&b, seed->ty, &sum, 1);
        if (d->slot) irb_store(&b, sum, d->slot, IR_F_TRIVIAL);
        if (d->direct_exit)
            irb_br(&b, l->head->last->at.succs[1].block, NULL, 0);
        else
            irb_br(&b, l->head, (IrValue *[]){l->limit, sum}, argc);
        return;
    }
    IrValue *base = d->table->bias ? d->table->bias : irb_int(&b, word, 0);
    IrValue *count = d->table->count;
    IrValue *valid = map_binary(&b, "cmp_ule_Int64", bit, count, irb_int(&b, word, INT64_MAX >> 3));
    ok = map_binary(&b, "and_Int1", bit, ok, valid);
    ok = map_binary(&b, "and_Int1", bit, ok, map_binary(&b, "cmp_ult_Int64", bit, base, count));
    IrSucc entry[] = {{fast, 1, 0}, {l->head, 1, 2}};
    irb_inst(&b, IR_COND_BR_OP, (IrValue *[]){ok, l->start, seed}, 3,
             &(IrAttrs){.succs = entry, .succ_count = 2}, NULL, 0);

    irb_at(&b, fast);
    IrValue *x = l->start, *y = l->start;
    if (d->linear->bias) x = map_binary(&b, "add_Int64", word, x, d->linear->bias);
    if (d->indices->bias) y = map_binary(&b, "add_Int64", word, y, d->indices->bias);
    IrValue *linear = dot_pointer(&b, d->linear, x);
    IrValue *indices = dot_pointer(&b, d->indices, y);
    IrValue *table = dot_pointer(&b, d->table, base);
    IrValue *room = map_binary(&b, "sub_Int64", word, count, base);
    IrValue *old = d->sum_field ? irb_field(&b, seed, d->sum_field) : seed;
    if (w) emit_windows(&b, d, w, linear, indices, table, n, room, old);
    const Ty *args = ty_tuple(l->m->cx, (TyElem[]){{.type = word}, {.type = word}, {.type = l->lane}}, 3);
    const Ty *result = ty_tuple(l->m->cx, (TyElem[]){{.type = word}, {.type = l->lane}}, 2);
    IrValue *state = irb_tuple(&b, args, (IrValue *[]){n, room, old}, 3);
    const char *name = one_printf(l->m->cx->arena, "rapid_fp_dot_indexed_%c_FPIEEE%u",
                                  d->table_first ? 'l' : 'r', wide ? 64u : 32u);
    IrValue *v = irb_builtin(&b, name, NULL, result, (IrValue *[]){linear, indices, table, state}, 4);
    /* The original header handles both the end test and a possible
     * exception. Re-enter it with the first index still to be evaluated. */
    IrValue *resume = map_binary(&b, "sub_Int64", word, l->limit, irb_elem(&b, v, 0));
    IrValue *sum = irb_elem(&b, v, 1);
    if (d->sum_field) sum = irb_struct(&b, seed->ty, &sum, 1);
    irb_br(&b, l->head, (IrValue *[]){resume, sum}, 2);
}

static bool version_indexed_dots(IrModule *m, IrFunc *f, Arena *arena) {
    if (m->cx->options->debug_variables || f->blocks.count < 4 || f->block_count >= LFP_MAX_BLOCKS)
        return false;
    IrDom *dom = NULL;
    ONE_VEC(IndexedDot *) dots = {0};
    for (uint32_t k = 1; k < f->blocks.count && dots.count < LFP_MAX_HOISTED; ++k) {
        IrBlock *h = f->blocks.items[k];
        if ((h->params.count != 1 && h->params.count != 2) || h->preds.count != 2 ||
            !is_bi(h->first, "cmp_slt_Int64")) continue;
        if (!dom) dom = ir_dom(f, arena);
        if (!dom) return false;
        IndexedDot *d = ONE_NEW(arena, IndexedDot);
        d->loop = (MapLoop){.m = m, .arena = arena, .head = h};
        if (!match_indexed_dot(d, dom)) continue;
        d->direct_exit = d->slot && dot_has_direct_exit(&d->loop, dom);
        *ONE_PUSH(arena, &dots) = d;
    }
    DotWindows windows = {0};
    bool sliding = dots.count == 1 && match_windows(dots.items[0], &windows, dom);
    for (uint32_t k = 0; k < dots.count; ++k)
        emit_indexed_dot(dots.items[k], sliding ? &windows : NULL);
    return dots.count != 0;
}

/* For a zero-based loop over equally spaced streams, one interval proof
 * covers all checked products, offsets and bounds. The fast loop keeps
 * element order, including when input and output streams overlap. */
typedef struct StridedProduct {
    MapLoop loop;
    IrValue *counter, *stride, *scalar, *invariant;
    IrInst *step;
    uint32_t broadcast;
    bool fold, subtract;
} StridedProduct;

static IrInst *stride_mul(IrValue *v) {
    IrInst *i = v->def;
    if (is_bi(i, "mul_Int64")) return i;
    if (!i || i->op != IR_TUPLE_EXTRACT_OP || i->at.index != 0) return NULL;
    i = i->operands[0]->def;
    return is_bi(i, "smul_with_overflow_Int64") ? i : NULL;
}

static bool strided_stream(StridedProduct *p, IrValue *addr, uint32_t stream) {
    MapLoop *l = &p->loop;
    IrInst *at = addr->def;
    if (!at || at->op != IR_INDEX_ADDR_OP || !map_layout(l, addr->ty)) return false;
    IrInst *cast = at->operands[0]->def;
    if (!cast || cast->op != IR_POINTER_TO_ADDRESS_OP) return false;
    IrValue *idx = at->operands[1], *bias = NULL;
    IrInst *add = map_add(idx), *mul = stride_mul(idx);
    if (add) {
        mul = stride_mul(add->operands[0]);
        bias = add->operands[mul ? 1 : 0];
        if (!mul) mul = stride_mul(add->operands[1]);
        if (!map_invariant(l, bias)) return false;
        ptrset_add(l->arena, &l->matched, add);
    }
    if (!mul) return false;
    IrValue *iv = mul->operands[0], *stride = mul->operands[1];
    if (dot_origin(l, iv) != l->iv) { iv = mul->operands[1]; stride = mul->operands[0]; }
    if (dot_origin(l, iv) != l->iv || !map_invariant(l, stride) ||
        (p->stride && p->stride != stride)) return false;
    p->stride = stride;
    ptrset_add(l->arena, &l->matched, mul);
    l->streams[stream] = (MapStream){.base = cast->operands[0], .bias = bias};
    if (!map_outside(l, cast->operands[0]))
        return map_storage(l, &l->streams[stream].base, idx, bias, addr->ty, stream == 3);
    bool checked = false;
    for (uint32_t j = 0; j < l->length && l->path[j] != at->block; ++j) {
        IrInst *t = l->path[j]->last;
        if (t->op != IR_COND_BR_OP) continue;
        IrInst *cmp = t->operands[0]->def;
        if (cmp == l->unique || cmp->operands[0] != idx) continue;
        if (!map_invariant(l, cmp->operands[1]) || !map_check(l, bias, cmp->operands[1]))
            return false;
        ptrset_add(l->arena, &l->matched, cmp);
        checked = true;
    }
    return checked;
}

/* The successful path may only advance the counter, read its inputs and
 * perform one store. Every skipped exception must refer to the exact
 * checked operation whose value was used in a validated address. */
static bool strided_clean(StridedProduct *p) {
    MapLoop *l = &p->loop;
    for (uint32_t j = 0; j < l->length; ++j) {
        IrBlock *bb = l->path[j];
        if (bb->last->op == IR_COND_BR_OP && !ptrset_has(&l->matched, bb->last->operands[0]->def))
            return false;
        for (IrInst *i = bb->first; i != bb->last; i = i->next) {
            if (i == p->step || map_clean(l, i) || map_guard_op(l, i) ||
                (i->op == IR_COND_FAIL_OP && ptrset_has(&l->matched, i))) continue;
            if (i->op != IR_COND_FAIL_OP) return false;
            IrInst *flag = i->operands[0]->def;
            if (!flag || flag->op != IR_TUPLE_EXTRACT_OP || flag->at.index != 1) return false;
            IrInst *arith = flag->operands[0]->def;
            if ((!is_bi(arith, "smul_with_overflow_Int64") &&
                 !is_bi(arith, "sadd_with_overflow_Int64")) || !ptrset_has(&l->matched, arith))
                return false;
        }
    }
    return true;
}

static bool strided_path(StridedProduct *p, IrDom *dom) {
    MapLoop *l = &p->loop;
    IrBlock *h = l->head;
    IrInst *load = h->first, *cmp = load->next, *test = h->last;
    if (!(load->at.flags & IR_F_TRIVIAL) || !is_bi(cmp, "cmp_slt_Int64") || cmp->next != test ||
        cmp->operands[0] != load->results[0] || test->op != IR_COND_BR_OP ||
        test->operand_count != 1 || test->operands[0] != cmp->results[0]) return false;
    l->tail = test;
    p->counter = load->operands[0];
    if (!is_local_alloc(p->counter)) return false;
    l->iv = load->results[0];
    l->limit = cmp->operands[1];
    IrBlock *bb = test->at.succs[0].block;
    while (bb != h) {
        if (l->length == sizeof l->path / sizeof l->path[0] || !ir_dominates(dom, h, bb) ||
            bb->params.count > 1 || (bb->params.count && bb->params.items[0]->own != IR_NONE))
            return false;
        l->path[l->length++] = bb;
        for (IrInst *i = bb->first; i; i = i->next) {
            if (i->op != IR_STORE_OP) continue;
            if (!(i->at.flags & IR_F_TRIVIAL)) return false;
            if (i->operands[1] == p->counter) {
                IrInst *next = i->operands[0]->def;
                int64_t n;
                if (p->step || !is_bi(next, "add_Int64") || next->operands[0] != l->iv ||
                    !is_int_lit(next->operands[1], &n) || n != 1) return false;
                p->step = i;
            } else {
                if (l->store) return false;
                l->store = i;
            }
        }
        IrInst *br = bb->last;
        if (br->op == IR_BR_OP) bb = br->at.succs[0].block;
        else if (br->op == IR_COND_BR_OP && br->operand_count == 1 &&
                 is_bi(br->operands[0]->def, "cmp_uge_Int64")) bb = br->at.succs[1].block;
        else if (br->op == IR_COND_BR_OP && br->operand_count == 1 &&
                 map_unique_edge(l, br)) bb = br->at.succs[0].block;
        else return false;
    }
    if (!p->step || !l->store || !map_outside(l, l->limit) || !map_outside(l, p->counter))
        return false;
    IrBlock *back = l->path[l->length - 1];
    l->pre = h->preds.items[h->preds.items[0] == back ? 1 : 0];
    return l->pre->last->op == IR_BR_OP && !ir_dominates(dom, h, l->pre);
}

static bool match_strided_product(StridedProduct *p, IrDom *dom) {
    if (!strided_path(p, dom)) return false;
    MapLoop *l = &p->loop;
    IrValue *dst = l->store->operands[1], *value = l->store->operands[0];
    if (value->def && value->def->op == IR_STRUCT_OP && value->def->operand_count == 1)
        value = value->def->operands[0];
    l->lane = value->ty;
    uint32_t bytes;
    if (!is_fp_builtin_ty(l->lane, &bytes)) return false;
    l->shift = bytes == 8 ? 3 : 2;
    IrInst *add = value->def;
    p->subtract = is_bi(add, bytes == 8 ? "fsub_FPIEEE64" : "fsub_FPIEEE32");
    if (!map_layout(l, dst->ty) || map_outside(l, value) ||
        (!p->subtract && !is_bi(add, bytes == 8 ? "fadd_FPIEEE64" : "fadd_FPIEEE32"))) return false;
    IrInst *mul = add->operands[1]->def;
    if (!is_bi(mul, bytes == 8 ? "fmul_FPIEEE64" : "fmul_FPIEEE32") ||
        map_outside(l, mul->results[0])) return false;
    ptrset_add(l->arena, &l->matched, add);
    ptrset_add(l->arena, &l->matched, mul);
    IrValue *inputs[] = {add->operands[0], mul->operands[0], mul->operands[1]};
    for (uint32_t k = 0; k < 3; ++k) {
        if (map_invariant(l, inputs[k])) {
            if (p->scalar || p->invariant) return false;
            p->invariant = inputs[k];
            p->broadcast = k;
            continue;
        }
        IrValue *v = dot_origin(l, inputs[k]);
        if (!v || map_outside(l, v) || !v->def || v->def->op != IR_LOAD_OP ||
            !(v->def->at.flags & IR_F_TRIVIAL) || !map_layout(l, v->ty)) return false;
        ptrset_add(l->arena, &l->reads, v->def);
        IrValue *addr = v->def->operands[0];
        if (addr->def && addr->def->op == IR_BEGIN_ACCESS_OP) addr = addr->def->operands[0];
        if (is_local_alloc(addr)) {
            if (p->scalar || p->invariant || !map_outside(l, addr) ||
                (addr->ty != l->lane && !find_single_field(l->m->cx, addr->ty, &l->copy_field)))
                return false;
            p->scalar = addr;
            p->broadcast = k;
        } else if (!strided_stream(p, addr, k)) return false;
    }
    if (dst->def && dst->def->op == IR_BEGIN_ACCESS_OP) dst = dst->def->operands[0];
    p->fold = dst == p->scalar;
    if (p->fold ? p->broadcast != 0 : !strided_stream(p, dst, 3)) return false;
    if (l->nstorage && !p->fold && !l->unique) return false;
    l->nstreams = p->fold ? 3 : 4;
    return strided_clean(p) && dot_private_sum(l->head->func, p->counter) &&
           (!p->scalar || dot_private_sum(l->head->func, p->scalar));
}

static void emit_strided_product(StridedProduct *p) {
    MapLoop *l = &p->loop;
    IrB b = {.m = l->m, .f = l->head->func, .block = l->pre, .loc = l->store->loc, .implicit = true};
    IrBlock *start = irb_block(&b), *body = irb_block(&b), *done = irb_block(&b);
    ir_remove(l->pre->last);
    const Ty *word = l->iv->ty, *bit = ty_builtin(l->m->cx, "Int1");
    IrValue *zero = irb_int(&b, word, 0), *one = irb_int(&b, word, 1);
    IrValue *initial = irb_load(&b, p->counter, IR_F_TRIVIAL);
    IrValue *entry = map_binary(&b, "cmp_eq_Int64", bit, initial, zero);
    entry = map_binary(&b, "and_Int1", bit, entry, map_binary(&b, "cmp_sgt_Int64", bit, l->limit, zero));
    if (l->nstorage) {
        l->pre = irb_block(&b);
        irb_cond_br(&b, entry, l->pre, l->head);
        irb_at(&b, l->pre);
        irb_br(&b, l->head, NULL, 0);
        map_headers(l);
        ir_remove(l->pre->last);
        irb_at(&b, l->pre);
    }
    IrValue *stride = map_hoist(&b, l, p->stride);
    const Ty *pair = ty_tuple(l->m->cx, (TyElem[]){{.type = word}, {.type = bit}}, 2);
    IrValue *prod = emit_bi(&b, "smul_with_overflow_Int64", pair,
                             (IrValue *[]){l->limit, stride, irb_int(&b, bit, 0)}, 3);
    IrValue *span = irb_elem(&b, prod, 0);
    ptrset_add(l->arena, &l->traps, irb_elem(&b, prod, 1));
    /* Exclusive end of the actual indices. Padding after the final
     * element need not be accessible. */
    IrValue *last = map_binary(&b, "sub_Int64", word, span, stride);
    IrValue *end = map_binary(&b, "add_Int64", word, last, one);
    IrValue *ok = map_interval(l, b, zero, end, end, 1);
    if (!l->nstorage) ok = map_binary(&b, "and_Int1", bit, ok, entry);
    ok = map_binary(&b, "and_Int1", bit, ok, map_binary(&b, "cmp_sgt_Int64", bit, stride, zero));
    irb_cond_br(&b, ok, start, l->head);

    irb_at(&b, start);
    IrValue *base[4] = {0}, *inputs[3] = {0};
    for (uint32_t k = 0; k < l->nstreams; ++k) {
        if (!l->streams[k].base) continue;
        IrValue *raw = map_first(&b, l, &l->streams[k], zero);
        base[k] = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, raw, l->lane);
    }
    if (p->scalar) {
        IrValue *v = irb_load(&b, p->scalar, IR_F_TRIVIAL);
        inputs[p->broadcast] = l->copy_field ? irb_field(&b, v, l->copy_field) : v;
    }
    if (p->invariant) inputs[p->broadcast] = map_hoist(&b, l, p->invariant);
    irb_br(&b, body, (IrValue *[]){zero, inputs[0]}, p->fold ? 2 : 1);
    irb_at(&b, body);
    IrValue *iv = irb_param(&b, body, word, false, IR_NONE);
    if (p->fold) inputs[0] = irb_param(&b, body, l->lane, false, IR_NONE);
    for (uint32_t k = 0; k < 3; ++k)
        if (base[k]) inputs[k] = irb_load(&b, irb_index_addr(&b, base[k], iv), IR_F_TRIVIAL);
    bool wide = l->shift == 3;
    IrValue *mul = emit_bi(&b, wide ? "fmul_FPIEEE64" : "fmul_FPIEEE32", l->lane, inputs + 1, 2);
    const char *op = p->subtract ? (wide ? "fsub_FPIEEE64" : "fsub_FPIEEE32") :
                                   (wide ? "fadd_FPIEEE64" : "fadd_FPIEEE32");
    IrValue *v = map_binary(&b, op, l->lane, inputs[0], mul);
    if (!p->fold) irb_store(&b, v, irb_index_addr(&b, base[3], iv), IR_F_TRIVIAL);
    IrValue *next = map_binary(&b, "add_Int64", word, iv, stride);
    IrValue *more = map_binary(&b, "cmp_ult_Int64", bit, next, span);
    IrSucc edges[] = {{body, 1, p->fold ? 2u : 1u}, {done, p->fold ? 3u : 2u, 0}};
    irb_inst(&b, IR_COND_BR_OP, (IrValue *[]){more, next, v}, p->fold ? 3 : 2,
             &(IrAttrs){.succs = edges, .succ_count = 2}, NULL, 0);
    irb_at(&b, done);
    if (p->fold) {
        if (l->copy_field) v = irb_struct(&b, p->scalar->ty, &v, 1);
        irb_store(&b, v, p->scalar, IR_F_TRIVIAL);
    }
    irb_store(&b, l->limit, p->counter, IR_F_TRIVIAL);
    irb_br(&b, l->head, NULL, 0);
}

static bool version_strided_products(IrModule *m, IrFunc *f, Arena *arena) {
    if (m->cx->options->debug_variables || f->block_count >= LFP_MAX_BLOCKS) return false;
    IrDom *dom = NULL;
    ONE_VEC(StridedProduct) plans = {0};
    for (uint32_t k = 1; k < f->blocks.count && plans.count < LFP_MAX_HOISTED; ++k) {
        IrBlock *h = f->blocks.items[k];
        if (h->params.count || h->preds.count != 2 || !h->first || h->first->op != IR_LOAD_OP ||
            !is_bi(h->first->next, "cmp_slt_Int64")) continue;
        if (!dom) dom = ir_dom(f, arena);
        if (!dom) return false;
        StridedProduct p = {.loop = {.m = m, .head = h, .arena = arena}};
        if (match_strided_product(&p, dom)) *ONE_PUSH(arena, &plans) = p;
    }
    for (uint32_t k = 0; k < plans.count; ++k) emit_strided_product(&plans.items[k]);
    return plans.count != 0;
}

/* A modular reduction can change grouping without changing the low bits.
 * Accept only full-width integer lanes, possibly in a scalar wrapper. */
typedef struct IntLane {
    const Ty *type;
    const Dcl *field;
    uint32_t bytes;
} IntLane;

static bool int_lane(OneCx *cx, const Ty *ty, IntLane *lane) {
    lane->type = ty;
    lane->field = NULL;
    if (ty_is(ty, TY_NOMINAL)) {
        if (!find_single_field(cx, ty, &lane->field)) return false;
        lane->type = ty_of_member(cx, ty, lane->field, NULL);
    }
    if (is_builtin_ty(lane->type, "Int8")) lane->bytes = 1;
    else if (is_builtin_ty(lane->type, "Int16")) lane->bytes = 2;
    else if (is_builtin_ty(lane->type, "Int32")) lane->bytes = 4;
    else if (is_builtin_ty(lane->type, "Int64")) lane->bytes = 8;
    else return false;
    if (!lane->field) return true;
    const TlInfo *info = tl_info(cx, ty, NULL);
    uint32_t offset;
    return info && info->fixed && info->is.known && info->is.trivial && !info->is.address_only &&
           !info->addressable && info->size == lane->bytes && info->stride == lane->bytes &&
           tl_field_offset(cx, ty, lane->field, 0, NULL, &offset) && !offset;
}

static bool retry_scalar_element(OneCx *cx, const Ty *ty) {
    IntLane lane;
    return is_fp_struct_ty(cx, ty, NULL, NULL) || int_lane(cx, ty, &lane);
}

/* Check the two storage projections all the way down to the packed lanes.
 * The same byte size alone would also match padded or custom storage. */
static bool packed_layout(OneCx *cx, const Ty *vec, const Ty *elem, uint32_t *count) {
    if (!ty_is(vec, TY_NOMINAL) || vec->as.nominal.arg_count != 1 || vec->as.nominal.args[0] != elem)
        return false;
    const Dcl *storage, *value, *scalar;
    const char *format;
    uint32_t bytes;
    if (is_fp_struct_ty(cx, elem, &format, &scalar)) {
        bytes = is_swift_struct(elem, "Float") ? 4 : 8;
        const TlInfo *ti = tl_info(cx, elem, NULL);
        uint32_t offset;
        if (!ti || ti->size != bytes || ti->stride != bytes ||
            !tl_field_offset(cx, elem, scalar, 0, NULL, &offset) || offset) return false;
    } else {
        IntLane lane;
        if (!int_lane(cx, elem, &lane) || !lane.field) return false;
        bytes = lane.bytes;
        format = one_printf(cx->arena, "Int%u", bytes * 8);
        if (!is_swift_struct(elem, format) && !is_swift_struct(elem, one_printf(cx->arena, "U%s", format)) &&
            !(bytes == 8 && (is_swift_struct(elem, "Int") || is_swift_struct(elem, "UInt")))) return false;
    }
    if (!find_single_field(cx, vec, &storage)) return false;
    const Ty *box = ty_of_member(cx, vec, storage, NULL);
    if (!find_single_field(cx, box, &value)) return false;
    const Ty *raw = ty_of_member(cx, box, value, NULL);
    const TlInfo *info = tl_info(cx, vec, NULL);
    if (!info || !info->is.known || !info->fixed || !info->is.trivial || info->is.address_only ||
        info->addressable || info->stride != info->size || info->size % bytes) return false;
    uint32_t n = info->size / bytes;
    if (n < 2 || n > 64 || (n & (n - 1))) return false;
    char name[32];
    snprintf(name, sizeof name, "SIMD%u", n);
    if (!is_swift_struct(vec, name)) return false;
    snprintf(name, sizeof name, "Vec%ux%s", n, format);
    uint32_t off;
    if (!is_builtin_ty(raw, name) || !tl_field_offset(cx, vec, storage, 0, NULL, &off) || off ||
        !tl_field_offset(cx, box, value, 0, NULL, &off) || off) return false;
    *count = n;
    return true;
}

/* A complete slice of a contiguous buffer has the same bit pattern as the
 * packed lanes. Keep the generic initializer on length, bounds or nil failure. */
static bool lower_slice_load(IrModule *m, IrFunc *f, IrInst *call) {
    IrValue *dst = call->operands[1], *src = call->operands[2];
    IrInst *store = call->prev;
    if (!call->next || !dst->is_addr || !is_local_alloc(src) || !store || store->op != IR_STORE_OP ||
        !(store->at.flags & IR_F_TRIVIAL) || store->operands[1] != src ||
        !is_swift_struct(src->ty, "Slice") || src->ty->as.nominal.arg_count != 1) return false;
    OneCx *cx = m->cx;
    const Ty *buf_ty = src->ty->as.nominal.args[0];
    BufferFields fields = {0};
    uint32_t count;
    DclList d;
    if (!buffer_fields(cx, buf_ty, &fields) || !packed_layout(cx, dst->ty, fields.elem, &count) ||
        !dcl_fields(cx, ty_decl(src->ty), &d) || d.count != 3 ||
        !sv_eq_cstr(d.items[0]->name, "_startIndex") || !sv_eq_cstr(d.items[1]->name, "_endIndex") ||
        !sv_eq_cstr(d.items[2]->name, "_base")) return false;
    const Ty *index = ty_of_member(cx, buf_ty, fields.count, NULL);
    if (ty_of_member(cx, src->ty, d.items[0], NULL) != index ||
        ty_of_member(cx, src->ty, d.items[1], NULL) != index ||
        ty_of_member(cx, src->ty, d.items[2], NULL) != buf_ty) return false;

    IrB b = {.m = m, .f = f, .block = call->block, .loc = call->loc, .implicit = true};
    IrBlock *cont = split_block_at(&b, b.block, call->next);
    IrBlock *check = irb_block(&b), *fast = irb_block(&b), *slow = irb_block(&b);
    IrValue *ptr = irb_param(&b, fast, fields.ptr, false, IR_NONE);
    unlink_inst(call);
    IrValue *slice = store->operands[0], *buf = irb_field(&b, slice, d.items[2]);
    IrValue *lo = irb_field(&b, irb_field(&b, slice, d.items[0]), fields.word);
    IrValue *hi = irb_field(&b, irb_field(&b, slice, d.items[1]), fields.word);
    IrValue *limit = irb_field(&b, irb_field(&b, buf, fields.count), fields.word);
    const Ty *word = ty_builtin(cx, "Int64"), *flag = ty_builtin(cx, "Int1");
    IrValue *zero = irb_int(&b, word, 0), *n = irb_int(&b, word, count);
    IrValue *len = emit_bi(&b, "sub_Int64", word, (IrValue *[]){hi, lo}, 2);
    IrValue *exact = emit_bi(&b, "cmp_eq_Int64", flag, (IrValue *[]){len, n}, 2);
    IrValue *start = emit_bi(&b, "cmp_sge_Int64", flag, (IrValue *[]){lo, zero}, 2);
    IrValue *ordered = emit_bi(&b, "cmp_sge_Int64", flag, (IrValue *[]){hi, lo}, 2);
    IrValue *end = emit_bi(&b, "cmp_sle_Int64", flag, (IrValue *[]){hi, limit}, 2);
    IrValue *ok = emit_bi(&b, "and_Int1", flag, (IrValue *[]){exact, ordered}, 2);
    ok = emit_bi(&b, "and_Int1", flag, (IrValue *[]){ok, start}, 2);
    ok = emit_bi(&b, "and_Int1", flag, (IrValue *[]){ok, end}, 2);
    irb_cond_br(&b, ok, check, slow);
    irb_at(&b, check);
    irb_switch_enum(&b, irb_field(&b, buf, fields.position),
                    (IrCase[]){{.decl = fields.some}, {.decl = fields.none}}, (IrBlock *[]){fast, slow}, 2);
    irb_at(&b, fast);
    IrValue *base = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, irb_field(&b, ptr, fields.raw), fields.elem);
    IrValue *addr = irb_cast(&b, IR_UNCHECKED_ADDR_CAST_OP, irb_index_addr(&b, base, lo), dst->ty);
    irb_store(&b, irb_load(&b, addr, IR_F_TRIVIAL), dst, IR_F_TRIVIAL);
    irb_br(&b, cont, NULL, 0);
    irb_at(&b, slow);
    append_inst_raw(slow, call);
    irb_br(&b, cont, NULL, 0);
    return true;
}

/* Facts along one iteration of a positive, whole-vector stride. Under the
 * entry guard, 0 <= iv < limit and iv + width <= limit <= INT64_MAX.
 * Thus both checked additions succeed, and the range checks are true.
 * Unknown values may flow through dead projections, never into an effect,
 * a taken branch or an address used by the reduction. */
typedef enum ChunkFact {
    CF_NONE, CF_ZERO, CF_WIDTH, CF_IV, CF_NEXT, CF_LIMIT, CF_STEP, CF_TRUE, CF_DONE,
    CF_BUFFER, CF_COUNT_ADDR, CF_POS_ADDR, CF_POSITION, CF_POINTER, CF_RAW, CF_BASE,
    CF_INDEX, CF_PACKED_ADDR, CF_TEMP, CF_ACC_ADDR, CF_ACC, CF_DATA, CF_PRODUCT, CF_SUM
} ChunkFact;

typedef struct ChunkFold {
    IrValue *buf, *limit, *slot, *init, *temp;
    const Ty *raw;
    const Dcl *storage, *value;
    BufferFields fields;
    uint32_t width;
    uint8_t *facts;
    bool filled, updated;
} ChunkFold;

static ChunkFact chunk_fact(const ChunkFold *l, const IrValue *v) {
    int64_t n;
    if (is_int_lit(v, &n)) {
        if (!n) return CF_ZERO;
        if (is_builtin_ty(v->ty, "Int64") && n == l->width) return CF_WIDTH;
    }
    return (ChunkFact)l->facts[v->id];
}

static ChunkFact chunk_arith(const ChunkFold *l, const IrInst *i, ChunkFact a, ChunkFact b) {
    if (a == CF_IV && b == CF_WIDTH) {
        if (is_bi(i, "sadd_with_overflow_Int64")) return CF_STEP;
        if (is_bi(i, "add_Int64")) return CF_NEXT;
    }
    if (a == CF_IV && b == CF_NEXT && is_bi(i, "cmp_sgt_Int64")) return CF_ZERO;
    if (a == CF_IV && b == CF_ZERO && is_bi(i, "cmp_sge_Int64")) return CF_TRUE;
    if (a == CF_NEXT && b == CF_LIMIT) {
        if (is_bi(i, "cmp_sle_Int64")) return CF_TRUE;
        if (is_bi(i, "cmp_sge_Int64") || is_bi(i, "cmp_eq_Int64")) return CF_DONE;
    }
    if (is_bi(i, "and_Int1") && a == CF_TRUE && b == CF_TRUE) return CF_TRUE;
    if (is_bi(i, "or_Int1") && ((a == CF_ZERO && b == CF_DONE) || (b == CF_ZERO && a == CF_DONE)))
        return CF_DONE;
    if (i->result_count != 1 || i->results[0]->ty != l->raw || i->operand_count != 2) return CF_NONE;
    IrBuiltin op = ir_find_builtin(i->at.text);
    if (op == IR_BI_MUL && a == CF_DATA && b == CF_DATA) return CF_PRODUCT;
    if (op == IR_BI_ADD && ((a == CF_ACC && b == CF_PRODUCT) || (a == CF_PRODUCT && b == CF_ACC)))
        return CF_SUM;
    return CF_NONE;
}

static bool chunk_eval(ChunkFold *l, IrInst *i) {
    ChunkFact a = i->operand_count ? chunk_fact(l, i->operands[0]) : CF_NONE;
    ChunkFact b = i->operand_count >= 2 ? chunk_fact(l, i->operands[1]) : CF_NONE;
    ChunkFact r = CF_NONE;
    switch (i->op) {
    case IR_INTEGER_LITERAL_OP: return true;
    case IR_GLOBAL_INIT_ADDR_OP:
    case IR_GLOBAL_ADDR_OP:
        if (!l->buf->is_addr || i->op != l->buf->def->op ||
            i->at.global != l->buf->def->at.global) return false;
        r = CF_BUFFER;
        break;
    case IR_STRUCT_ELEMENT_ADDR_OP:
        if (a == CF_BUFFER && i->at.decl == l->fields.position) r = CF_POS_ADDR;
        if (a == CF_BUFFER && i->at.decl == l->fields.count) r = CF_COUNT_ADDR;
        if (a == CF_ACC_ADDR && (i->at.decl == l->storage || i->at.decl == l->value)) r = CF_ACC_ADDR;
        break;
    case IR_STRUCT_EXTRACT_OP:
        if (a == CF_BUFFER && i->at.decl == l->fields.position) r = CF_POSITION;
        if (a == CF_BUFFER && i->at.decl == l->fields.count) r = CF_LIMIT;
        if (a == CF_POINTER && i->at.decl == l->fields.raw) r = CF_RAW;
        if (i->at.decl == l->fields.word || i->at.decl == l->storage || i->at.decl == l->value) r = a;
        break;
    case IR_STRUCT_OP:
        if (i->operand_count == 1) r = a;
        break;
    case IR_TUPLE_EXTRACT_OP:
        if (a == CF_STEP) r = i->at.index ? CF_ZERO : CF_NEXT;
        break;
    case IR_BUILTIN_OP:
        r = chunk_arith(l, i, a, b);
        if (!r) return false;
        break;
    case IR_COND_FAIL_OP: return a == CF_ZERO;
    case IR_BEGIN_ACCESS_OP:
        if (a != CF_ACC_ADDR || (i->at.flags & IR_F_DYNAMIC)) return false;
        r = a;
        break;
    case IR_END_ACCESS_OP: return a == CF_ACC_ADDR;
    case IR_ALLOC_STACK_OP:
        if (l->temp || i->results[0]->ty != l->slot->ty) return false;
        l->temp = i->results[0];
        r = CF_TEMP;
        break;
    case IR_DEALLOC_STACK_OP: return a == CF_TEMP;
    case IR_POINTER_TO_ADDRESS_OP:
        if (a == CF_RAW && i->results[0]->ty == l->fields.elem) r = CF_BASE;
        break;
    case IR_INDEX_ADDR_OP:
        if (a == CF_BASE && b == CF_IV) r = CF_INDEX;
        break;
    case IR_UNCHECKED_ADDR_CAST_OP:
        if (a == CF_INDEX && i->results[0]->ty == l->slot->ty) r = CF_PACKED_ADDR;
        break;
    case IR_LOAD_OP:
        if (!(i->at.flags & IR_F_TRIVIAL)) return false;
        if (a == CF_COUNT_ADDR) r = CF_LIMIT;
        else if (a == CF_POS_ADDR) r = CF_POSITION;
        else if (a == CF_PACKED_ADDR || (a == CF_TEMP && l->filled)) r = CF_DATA;
        else if (a == CF_ACC_ADDR && !l->updated) r = CF_ACC;
        else return false;
        break;
    case IR_STORE_OP:
        if (!(i->at.flags & IR_F_TRIVIAL)) return false;
        if (b == CF_TEMP && a == CF_DATA) l->filled = true;
        else if (b == CF_ACC_ADDR && a == CF_SUM && !l->updated) l->updated = true;
        else return false;
        return true;
    default: return false;
    }
    if (i->result_count != 1) return false;
    l->facts[i->results[0]->id] = r;
    return true;
}

/* Follow only edges established by the full-width and non-nil guards. The
 * other paths may contain arbitrary code, so they stay in the slow loop. */
static bool trace_chunk(ChunkFold *l, IrBlock *pre, IrBlock *exit, Arena *arena) {
    IrBlock *head = pre->last->at.succs[1].block;
    if (head->params.count != 1 || exit->params.count) return false;
    if (head->preds.count == 1) {
        IrInst *jump = head->last;
        if (jump->op != IR_BR_OP || jump->operand_count != 1 ||
            chunk_fact(l, jump->operands[0]) != CF_ZERO) return false;
        for (IrInst *i = head->first; i != jump; i = i->next)
            if (i->op != IR_STRUCT_EXTRACT_OP || !chunk_eval(l, i)) return false;
        head = jump->at.succs[0].block;
    }
    if (head->preds.count != 2 || head->params.count != 1 || !is_builtin_ty(head->params.items[0]->ty, "Int64"))
        return false;
    l->facts[head->params.items[0]->id] = CF_IV;
    PtrSet seen = {0};
    IrBlock *bb = head;
    while (seen.items.count < 12 && !ptrset_has(&seen, bb) && bb != pre && bb != exit) {
        ptrset_add(arena, &seen, bb);
        IrInst *term = bb->last;
        for (IrInst *i = bb->first; i != term; i = i->next)
            if (!chunk_eval(l, i)) return false;
        if (term->op == IR_SWITCH_ENUM_OP) {
            if (term->at.case_count != 2 || chunk_fact(l, term->operands[0]) != CF_POSITION) return false;
            uint32_t k = term->at.cases[0].decl == l->fields.some ? 0 : 1;
            if (term->at.cases[k].decl != l->fields.some) return false;
            bb = term->at.succs[k].block;
            if (bb->params.count != 1 || bb->params.items[0]->ty != l->fields.ptr || ptrset_has(&seen, bb))
                return false;
            l->facts[bb->params.items[0]->id] = CF_POINTER;
            continue;
        }
        uint32_t edge = 0;
        if (term->op == IR_COND_BR_OP) {
            if (term->at.number != IR_OPEN) return false;
            ChunkFact cond = chunk_fact(l, term->operands[0]);
            if (cond == CF_DONE)
                return l->updated && term->at.succs[0].block == exit && term->at.succs[1].block == head &&
                       term->operand_count == 2 && chunk_fact(l, term->operands[1]) == CF_NEXT;
            if (cond != CF_TRUE && cond != CF_ZERO) return false;
            edge = cond == CF_ZERO;
        } else if (term->op != IR_BR_OP) return false;
        const IrSucc *s = &term->at.succs[edge];
        bb = s->block;
        if (bb->params.count != s->count || ptrset_has(&seen, bb)) return false;
        for (uint32_t k = 0; k < s->count; ++k)
            l->facts[bb->params.items[k]->id] = chunk_fact(l, term->operands[s->first + k]);
    }
    return false;
}

/* A full wrapping sum of lane-wise products is the scalar dot product
 * modulo the lane width. Require a private zero seed and a closed exit
 * prefix: no intermediate lane, address or partial sum may escape. */
static IrValue *chunk_lane_sum(const ChunkFold *l, const IntLane *lane, IrInst *seed,
                               IrBlock *exit, Arena *arena, IrInst **first) {
    IrInst *outer = l->init->def;
    if (!outer || outer->op != IR_STRUCT_OP || outer->operand_count != 1 ||
        outer->next != seed || l->init->uses != 1) return NULL;
    IrInst *inner = outer->operands[0]->def;
    if (!inner || inner->op != IR_STRUCT_OP || inner->operand_count != 1 ||
        inner->next != outer || outer->operands[0]->uses != 1) return NULL;
    IrValue *initial = inner->operands[0];
    if (!is_bi(initial->def, "zeroInitializer") || initial->def->next != inner ||
        initial->ty != l->raw || initial->uses != 1) return NULL;

    IrInst *p = exit->first;
    IrValue *addr = l->slot;
    if (p && p->op == IR_BEGIN_ACCESS_OP) {
        if (p->operands[0] != addr || p->at.number != IR_ACCESS_READ ||
            (p->at.flags & IR_F_DYNAMIC) || p->results[0]->uses != 2) return NULL;
        addr = p->results[0];
        p = p->next;
    }
    if (!p || p->op != IR_LOAD_OP || !(p->at.flags & IR_F_TRIVIAL) || p->operands[0] != addr)
        return NULL;
    IrValue *vec = p->results[0];
    p = p->next;
    if (addr != l->slot) {
        if (!p || p->op != IR_END_ACCESS_OP || p->operands[0] != addr) return NULL;
        p = p->next;
    }
    for (unsigned k = 0; k < 2; ++k) {
        while (p && p->op == IR_FUNCTION_REF_OP && !p->results[0]->uses) p = p->next;
        if (!p || p->op != IR_STRUCT_EXTRACT_OP || p->operands[0] != vec || vec->uses != 1 ||
            p->at.decl != (k ? l->value : l->storage)) return NULL;
        vec = p->results[0];
        p = p->next;
    }
    if (vec->uses != l->width || vec->ty != l->raw || l->width > 64) return NULL;
    uint64_t seen = 0;
    IrValue *sum = NULL;
    for (uint32_t k = 0; k < l->width; ++k) {
        IrInst *lit = NULL;
        if (p && p->op == IR_INTEGER_LITERAL_OP) {
            lit = p;
            if (lit->results[0]->uses != 1) return NULL;
            p = p->next;
        }
        int64_t idx;
        if (!p || p->op != IR_BUILTIN_OP || ir_find_builtin(p->at.text) != IR_BI_VEC_GET ||
            p->operand_count != 2 || p->operands[0] != vec || p->results[0]->ty != lane->type ||
            p->results[0]->uses != 1 || !is_builtin_ty(p->operands[1]->ty, "Int32") ||
            (lit && p->operands[1]->def != lit) || !is_int_lit(p->operands[1], &idx) ||
            idx < 0 || idx >= l->width || (seen & (UINT64_C(1) << idx))) return NULL;
        seen |= UINT64_C(1) << idx;
        IrValue *x = p->results[0];
        p = p->next;
        if (!sum) { sum = x; continue; }
        if (!p || p->op != IR_BUILTIN_OP || ir_find_builtin(p->at.text) != IR_BI_ADD ||
            p->operand_count != 2 || p->results[0]->ty != lane->type || sum->uses != 1 ||
            !((p->operands[0] == x && p->operands[1] == sum) ||
              (p->operands[0] == sum && p->operands[1] == x))) return NULL;
        sum = p->results[0];
        p = p->next;
    }
    bool ended = false;
    for (; p; p = p->next) {
        for (uint32_t k = 0; k < p->operand_count; ++k) {
            if (p->operands[k] != l->slot) continue;
            if (p->op != IR_DEALLOC_STACK_OP || ended) return NULL;
            ended = true;
        }
    }
    if (!ended) return NULL;
    IrFunc *f = exit->func;
    IrBlock *body = seed->block->last->at.succs[1].block;
    IrDom *dom = ir_dom(f, arena);
    if (!dom) return NULL;
    for (uint32_t j = 0; j < f->blocks.count; ++j) {
        IrBlock *bb = f->blocks.items[j];
        if (bb == exit || bb == seed->block || ir_dominates(dom, body, bb)) continue;
        for (IrInst *i = bb->first; i; i = i->next)
            for (uint32_t k = 0; k < i->operand_count; ++k)
                if (i->operands[k] == l->slot) return NULL;
    }
    *first = initial->def;
    return sum;
}

/* Keep the empty case and the entire original loop. The accumulator must
 * start in a fresh private slot, so no input load can see its updates.
 * Join at the original empty exit or just after a closed horizontal sum. */
static bool version_chunk_fold(IrModule *m, IrFunc *f, IrBlock *pre, Arena *arena) {
    IrInst *term = pre->last;
    if (m->cx->options->debug_variables || !term || term->op != IR_COND_BR_OP ||
        term->operand_count != 2 || term->at.succs[0].count || term->at.number != IR_OPEN)
        return false;
    IrInst *test = term->operands[0]->def;
    int64_t start;
    if (!is_bi(test, "cmp_sle_Int64") || test->operands[1] != term->operands[1] ||
        !is_int_lit(term->operands[1], &start) || start) return false;
    ChunkFold l = {.limit = test->operands[0]};
    IrInst *word = l.limit->def;
    if (!word || word->op != IR_STRUCT_EXTRACT_OP) return false;
    IrInst *field = word->operands[0]->def;
    if (!field) return false;
    if (field->op == IR_LOAD_OP) {
        if (field->block != pre || !(field->at.flags & IR_F_TRIVIAL)) return false;
        for (IrInst *i = field->next; i != term; i = i->next)
            if (i != word && i != test && i->op != IR_INTEGER_LITERAL_OP) return false;
        field = field->operands[0]->def;
        if (!field || field->op != IR_STRUCT_ELEMENT_ADDR_OP) return false;
    } else if (field->op != IR_STRUCT_EXTRACT_OP) return false;
    l.buf = field->operands[0];
    if (l.buf->is_addr) {
        IrInst *addr = l.buf->def;
        if (!addr) return false;
        if (addr->op == IR_GLOBAL_INIT_ADDR_OP) {
            /* The preheader has already run this record's once initializer.
             * Only reuse the identical local immutable storage after it. */
            IrGlobal *g = addr->at.global;
            if (addr->block != pre || !g || g->is_declaration || g->is_tls || !g->is_let ||
                !g->init_once || !g->addressor || !g->token) return false;
        } else if (addr->op != IR_GLOBAL_ADDR_OP) return false;
    }
    if (!buffer_fields(m->cx, l.buf->ty, &l.fields) || field->at.decl != l.fields.count ||
        word->at.decl != l.fields.word) return false;
    IrInst *seed = NULL;
    for (IrInst *i = pre->first; i != term; i = i->next) {
        if (i->op == IR_STORE_OP && (i->at.flags & IR_F_TRIVIAL) && is_local_alloc(i->operands[1]) &&
            i->operands[1]->def->block == pre && packed_layout(m->cx, i->operands[1]->ty, l.fields.elem, &l.width)) {
            seed = i;
            break;
        }
    }
    if (!seed) return false;
    l.slot = seed->operands[1];
    l.init = seed->operands[0];
    for (IrInst *i = l.slot->def->next; i != term; i = i->next) {
        if (i == seed) continue;
        for (uint32_t k = 0; k < i->operand_count; ++k)
            if (i->operands[k] == l.slot) return false;
    }
    IntLane lane;
    if (!int_lane(m->cx, l.fields.elem, &lane) || lane.bytes > 4) return false;
    unsigned bytes = lane.bytes * l.width;
    if (bytes < 16 || bytes > 256) return false;
    const Ty *vec = l.slot->ty;
    if (!find_single_field(m->cx, vec, &l.storage)) return false;
    const Ty *box = ty_of_member(m->cx, vec, l.storage, NULL);
    if (!find_single_field(m->cx, box, &l.value)) return false;
    l.raw = ty_of_member(m->cx, box, l.value, NULL);
    l.facts = ONE_NEW_N(arena, uint8_t, f->value_count);
    l.facts[l.slot->id] = CF_ACC_ADDR;
    l.facts[l.limit->id] = CF_LIMIT;
    l.facts[l.buf->id] = CF_BUFFER;
    IrBlock *exit = term->at.succs[0].block;
    if (!trace_chunk(&l, pre, exit, arena)) return false;
    IrInst *first = NULL;
    IrValue *scalar = chunk_lane_sum(&l, &lane, seed, exit, arena, &first);

    IrB b = {.m = m, .f = f, .block = pre, .loc = term->loc, .implicit = true};
    IrBlock *guard = irb_block(&b), *check = irb_block(&b), *fast = irb_block(&b), *slow = irb_block(&b);
    IrBlock *original = term->at.succs[1].block;
    IrValue *empty = term->operands[0], *zero = term->operands[1];
    ir_remove(term);
    IrBlock *join = exit;
    IrValue *init_zero = NULL;
    if (scalar) {
        join = split_block_at(&b, exit, scalar->def->next);
        IrValue *param = irb_param(&b, join, lane.type, false, IR_NONE);
        replace_single_value(f, arena, scalar, param);
        irb_at(&b, exit);
        irb_br(&b, join, &scalar, 1);
        /* Only the original loop needs a materialized vector seed. */
        for (IrInst *i = first; ; ) {
            IrInst *next = i->next;
            unlink_inst(i);
            append_inst_raw(slow, i);
            if (i == seed) break;
            i = next;
        }
        irb_at(&b, pre);
        init_zero = irb_int(&b, lane.type, 0);
        IrSucc edges[] = {{join, 1, 1}, {guard, 2, 0}};
        irb_inst(&b, IR_COND_BR_OP, (IrValue *[]){empty, init_zero}, 2,
                 &(IrAttrs){.succs = edges, .succ_count = 2}, NULL, 0);
    } else irb_cond_br(&b, empty, exit, guard);
    irb_at(&b, guard);
    IrValue *mask = irb_int(&b, zero->ty, l.width - 1);
    IrValue *rem = emit_bi(&b, "and_Int64", zero->ty, (IrValue *[]){l.limit, mask}, 2);
    IrValue *full = emit_bi(&b, "cmp_eq_Int64", empty->ty, (IrValue *[]){rem, zero}, 2);
    irb_cond_br(&b, full, check, slow);
    irb_at(&b, check);
    IrValue *position = irb_field(&b, l.buf, l.fields.position);
    if (position->is_addr) position = irb_load(&b, position, IR_F_TRIVIAL);
    irb_switch_enum(&b, position, (IrCase[]){{.decl = l.fields.some}, {.decl = l.fields.none}},
                    (IrBlock *[]){fast, slow}, 2);
    irb_at(&b, fast);
    IrValue *ptr = irb_param(&b, fast, l.fields.ptr, false, IR_NONE);
    IrValue *raw = irb_field(&b, ptr, l.fields.raw);
    if (scalar) {
        const char *name = one_printf(m->cx->arena, "rapid_fp_dot_Int%u", lane.bytes * 8);
        IrValue *sum = emit_bi(&b, name, lane.type, (IrValue *[]){raw, raw, l.limit, init_zero}, 4);
        irb_br(&b, join, &sum, 1);
    } else {
        IrValue *shift = irb_int(&b, zero->ty, __builtin_ctz(l.width));
        IrValue *n = emit_bi(&b, "lshr_Int64", zero->ty, (IrValue *[]){l.limit, shift}, 2);
        IrValue *init = irb_field(&b, irb_field(&b, l.init, l.storage), l.value);
        const char *name = one_printf(m->cx->arena, "rapid_fp_dot_Vec%uxInt%u", l.width, lane.bytes * 8);
        IrValue *sum = emit_bi(&b, name, l.raw, (IrValue *[]){raw, raw, n, init}, 4);
        IrValue *wrapped = irb_struct(&b, box, &sum, 1);
        irb_store(&b, irb_struct(&b, vec, &wrapped, 1), l.slot, IR_F_TRIVIAL);
        irb_br(&b, exit, NULL, 0);
    }
    irb_at(&b, slow);
    irb_br(&b, original, &zero, 1);
    return true;
}

typedef struct IntFold {
    MapLoop range;
    IrBlock *read, *body, *direct;
    IrValue *acc;
    IntLane lane;
} IntFold;

static bool fold_local(const IntFold *l, IrValue *v) {
    return !map_outside(&l->range, v);
}

static IrValue *fold_unwrap(const IntFold *l, IrValue *v) {
    if (!l->lane.field) return v;
    if (!v->def || v->def->op != IR_STRUCT_EXTRACT_OP || v->def->at.decl != l->lane.field)
        return NULL;
    return v->def->operands[0];
}

/* A multiply may use the same stream twice. A separate load block may
 * forward its elements as block arguments to the arithmetic. */
static IrInst *fold_load(IntFold *l, IrValue *v, IrValue **raw) {
    v = fold_unwrap(l, v);
    if (!v) return NULL;
    if (!v->def && v->block == l->body && l->body != l->read)
        v = l->read->last->operands[v->index];
    IrInst *load = v->def;
    if (!load || load->op != IR_LOAD_OP || !(load->at.flags & IR_F_TRIVIAL) ||
        !fold_local(l, v) || v->ty != l->acc->ty) return NULL;
    /* Share the element-layout and index-width checks with maps, but
     * require an unbiased stream starting at the original pointer. */
    int stream = map_stream(&l->range, load->operands[0]);
    if (stream < 0) return NULL;
    const MapStream *s = &l->range.streams[stream];
    if (s->bias || s->pointer_field || s->base->is_addr) return NULL;
    *raw = s->base;
    return load;
}

static bool fold_legal(const IntFold *l, IrInst *add, IrInst *mul, IrInst *step,
                       IrInst *x, IrInst *y) {
    IrFunc *f = l->range.head->func;
    for (uint32_t k = 0; k < f->blocks.count; ++k) {
        IrBlock *bb = f->blocks.items[k];
        if (bb == l->range.head) continue;
        for (IrInst *i = bb->first; i; i = i->next) {
            if (bb != l->body && bb != l->read) {
                for (uint32_t j = 0; j < i->operand_count; ++j) {
                    IrValue *v = i->operands[j];
                    if (bb == l->direct && v == l->acc) continue;
                    if (fold_local(l, v)) return false;
                }
                continue;
            }
            if (i == add || i == mul || i == step || i == x || i == y || i == bb->last)
                continue;
            switch (i->op) {
            case IR_ADDRESS_TO_POINTER_OP:
            case IR_BUILTIN_OP:
                if (!ptrset_has(&l->range.matched, i) ||
                    (i->op == IR_BUILTIN_OP && !is_bi(i, "truncOrBitCast_Int64_Word"))) return false;
                break;
            case IR_INTEGER_LITERAL_OP: case IR_INDEX_ADDR_OP: case IR_POINTER_TO_ADDRESS_OP:
            case IR_STRUCT_EXTRACT_OP: case IR_STRUCT_OP: break;
            default: return false;
            }
        }
    }
    return true;
}

static bool lower_int_fold(IrModule *m, IrFunc *f, IrBlock *head, Arena *arena) {
    IrInst *term = head->last;
    if (head->params.count != 2 || head->preds.count != 2 || !term ||
        term->op != IR_COND_BR_OP || term->at.number != IR_OPEN ||
        term->at.succs[0].count || term->at.succs[1].count > 1) return false;
    IrInst *test = term->operands[0]->def;
    if (!test || test->block != head || test->next != term ||
        (!is_bi(test, "cmp_ult_Int64") && !is_bi(test, "cmp_slt_Int64")) ||
        test->operand_count != 2) return false;
    for (IrInst *i = head->first; i != test; i = i->next)
        if (i->op != IR_STRUCT_EXTRACT_OP && i->op != IR_INTEGER_LITERAL_OP) return false;

    IrValue *iv = test->operands[0];
    unsigned k = match_int_val_of_param(iv, head->params.items[0]) ? 0 : 1;
    IrValue *counter = head->params.items[k];
    if (counter->own != IR_NONE || counter->is_addr || !match_int_val_of_param(iv, counter) ||
        !is_builtin_ty(iv->ty, "Int64")) return false;
    IntFold l = {.range = {.m = m, .head = head, .iv = iv, .arena = arena},
                 .read = term->at.succs[0].block, .acc = head->params.items[1 - k]};
    IrBlock *exit = term->at.succs[1].block;
    if (term->at.succs[1].count) {
        if (term->operands[1] != l.acc) return false;
    } else {
        if (exit->params.count || exit->preds.count != 1) return false;
        l.direct = exit;
    }
    if (l.acc->own != IR_NONE || l.acc->is_addr || l.read->preds.count != 1 ||
        !l.read->last || l.read->last->op != IR_BR_OP || l.read->params.count) return false;
    l.body = l.read->last->at.succs[0].block;
    if (l.body == head) l.body = l.read;
    IrInst *back = l.body->last;
    if (l.body == exit || l.body->preds.count != 1 || !back || back->op != IR_BR_OP ||
        back->at.succs[0].block != head || back->operand_count != 2 ||
        !int_lane(m->cx, l.acc->ty, &l.lane)) return false;
    IrBlock *pre = head->preds.items[head->preds.items[0] == l.body ? 1 : 0];
    IrInst *entry = pre->last;
    l.range.path[0] = l.read;
    l.range.path[1] = l.body;
    l.range.length = l.body == l.read ? 1 : 2;
    l.range.lane = l.acc->ty;
    l.range.shift = (unsigned)__builtin_ctz(l.lane.bytes);
    IrValue *limit = test->operands[1];
    if (!entry || entry->op != IR_BR_OP || entry->operand_count != 2 || pre == l.body ||
        limit->ty != iv->ty || !map_invariant(&l.range, limit)) return false;

    IrValue *first = entry->operands[k], *next = back->operands[k];
    if (counter != iv) {
        const Dcl *field;
        if (!find_single_field(m->cx, counter->ty, &field) || iv->def->at.decl != field ||
            !first->def || first->def->op != IR_STRUCT_OP || first->def->operand_count != 1 ||
            !next->def || next->def->op != IR_STRUCT_OP || next->def->operand_count != 1) return false;
        first = first->def->operands[0];
        next = next->def->operands[0];
    }
    int64_t start, inc;
    IrInst *step = next->def;
    if (!is_int_lit(first, &start) || start != 0 || !is_bi(step, "add_Int64") ||
        step->operand_count != 2 || step->operands[0] != iv ||
        !is_int_lit(step->operands[1], &inc) || inc != 1) return false;
    IrValue *update = back->operands[1 - k];
    if (l.lane.field) {
        if (!update->def || update->def->op != IR_STRUCT_OP || update->def->operand_count != 1)
            return false;
        update = update->def->operands[0];
    }
    IrInst *add = update->def;
    if (!add || add->op != IR_BUILTIN_OP || ir_find_builtin(add->at.text) != IR_BI_ADD ||
        update->ty != l.lane.type || add->operand_count != 2) return false;
    uint32_t a = fold_unwrap(&l, add->operands[0]) == l.acc ? 0 : 1;
    if (fold_unwrap(&l, add->operands[a]) != l.acc) return false;
    IrValue *v = add->operands[1 - a];
    IrInst *mul = v->def;
    if (!mul || mul->op != IR_BUILTIN_OP || ir_find_builtin(mul->at.text) != IR_BI_MUL)
        mul = NULL;
    IrValue *left = NULL, *right = NULL;
    IrInst *x = NULL, *y = NULL;
    if (mul) {
        if (mul->operand_count != 2 || v->ty != l.lane.type) return false;
        x = fold_load(&l, mul->operands[0], &left);
        y = fold_load(&l, mul->operands[1], &right);
        if (x && y && l.lane.bytes == 8) return false;
        if (!x && y) { x = y; y = NULL; left = right; right = mul->operands[0]; }
        else if (!y) right = mul->operands[1];
        if (!y && (!map_invariant(&l.range, right) || right->ty != l.lane.type)) return false;
    } else x = fold_load(&l, v, &left);
    if (!x || !fold_legal(&l, add, mul, step, x, y)) return false;

    IrB b = {.m = m, .f = f, .block = pre, .loc = entry->loc, .implicit = true};
    IrValue *init = entry->operands[1 - k];
    if (l.direct) {
        /* A single-predecessor exit may use the header accumulator
         * directly. Give the replacement edges a common result parameter. */
        IrValue *out = irb_param(&b, exit, l.acc->ty, false, IR_NONE);
        for (IrInst *i = exit->first; i; i = i->next)
            for (uint32_t j = 0; j < i->operand_count; ++j)
                if (i->operands[j] == l.acc) {
                    i->operands[j] = out;
                    --l.acc->uses;
                    ++out->uses;
                }
    }
    ir_remove(entry);
    limit = map_hoist(&b, &l.range, limit);
    /* The reduction handles every unsigned count, including zero and
     * incomplete groups. A nonpositive signed limit returns the seed. */
    if (is_bi(test, "cmp_slt_Int64")) {
        IrBlock *fast = irb_block(&b);
        IrValue *positive = emit_bi(&b, "cmp_sgt_Int64", test->results[0]->ty,
                                    (IrValue *[]){limit, first}, 2);
        IrSucc edges[] = {{fast, 1, 0}, {exit, 1, 1}};
        irb_inst(&b, IR_COND_BR_OP, (IrValue *[]){positive, init}, 2,
                 &(IrAttrs){.succs = edges, .succ_count = 2}, NULL, 0);
        irb_at(&b, fast);
    }
    IrValue *base = map_hoist(&b, &l.range, left);
    if (right) right = right == left ? base : map_hoist(&b, &l.range, right);
    else right = irb_int(&b, l.lane.type, 1);
    if (l.lane.field) init = irb_field(&b, init, l.lane.field);
    const char *name = one_printf(m->cx->arena, "rapid_fp_dot_Int%u", l.lane.bytes * 8);
    IrValue *sum = emit_bi(&b, name, l.lane.type, (IrValue *[]){base, right, limit, init}, 4);
    if (l.lane.field) sum = irb_struct(&b, l.acc->ty, &sum, 1);
    irb_br(&b, exit, &sum, 1);
    return true;
}

/* Mutating one field of a stack record need not reload the others. Track
 * writes by the outermost stored property. An unknown use of any address
 * invalidates the entire record, including its apparently untouched fields. */
typedef struct FieldReads {
    const Dcl *field;
    ONE_VEC(IrInst *) reads;
    IrValue *value;
    bool written;
    struct FieldReads *next;
} FieldReads;

typedef struct RecordReads {
    IrInst *init;
    FieldReads *fields;
    bool escaped;
} RecordReads;

static bool record_use(RecordReads *r, IrInst *i, uint32_t k, const Dcl *field) {
    switch (i->op) {
    case IR_BEGIN_ACCESS_OP: return !(i->at.flags & IR_F_DYNAMIC);
    case IR_STRUCT_ELEMENT_ADDR_OP: return i->at.decl != NULL;
    case IR_END_ACCESS_OP: case IR_DEBUG_VALUE_OP: case IR_FIX_LIFETIME_OP:
    case IR_LOAD_BORROW_OP: case IR_IS_UNIQUE_OP:
        return true;
    case IR_LOAD_OP: return !field || !(i->at.flags & IR_F_TAKE);
    case IR_COPY_ADDR_OP: return k == 0 && !(i->at.flags & IR_F_TAKE);
    case IR_DEALLOC_STACK_OP: case IR_DESTROY_ADDR_OP: return !field;
    case IR_ADDRESS_TO_POINTER_OP: {
        /* A closed representation read does not expose a writable alias. */
        IrInst *cast = i->next, *read = cast ? cast->next : NULL;
        return i->results[0]->uses == 1 && cast && cast->op == IR_POINTER_TO_ADDRESS_OP &&
               cast->operands[0] == i->results[0] && cast->results[0]->uses == 1 &&
               read && read->op == IR_LOAD_OP && read->operands[0] == cast->results[0] &&
               (read->at.flags & IR_F_TRIVIAL);
    }
    case IR_STORE_OP:
        if (k != 1) return false;
        if (!field) {
            if (r->init || !(i->at.flags & (IR_F_INIT | IR_F_TRIVIAL))) return false;
            r->init = i;
            return true;
        }
        break;
    case IR_BEGIN_APPLY_OP:
        if (!field || k != 2 || !is_swift_struct(i->operands[k]->ty, "Array") ||
            !callee_is_symbol(i->operands[0], "$sSayxSiciM")) return false;
        break;
    default: return false;
    }
    for (FieldReads *p = r->fields; p; p = p->next)
        if (p->field == field) p->written = true;
    return true;
}

static bool promote_record_fields(IrModule *m, IrFunc *f, Arena *arena) {
    if (f->blocks.count < 2 || f->block_count >= LFP_ARR_LOWER_MAX_BLOCKS) return false;
    RecordReads **slots = NULL;
    ONE_VEC(IrValue *) roots = {0};
    for (uint32_t b = 0; b < f->blocks.count; ++b) {
        for (IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            const Dcl *field;
            IrValue *slot;
            if (i->op == IR_STRUCT_EXTRACT_OP) {
                IrInst *load = i->operands[0]->def;
                if (!load || (load->op != IR_LOAD_BORROW_OP && load->op != IR_LOAD_OP)) continue;
                field = i->at.decl;
                slot = strip_addr_root(load->operands[0]);
            } else if (i->op == IR_LOAD_OP && (i->at.flags & IR_F_TRIVIAL)) {
                IrInst *addr = strip_addr_root(i->operands[0])->def;
                if (!addr || addr->op != IR_STRUCT_ELEMENT_ADDR_OP) continue;
                field = addr->at.decl;
                slot = strip_addr_root(addr->operands[0]);
            } else continue;
            if (!field || !is_local_alloc(slot) || slot->def->block == i->block ||
                i->results[0]->own != IR_NONE || !i->results[0]->uses) continue;
            if (!slots) slots = ONE_NEW_N(arena, RecordReads *, f->value_count);
            RecordReads *r = slots[slot->id];
            if (!r) {
                slots[slot->id] = r = ONE_NEW(arena, RecordReads);
                *ONE_PUSH(arena, &roots) = slot;
            }
            FieldReads *p = r->fields;
            while (p && p->field != field) p = p->next;
            if (!p) {
                p = ONE_NEW(arena, FieldReads);
                p->field = field;
                p->next = r->fields;
                r->fields = p;
            }
            *ONE_PUSH(arena, &p->reads) = i;
        }
    }
    if (!slots) return false;
    for (uint32_t b = 0; b < f->blocks.count; ++b) {
        for (IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            for (uint32_t k = 0; k < i->operand_count; ++k) {
                IrValue *v = i->operands[k];
                if (!v->is_addr) continue;
                const Dcl *field;
                v = record_address_root(v, &field);
                RecordReads *r = slots[v->id];
                if (r && !r->escaped && !record_use(r, i, k, field)) r->escaped = true;
            }
        }
    }
    IrDom *dom = NULL;
    ONE_VEC(FieldReads *) promoted = {0};
    for (uint32_t j = 0; j < roots.count; ++j) {
        IrValue *slot = roots.items[j];
        RecordReads *r = slots[slot->id];
        IrInst *init = r->init;
        if (r->escaped || !init || init->block != slot->def->block) continue;
        const TlInfo *t = tl_info(m->cx, slot->ty, f->generics);
        if (!t || !t->fixed || !t->is.known || t->addressable || t->raw_layout || t->is.address_only)
            continue;
        for (FieldReads *p = r->fields; p; p = p->next) {
            if (p->written || p->reads.count < 2) continue;
            const Ty *ty = p->reads.items[0]->results[0]->ty;
            const TlInfo *ti = tl_info(m->cx, ty, f->generics);
            if (!ti || !ti->fixed || !ti->is.known || !ti->is.trivial || ti->is.address_only ||
                ti->addressable || !ti->size || ti->size > 8) continue;
            if (!dom) dom = ir_dom(f, arena);
            bool valid = dom != NULL;
            for (uint32_t k = 0; valid && k < p->reads.count; ++k)
                valid = ir_dominates(dom, init->block, p->reads.items[k]->block);
            if (!valid) continue;
            p->value = ir_insert_before(init, IR_STRUCT_EXTRACT_OP, init->operands, 1,
                                        &(IrAttrs){.decl = p->field}, NULL, 0)->results[0];
            *ONE_PUSH(arena, &promoted) = p;
        }
    }
    if (!promoted.count) return false;
    IrValue **by = ONE_NEW_N(arena, IrValue *, f->value_count);
    for (uint32_t j = 0; j < promoted.count; ++j) {
        FieldReads *p = promoted.items[j];
        for (uint32_t k = 0; k < p->reads.count; ++k)
            by[p->reads.items[k]->results[0]->id] = p->value;
    }
    ir_replace_uses(f, by);
    for (uint32_t j = 0; j < promoted.count; ++j) {
        FieldReads *p = promoted.items[j];
        for (uint32_t k = 0; k < p->reads.count; ++k) ir_remove(p->reads.items[k]);
    }
    return true;
}

/* A freshly assembled record otherwise needs a temporary just to move the
 * results from the individual operations to memory. Keep all inputs evaluated
 * before the first store, even if they were read from the destination. */
static bool split_fp_store(OneCx *cx, IrInst *store) {
    if (store->op != IR_STORE_OP || !(store->at.flags & IR_F_TRIVIAL)) return false;
    IrValue *record = store->operands[0], *dst = store->operands[1];
    IrInst *make = record->def;
    if (!make || make->op != IR_STRUCT_OP || make->block != store->block ||
        record->uses != 1 || make->operand_count < 2 || make->operand_count > 4 ||
        !dst->def || (dst->def->op != IR_POINTER_TO_ADDRESS_OP && dst->def->op != IR_INDEX_ADDR_OP))
        return false;

    const GenSig *gen = store->block->func->generics;
    const Ty *lane = make->operands[0]->ty;
    if (!is_fp_builtin_ty(lane, NULL) && !is_fp_struct_ty(cx, lane, NULL, NULL)) return false;
    const TlInfo *t = tl_info(cx, record->ty, gen), *elem = tl_info(cx, lane, gen);
    DclList fields;
    if (!t || !t->fixed || !t->is.known || !t->is.trivial || t->is.address_only ||
        t->addressable || t->raw_layout || !elem || !elem->fixed ||
        t->size != make->operand_count * elem->size ||
        !dcl_fields(cx, ty_decl(record->ty), &fields) || fields.count != make->operand_count)
        return false;
    for (uint32_t k = 0; k < fields.count; ++k) {
        uint32_t off;
        if (make->operands[k]->ty != lane || ty_of_member(cx, record->ty, fields.items[k], gen) != lane ||
            !tl_field_offset(cx, record->ty, fields.items[k], k, gen, &off) || off != k * elem->size)
            return false;
    }
    for (uint32_t k = 0; k < fields.count; ++k) {
        IrInst *addr = ir_insert_before(store, IR_STRUCT_ELEMENT_ADDR_OP, &dst, 1,
                                        &(IrAttrs){.decl = fields.items[k]}, NULL, 0);
        IrValue *ops[] = {make->operands[k], addr->results[0]};
        ir_insert_before(store, IR_STORE_OP, ops, 2, &store->at, NULL, 0);
    }
    ir_remove(store);
    ir_remove(make);
    return true;
}

bool ir_opt_loop_fp_pass(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m || !f || f->is_declaration || f->refused || f->stage != IR_CANONICAL) return false;
    if (!f->blocks.count || !f->value_count) return false;
    if (f->sig && (f->sig->coro != IR_CORO_NONE || f->sig->async)) return false;

    /* This pass runs several times. A previously lowered getter, count
     * or modify call is already on its cold edge. Expanding it again
     * would build another copy of the same native check on that edge. */
    PtrSet lowered_skip = {0};
    for (uint32_t k = 0; k < f->blocks.count; ++k) {
        IrInst *t = f->blocks.items[k]->last;
        if (!match_is_nonnative_cond(t, NULL) || t->at.succ_count != 2) continue;
        IrBlock *slow = t->at.succs[0].block;
        IrInst *call = slow->first;
        if (!call || (call->op != IR_APPLY_OP && call->op != IR_BEGIN_APPLY_OP)) continue;
        if (callee_is_symbol(call->operands[0], "$sSayxSicig") ||
            callee_is_symbol(call->operands[0], "$sSa5countSivg") ||
            callee_is_symbol(call->operands[0], "$sSayxSiciM"))
            ptrset_add(arena, &lowered_skip, call);
    }
    bool changed = false;
    for (uint32_t iter = 0; iter < 8; iter++) {
        if (!hoist_guarded_array_ops(m, f, arena, false)) break;
        changed = true;
    }
    for (uint32_t iter = 0; iter < 8; iter++) {
        if (!hoist_ro_preheader_out(m, f, arena)) break;
        changed = true;
    }
    for (uint32_t iter = 0; iter < 4; iter++) {
        if (!optimize_fp_dot_loops(m, f, arena)) break;
        changed = true;
    }
    for (uint32_t iter = 0; iter < 4; iter++) {
        if (!optimize_fp_matvec_loops(m, f, arena)) break;
        changed = true;
    }
    for (uint32_t iter = 0; iter < 4; iter++) {
        if (!optimize_fp_flat_matvec_loops(m, f, arena)) break;
        changed = true;
    }
    for (uint32_t iter = 0; iter < 4; iter++) {
        if (!optimize_fp_affine_map_loops(m, f, arena)) break;
        changed = true;
    }
    bool extra = false;
    if (ir_opt_fp_intrinsics(m, f, arena, false))
        extra = true;
    for (uint32_t iter = 0; iter < 256; iter++) {
        if (!lower_trivial_struct_array_ops(m, f, arena, &lowered_skip)) break;
        extra = true;
    }
    if (extra) {
        changed = true;
        for (uint32_t iter = 0; iter < 8; iter++) {
            if (!hoist_guarded_array_ops(m, f, arena, true)) break;
        }
        for (uint32_t iter = 0; iter < 8; iter++) {
            if (!narrow_single_field_struct_params(m, f, arena)) break;
        }
    }
    if (changed) {
        for (uint32_t iter = 0; iter < 16; iter++) {
            if (!version_checked_array_chains(m, f, arena)) break;
        }
        for (uint32_t iter = 0; iter < 8; iter++) {
            if (!promote_inner_loop_array_elems(m, f, arena)) break;
        }
    }
    if (version_contiguous_maps(m, f, arena)) changed = true;
    if (m->cx->options && m->cx->options->optimize == ONE_LEVEL_SPEED) {
        ir_preds(f);
        if (!m->cx->options->debug_variables && promote_record_fields(m, f, arena)) changed = true;
        if (version_guarded_dots(m, f, arena)) {
            ir_preds(f);
            changed = true;
        }
        if (version_indexed_dots(m, f, arena)) {
            ir_preds(f);
            changed = true;
        }
        if (version_strided_products(m, f, arena)) {
            ir_preds(f);
            changed = true;
        }
        if (!m->cx->options->debug_variables && reuse_private_checks(m, f, arena)) {
            ir_preds(f);
            changed = true;
        }
        for (uint32_t k = 0, n = f->blocks.count; k < n; ++k) {
            if (version_chunk_fold(m, f, f->blocks.items[k], arena)) {
                ir_preds(f);
                changed = true;
            }
        }
        bool folded = false;
        for (uint32_t k = 1, n = f->blocks.count; k < n; ++k) {
            if (lower_int_fold(m, f, f->blocks.items[k], arena)) {
                ir_preds(f);
                folded = true;
            }
        }
        if (folded) {
            ir_opt_cfg_remove_unreachable(f, arena);
            changed = true;
        }
        for (uint32_t b = 0; b < f->blocks.count; ++b) {
            for (IrInst *i = f->blocks.items[b]->first, *next; i; i = next) {
                next = i->next;
                if (i->op == IR_APPLY_OP && !m->cx->options->debug_variables &&
                    version_swap(m, f, arena, i, false)) changed = true;
                changed |= split_fp_store(m->cx, i);
            }
        }
    }
    if (changed) ir_preds(f);
    return changed;
}
