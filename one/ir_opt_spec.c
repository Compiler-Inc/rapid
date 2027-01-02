/* Concrete collection operations and higher-order functions. Generic and
 * existential calls share the module specializer in ir_opt_ipo.c. */
#include "ir_opt_spec.h"
#include "ir_opt_inlinable.h"
#include "ir_opt_loop.h"
#include "ir_opt.h"
#include "ir_effects.h"
#include "tl.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    HOF_MAX_BLOCKS      = 16u,
    HOF_MAX_INSTS       = 96u,
    HOF_MAX_CAPTURES    = 8u,
};

/* Swift BridgeObject layout on 64-bit arm64 Darwin (mirrors em_builtin_mem.c). */
#define SPEC_BRIDGE_NONNATIVE_MASK UINT64_C(0xC000000000000000)
#define SPEC_BRIDGE_ADDR_MASK      UINT64_C(0x0FFFFFFFFFFFFFF8)
#define SPEC_ARRAY_COUNT_OFFSET    INT64_C(16)
#define SPEC_ARRAY_ELEMS_OFFSET    INT64_C(32)

static const char *const k_sym_map =
    "$sSlsE3mapySayqd__Gqd__7ElementQzqd_0_YKXEqd_0_YKs5ErrorRd_0_r0_lF";
static const char *const k_sym_filter =
    "$sSmsE6filteryxSb7ElementQzqd__YKXEqd__YKs5ErrorRd__lF";
static const char *const k_sym_reduce =
    "$sSTsE6reduceyqd__qd___qd__qd___7ElementQztKXEtKlF";
static const char *const k_sym_compact_map =
    "$sSTsE10compactMapySayqd__Gqd__Sg7ElementQzKXEKlF";
static const char *const k_sym_alloc_uninit_array =
    "$ss27_allocateUninitializedArrayySayxG_BptBwlF";
static const char *const k_sym_bool_and =
    "$sSb2aaoiyS2b_SbyKXKtKFZ";
static const char *const k_sym_bool_or =
    "$sSb2oooiyS2b_SbyKXKtKFZ";
static const char *const k_sym_dict_get =
    "$sSDyq_Sgxcig";
static const char *const k_sym_dict_set =
    "$sSDyq_Sgxcis";
static const char *const k_sym_dict_default_mod =
    "$sSD_7defaultq_x_q_yXKtciM";
static const char *const k_sym_set_count =
    "$sSh5countSivg";
static const char *const k_sym_set_contains =
    "$sSh8containsySbxF";
static const char *const k_sym_set_insert =
    "$sSh6insertySb8inserted_x17memberAfterInserttxnF";
static const char *const k_sym_set_union =
    "$sSh5unionyShyxGqd__n7ElementQyd__RszSTRd__lF";
static const char *const k_sym_set_intersection =
    "$sSh12intersectionyShyxGABF";
static const char *const k_sym_set_subtracting =
    "$sSh11subtractingyShyxGABF";
static const char *const k_sym_set_init_min_cap =
    "$sSh15minimumCapacityShyxGSi_tcfC";
static const char *const k_sym_hasher_hash =
    "$ss6HasherV5_hash4seed_S2i_s6UInt64VtFZ";
static const char *const k_sym_hasher_exec_seed =
    "$ss6HasherV14_executionSeeds6UInt64V_AEtvgZ";
static const char *const k_sym_array_append =
    "$sSa6appendyyxnF";
static const char *const k_sym_array_insert =
    "$sSa6insert_2atyxn_SitF";
static const char *const k_sym_array_replace =
    "$sSa15replaceSubrange_4withySnySiG_qd__nt7ElementQyd__RszSlRd__lF";
static const char *const k_sym_array_repeating =
    "$sSa9repeating5countSayxGx_SitcfC";

/* Swift __ContiguousArrayStorageBase capacityAndFlags offset on arm64 Darwin. */
#define SPEC_ARRAY_CAP_OFFSET      INT64_C(24)

/* Swift ArraySlice / _SliceBuffer layout on 64-bit arm64 Darwin. */
#define SPEC_SLICE_OWNER_OFFSET    INT64_C(0)
#define SPEC_SLICE_BASE_OFFSET     INT64_C(8)
#define SPEC_SLICE_START_OFFSET    INT64_C(16)
#define SPEC_SLICE_END_OFFSET      INT64_C(24)

/* Swift __RawDictionaryStorage layout on 64-bit arm64 Darwin. */
#define SPEC_DICT_NONNATIVE_MASK UINT64_C(0xC000000000000001)
#define SPEC_DICT_COUNT_OFFSET   INT64_C(16)
#define SPEC_DICT_CAP_OFFSET     INT64_C(24)
#define SPEC_DICT_SCALE_OFFSET   INT64_C(32)
#define SPEC_DICT_SEED_OFFSET    INT64_C(40)
#define SPEC_DICT_KEYS_OFFSET    INT64_C(48)
#define SPEC_DICT_VALUES_OFFSET  INT64_C(56)
#define SPEC_DICT_BITMAP_OFFSET  INT64_C(64)

/* Swift __RawSetStorage layout on 64-bit arm64 Darwin (bitmap starts inline at +56). */
#define SPEC_SET_COUNT_OFFSET    INT64_C(16)
#define SPEC_SET_CAP_OFFSET      INT64_C(24)
#define SPEC_SET_SCALE_OFFSET    INT64_C(32)
#define SPEC_SET_AGE_OFFSET      INT64_C(36)
#define SPEC_SET_SEED_OFFSET     INT64_C(40)
#define SPEC_SET_ELEMS_OFFSET    INT64_C(48)
#define SPEC_SET_BITMAP_OFFSET   INT64_C(56)

static bool has_debug_vars(const IrModule *m) {
    return m && m->cx && m->cx->options && m->cx->options->debug_variables;
}

static bool is_value_scope_pinned(const IrModule *m, const IrFunc *f, const IrValue *v) {
    if (!has_debug_vars(m) || !f || !v) return false;
    for (uint32_t s = 0; s < f->scopes.count; s++) {
        if (f->scopes.items[s]->value == v) return true;
    }
    return false;
}

static uint64_t hash_mix(uint64_t h, uint64_t v) {
    h ^= v;
    h *= UINT64_C(0x100000001b3);
    return h;
}

static uint64_t hash_cstr(uint64_t h, const char *s) {
    if (!s) return h;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++)
        h = hash_mix(h, *p);
    return h;
}

static uint64_t hash_ty(uint64_t h, const Ty *t) {
    if (!t) return hash_mix(h, 0);
    h = hash_mix(h, (uint64_t)t->kind + 1u);
    switch (t->kind) {
    case TY_BUILTIN:
        for (uint32_t i = 0; i < t->as.builtin.len; i++)
            h = hash_mix(h, (uint8_t)t->as.builtin.ptr[i]);
        return h;
    case TY_NOMINAL:
        if (t->as.nominal.decl) {
            const Dcl *d = t->as.nominal.decl;
            if (d->parent && d->parent->name.ptr) {
                for (uint32_t i = 0; i < d->parent->name.len; i++)
                    h = hash_mix(h, (uint8_t)d->parent->name.ptr[i]);
            }
            if (d->name.ptr) {
                for (uint32_t i = 0; i < d->name.len; i++)
                    h = hash_mix(h, (uint8_t)d->name.ptr[i]);
            }
            h = hash_mix(h, (uint64_t)d->kind + 1u);
        }
        for (uint32_t i = 0; i < t->as.nominal.arg_count; i++)
            h = hash_ty(h, t->as.nominal.args[i]);
        return h;
    case TY_TUPLE:
        for (uint32_t i = 0; i < t->as.tuple.count; i++)
            h = hash_ty(h, t->as.tuple.elems[i].type);
        return h;
    default:
        return hash_mix(h, (uint64_t)(uintptr_t)t);
    }
}

static bool is_concrete_ty(const Ty *t) {
    if (!t || !ty_known(t) || ty_is_dependent(t)) return false;
    return (t->flags & (TY_HAS_OPENED | TY_HAS_PACK | TY_HAS_PACK_ELEMENT | TY_HAS_UNKNOWN | TY_HAS_SELF)) == 0;
}

static bool is_swift_nominal(const Ty *t, const char *name) {
    if (!t || t->kind != TY_NOMINAL) return false;
    const Dcl *d = t->as.nominal.decl;
    return d && d->parent && sv_eq_cstr(d->parent->name, "Swift") && sv_eq_cstr(d->name, name);
}

static bool is_swift_array(const Ty *t, const Ty **elem_out) {
    if (!is_swift_nominal(t, "Array") || t->as.nominal.arg_count != 1) return false;
    if (elem_out) *elem_out = t->as.nominal.args[0];
    return true;
}

static bool is_swift_dict(const Ty *t, const Ty **key_out, const Ty **val_out) {
    if (!is_swift_nominal(t, "Dictionary") || t->as.nominal.arg_count != 2) return false;
    if (key_out) *key_out = t->as.nominal.args[0];
    if (val_out) *val_out = t->as.nominal.args[1];
    return true;
}

static bool is_swift_set(const Ty *t, const Ty **elem_out) {
    if (!is_swift_nominal(t, "Set") || t->as.nominal.arg_count != 1) return false;
    if (elem_out) *elem_out = t->as.nominal.args[0];
    return true;
}

static bool is_swift_optional(const Ty *t, const Ty **wrapped_out) {
    if (!is_swift_nominal(t, "Optional") || t->as.nominal.arg_count != 1) return false;
    if (wrapped_out) *wrapped_out = t->as.nominal.args[0];
    return true;
}

static bool is_word_builtin(const Ty *t) {
    return t && t->kind == TY_BUILTIN &&
           (sv_eq_cstr(t->as.builtin, "Word") || sv_eq_cstr(t->as.builtin, "Int64"));
}

static bool is_swift_never(const Ty *t) {
    return is_swift_nominal(t, "Never");
}

static bool is_swift_bool(const Ty *t) {
    return is_swift_nominal(t, "Bool");
}

static bool is_trivial_fixed_ty(IrModule *m, const Ty *t, const GenSig *sig) {
    if (!is_concrete_ty(t)) return false;
    TlClass cls = tl_class(m->cx, t, sig);
    if (!cls.known || !cls.trivial) return false;
    const TlInfo *info = tl_info(m->cx, t, sig);
    return info && info->is.known && info->is.trivial && info->fixed && info->stride > 0 && info->align <= 16;
}

static bool is_trivial_ty(IrModule *m, const Ty *t, const GenSig *sig) {
    if (!is_concrete_ty(t)) return false;
    TlClass cls = tl_class(m->cx, t, sig);
    return cls.known && cls.trivial;
}

static bool can_inline_witness_body(const IrFunc *impl) {
    if (!impl || impl->is_declaration || impl->refused || impl->stage != IR_CANONICAL) return false;
    if (impl->generics || impl->context || impl->defers.count || impl->is_dynamic_replaceable)
        return false;
    if (impl->blocks.count != 1 || !impl->blocks.items[0]->last) return false;
    const IrBlock *bb = impl->blocks.items[0];
    uint32_t n = 0;
    for (const IrInst *ci = bb->first; ci; ci = ci->next) {
        if (++n > 32u) return false;
        switch (ci->op) {
        case IR_INTEGER_LITERAL_OP:
        case IR_FLOAT_LITERAL_OP:
        case IR_STRUCT_OP:
        case IR_STRUCT_EXTRACT_OP:
        case IR_TUPLE_OP:
        case IR_TUPLE_EXTRACT_OP:
        case IR_ENUM_OP:
        case IR_SELECT_ENUM_OP:
        case IR_BUILTIN_OP:
        case IR_COND_FAIL_OP:
        case IR_COPY_VALUE_OP:
        case IR_MOVE_VALUE_OP:
        case IR_UNCHECKED_BITCAST_OP:
        case IR_UNCHECKED_OWNERSHIP_OP:
        case IR_VALUE_CAST_OP:
        case IR_RETURN_OP:
            break;
        default:
            return false;
        }
        for (uint32_t r = 0; r < ci->result_count; r++) {
            if (ci->results[r]->own != IR_NONE) return false;
        }
        if (ci->op == IR_RETURN_OP) return ci->next == NULL;
    }
    return false;
}

static bool splice_witness_body(IrB *cb, const IrFunc *impl, IrValue *const *args,
                                uint32_t argc, Arena *arena, IrValue **ret_out) {
    const IrBlock *bb = impl->blocks.items[0];
    if (bb->params.count != argc) return false;
    uint32_t vcap = impl->value_count;
    IrValue **vmap = ONE_NEW_N(arena, IrValue *, vcap ? vcap : 1);
    for (uint32_t k = 0; k < argc; k++) vmap[bb->params.items[k]->id] = args[k];
    for (const IrInst *ci = bb->first; ci; ci = ci->next) {
        if (ci->op == IR_RETURN_OP) {
            if (ret_out) {
                if (ci->operand_count != 1) return false;
                *ret_out = vmap[ci->operands[0]->id];
                if (!*ret_out) return false;
            }
            return true;
        }
        IrValue **ops = ci->operand_count ? ONE_NEW_N(arena, IrValue *, ci->operand_count) : NULL;
        for (uint32_t k = 0; k < ci->operand_count; k++) {
            uint32_t id = ci->operands[k]->id;
            if (id >= vcap || !vmap[id]) return false;
            ops[k] = vmap[id];
        }
        const Ty **rtypes = NULL;
        uint32_t rcount = 0;
        if (ci->op == IR_BUILTIN_OP && ci->result_count) {
            rtypes = ONE_NEW_N(arena, const Ty *, ci->result_count);
            for (uint32_t r = 0; r < ci->result_count; r++) rtypes[r] = ci->results[r]->ty;
            rcount = ci->result_count;
        }
        IrInst *ni = irb_inst(cb, ci->op, ops, ci->operand_count, &ci->at, rtypes, rcount);
        if (!ni || ni->result_count != ci->result_count) return false;
        for (uint32_t r = 0; r < ci->result_count; r++) vmap[ci->results[r]->id] = ni->results[r];
    }
    return false;
}

static bool try_fold_linear_acc_loop(IrModule *m, IrFunc *f, Arena *arena);

/* Hoists invariant `load [trivial]` instructions rooted at @in_guaranteed
 * trivial parameters (directly or via struct_element_addr chains) to the end
 * of the entry block when the parameter is provably read-only. */
static bool hoist_ing_trivial_param_loads(IrModule *m, IrFunc *f, const IrSig *orig_sig,
                                          Arena *arena) {
    if (!f || !orig_sig || f->blocks.count < 2) return false;
    IrBlock *entry = f->blocks.items[0];
    if (!entry || !entry->last) return false;

    uint32_t vc = f->value_count;
    bool *is_ro_addr = ONE_NEW_N(arena, bool, vc ? vc : 1);
    bool *is_root = ONE_NEW_N(arena, bool, vc ? vc : 1);
    bool any_root = false;

    uint32_t fp = ir_sig_first_param(orig_sig);
    for (uint32_t p = 0; p < orig_sig->param_count && fp + p < entry->params.count; p++) {
        IrValue *pv = entry->params.items[fp + p];
        if (!pv->is_addr || orig_sig->params[p].conv != IR_INDIRECT_IN_GUARANTEED) continue;
        if (!is_trivial_ty(m, pv->ty, NULL)) continue;
        is_ro_addr[pv->id] = true;
        is_root[pv->id] = true;
        any_root = true;
    }
    if (!any_root) return false;

    /* Propagate derived struct_element_addr values (only in entry or loop). */
    bool grown = true;
    while (grown) {
        grown = false;
        for (uint32_t b = 0; b < f->blocks.count; b++) {
            for (const IrInst *ci = f->blocks.items[b]->first; ci; ci = ci->next) {
                if (ci->op == IR_STRUCT_ELEMENT_ADDR_OP && ci->operand_count == 1 &&
                    ci->result_count == 1 && is_ro_addr[ci->operands[0]->id] &&
                    !is_ro_addr[ci->results[0]->id]) {
                    is_ro_addr[ci->results[0]->id] = true;
                    grown = true;
                }
            }
        }
    }

    /* Verify zero mutating or escaping uses of any tracked address. */
    bool *bad_root = ONE_NEW_N(arena, bool, vc ? vc : 1);
    /* Map each derived address back to its root param id. */
    uint32_t *root_of = ONE_NEW_N(arena, uint32_t, vc ? vc : 1);
    for (uint32_t p = 0; p < entry->params.count; p++) {
        IrValue *pv = entry->params.items[p];
        if (is_root[pv->id]) root_of[pv->id] = pv->id;
    }
    grown = true;
    while (grown) {
        grown = false;
        for (uint32_t b = 0; b < f->blocks.count; b++) {
            for (const IrInst *ci = f->blocks.items[b]->first; ci; ci = ci->next) {
                if (ci->op == IR_STRUCT_ELEMENT_ADDR_OP && ci->operand_count == 1 &&
                    ci->result_count == 1 && is_ro_addr[ci->operands[0]->id]) {
                    uint32_t rid = root_of[ci->operands[0]->id];
                    if (root_of[ci->results[0]->id] != rid) {
                        root_of[ci->results[0]->id] = rid;
                        grown = true;
                    }
                }
            }
        }
    }

    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *ci = f->blocks.items[b]->first; ci; ci = ci->next) {
            for (uint32_t k = 0; k < ci->operand_count; k++) {
                uint32_t oid = ci->operands[k]->id;
                if (!is_ro_addr[oid]) continue;
                bool ok = (ci->op == IR_STRUCT_ELEMENT_ADDR_OP && k == 0) ||
                          (ci->op == IR_LOAD_OP && k == 0 && (ci->at.flags & IR_F_TRIVIAL));
                if (!ok) bad_root[root_of[oid]] = true;
            }
        }
    }

    /* Hoist every non-entry load [trivial] of a provably read-only param chain. */
    typedef struct ReplPair { IrValue *old_v; IrValue *new_v; } ReplPair;
    ONE_VEC(ReplPair) repls = {0};
    for (uint32_t b = 1; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        for (IrInst *ci = bb->first; ci; ci = ci->next) {
            if (ci->op != IR_LOAD_OP || ci->operand_count != 1 || ci->result_count != 1) continue;
            if (!(ci->at.flags & IR_F_TRIVIAL)) continue;
            IrValue *addr = ci->operands[0];
            if (addr->id >= vc || !is_ro_addr[addr->id] || bad_root[root_of[addr->id]]) continue;
            if (is_value_scope_pinned(m, f, ci->results[0])) continue;

            /* Collect field chain from root param down to addr. */
            const Dcl *chain[16];
            uint32_t depth = 0;
            IrValue *cur = addr;
            bool ok = true;
            while (!is_root[cur->id]) {
                if (depth >= 16 || !cur->def || cur->def->op != IR_STRUCT_ELEMENT_ADDR_OP ||
                    cur->def->operand_count != 1 || !cur->def->at.decl) {
                    ok = false;
                    break;
                }
                chain[depth++] = cur->def->at.decl;
                cur = cur->def->operands[0];
            }
            if (!ok) continue;

            IrValue *haddr = cur;
            for (int d = (int)depth - 1; d >= 0; d--) {
                IrInst *gep = ir_insert_before(entry->last, IR_STRUCT_ELEMENT_ADDR_OP,
                                               &haddr, 1, &(IrAttrs){.decl = chain[d]}, NULL, 0);
                if (!gep || gep->result_count != 1) { ok = false; break; }
                haddr = gep->results[0];
            }
            if (!ok) continue;
            IrInst *hload = ir_insert_before(entry->last, IR_LOAD_OP, &haddr, 1,
                                             &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
            if (!hload || hload->result_count != 1) continue;
            *ONE_PUSH(arena, &repls) = (ReplPair){ci->results[0], hload->results[0]};
        }
    }
    if (repls.count) {
        uint32_t fvc = f->value_count;
        IrValue **by = ONE_NEW_N(arena, IrValue *, fvc ? fvc : 1);
        for (uint32_t k = 0; k < repls.count; k++) by[repls.items[k].old_v->id] = repls.items[k].new_v;
        ir_replace_uses(f, by);
        for (uint32_t k = 0; k < repls.count; k++) {
            IrInst *old_i = repls.items[k].old_v->def;
            if (old_i && old_i->block && repls.items[k].old_v->uses == 0) {
                IrValue *addr = old_i->operand_count ? old_i->operands[0] : NULL;
                ir_remove(old_i);
                while (addr && addr->def && addr->def->block && addr->uses == 0 &&
                       addr->def->op == IR_STRUCT_ELEMENT_ADDR_OP) {
                    IrValue *prev = addr->def->operand_count ? addr->def->operands[0] : NULL;
                    ir_remove(addr->def);
                    addr = prev;
                }
            }
        }
        return true;
    }
    return false;
}

/* ---- Part C: Array.map / Array.filter / Array.reduce fast paths ---- */

typedef struct HofClosure {
    IrFunc *fn;
    IrValue *caps[HOF_MAX_CAPTURES];
    uint32_t cap_count;
} HofClosure;

static bool trace_hof_closure(IrModule *m, const IrValue *v, HofClosure *out) {
    memset(out, 0, sizeof(*out));
    for (int depth = 0; depth < 6 && v && v->def; depth++) {
        const IrInst *d = v->def;
        if (d->op == IR_CONVERT_ESCAPE_OP || d->op == IR_CONVERT_FUNCTION_OP ||
            d->op == IR_COPY_VALUE_OP || d->op == IR_BEGIN_BORROW_OP ||
            d->op == IR_MOVE_VALUE_OP) {
            if (d->operand_count != 1) return false;
            v = d->operands[0];
            continue;
        }
        if (d->op == IR_THIN_TO_THICK_OP && d->operand_count == 1 &&
            d->operands[0]->def && d->operands[0]->def->op == IR_FUNCTION_REF_OP &&
            d->operands[0]->def->at.func) {
            out->fn = d->operands[0]->def->at.func;
            out->cap_count = 0;
            return true;
        }
        /* A curried static method can still be behind a one-block thunk
         * at the first fusion pass. Map its sole metatype parameter back
         * to this call, leaving construction and destruction in place. */
        IrValue *metatype = NULL;
        if (d->op == IR_APPLY_OP && !d->at.subs && !d->at.sig && d->operand_count == 2 &&
            ty_is(d->operands[1]->ty, TY_METATYPE) && d->operands[0]->def &&
            d->operands[0]->def->op == IR_FUNCTION_REF_OP) {
            const IrFunc *factory = d->operands[0]->def->at.func;
            if (!factory || factory->refused || factory->is_declaration || factory->generics ||
                factory->is_dynamic_replaceable || factory->blocks.count != 1 ||
                !factory->sig || factory->sig->async || factory->sig->error) return false;
            const IrBlock *bb = factory->blocks.items[0];
            const IrInst *ret = bb->last;
            if (bb->params.count != 1 || !ret || ret->op != IR_RETURN_OP ||
                ret->operand_count != 1 || !ret->operands[0]->def) return false;
            const IrInst *pa = ret->operands[0]->def;
            if (pa->op != IR_PARTIAL_APPLY_OP || pa->at.subs || pa->operand_count != 2 ||
                pa->operands[1] != bb->params.items[0]) return false;
            metatype = d->operands[1];
            d = pa;
        }
        if (d->op == IR_PARTIAL_APPLY_OP &&
            !(d->at.flags & IR_F_ISOLATED_ANY) && d->operand_count >= 1 &&
            d->operands[0]->def && d->operands[0]->def->op == IR_FUNCTION_REF_OP &&
            d->operands[0]->def->at.func) {
            IrFunc *fn = d->operands[0]->def->at.func;
            uint32_t nc = d->operand_count - 1u;
            if (nc > HOF_MAX_CAPTURES) return false;
            /* A bound static method captures only its metatype. Its
             * representation can be thick even at a nonescaping use. */
            if (!(d->at.flags & IR_F_ON_STACK) &&
                (nc != 1 || d->at.subs || !ty_is(d->operands[1]->ty, TY_METATYPE) ||
                 !fn->sig || fn->sig->rep != IR_REP_METHOD)) return false;
            for (uint32_t k = 0; k < nc; k++) {
                IrValue *cap = metatype ? metatype : d->operands[1 + k];
                if (!cap || cap->is_addr || cap->own != IR_NONE) return false;
                if (!is_trivial_ty(m, cap->ty, NULL)) return false;
                out->caps[k] = cap;
            }
            out->fn = fn;
            out->cap_count = nc;
            return true;
        }
        return false;
    }
    return false;
}

static bool is_known_pure_stdlib_sym(const char *sym) {
    if (!sym) return false;
    return strcmp(sym, "$sSi22_builtinIntegerLiteralSiBI_tcfC") == 0 ||
           strcmp(sym, "$sSu22_builtinIntegerLiteralSuBI_tcfC") == 0 ||
           strcmp(sym, "$sSb22_builtinBooleanLiteralSbBi1__tcfC") == 0 ||
           strcmp(sym, "$ss17FixedWidthIntegerPsE2apoiyxx_xtFZ") == 0 ||
           strcmp(sym, "$ss17FixedWidthIntegerPsE2asoiyxx_xtFZ") == 0 ||
           strcmp(sym, "$sSi1aoiyS2i_SitFZ") == 0 ||
           strcmp(sym, "$sSi1ooiyS2i_SitFZ") == 0 ||
           strcmp(sym, "$sSi1xoiyS2i_SitFZ") == 0 ||
           strcmp(sym, "$sSi3aggoiyS2i_SitFZ") == 0 ||
           strcmp(sym, "$sSi3alloiyS2i_SitFZ") == 0 ||
           strcmp(sym, "$sSi2eeoiySbSi_SitFZ") == 0 ||
           strcmp(sym, "$sSi2neoiySbSi_SitFZ") == 0 ||
           strcmp(sym, "$sSi1loiySbSi_SitFZ") == 0 ||
           strcmp(sym, "$sSi2leoiySbSi_SitFZ") == 0 ||
           strcmp(sym, "$sSi1goiySbSi_SitFZ") == 0 ||
           strcmp(sym, "$sSi2geoiySbSi_SitFZ") == 0 ||
           strcmp(sym, "$sSb1nopyS2bFZ") == 0 ||
           strcmp(sym, "$sSd1poiyS2d_SdtFZ") == 0 ||
           strcmp(sym, "$sSd1soiyS2d_SdtFZ") == 0 ||
           strcmp(sym, "$sSd1moiyS2d_SdtFZ") == 0 ||
           strcmp(sym, "$sSd1doiyS2d_SdtFZ") == 0 ||
           strcmp(sym, "$sSd1loiySbSd_SdtFZ") == 0 ||
           strcmp(sym, "$sSd2leoiySbSd_SdtFZ") == 0 ||
           strcmp(sym, "$sSd1goiySbSd_SdtFZ") == 0 ||
           strcmp(sym, "$sSd2geoiySbSd_SdtFZ") == 0 ||
           strcmp(sym, "$sSd2eeoiySbSd_SdtFZ") == 0 ||
           strcmp(sym, "$sSd2neoiySbSd_SdtFZ") == 0 ||
           strcmp(sym, "$sSd20_builtinFloatLiteralSdBf64__tcfC") == 0 ||
           strcmp(sym, "$sSf20_builtinFloatLiteralSfBf64__tcfC") == 0 ||
           strcmp(sym, "$sSf20_builtinFloatLiteralSfBf32__tcfC") == 0 ||
           strcmp(sym, "$sSd22_builtinIntegerLiteralSdBI_tcfC") == 0 ||
           strcmp(sym, "$sSf22_builtinIntegerLiteralSfBI_tcfC") == 0 ||
           strcmp(sym, "$sSdySdSicfC") == 0 ||
           strcmp(sym, "$sSdySds5Int64VcfC") == 0 ||
           strcmp(sym, "$sSfySfSicfC") == 0 ||
           strcmp(sym, "$sSfySfs5Int64VcfC") == 0 ||
           strcmp(sym, "$sSdySdSfcfC") == 0 ||
           strcmp(sym, "$sSfySfSdcfC") == 0 ||
           strcmp(sym, "$sSf1poiyS2f_SftFZ") == 0 ||
           strcmp(sym, "$sSf1soiyS2f_SftFZ") == 0 ||
           strcmp(sym, "$sSf1moiyS2f_SftFZ") == 0 ||
           strcmp(sym, "$sSf1doiyS2f_SftFZ") == 0 ||
           strcmp(sym, "$sSf1loiySbSf_SftFZ") == 0 ||
           strcmp(sym, "$sSf2leoiySbSf_SftFZ") == 0 ||
           strcmp(sym, "$sSf1goiySbSf_SftFZ") == 0 ||
           strcmp(sym, "$sSf2geoiySbSf_SftFZ") == 0 ||
           strcmp(sym, "$sSf2eeoiySbSf_SftFZ") == 0 ||
           strcmp(sym, "$sSf2neoiySbSf_SftFZ") == 0;
}

/* Fusion can keep a call to a specialized scalar leaf even when it must
 * remain out of line. Only the indirect return slot may be written. */
static bool is_scalar_leaf(const IrFunc *fn) {
    const IrSig *sig = fn->sig;
    if (!fn->spec_origin || fn->is_declaration || fn->refused || fn->file_bound ||
        fn->is_dynamic_replaceable || fn->stage != IR_CANONICAL || fn->context ||
        !sig || sig->async || sig->error || sig->coro != IR_CORO_NONE || sig->generics ||
        sig->caller_iso || sig->erased_iso || sig->rep != IR_REP_THIN ||
        sig->result_count != 1 || !fn->blocks.count || fn->blocks.count > HOF_MAX_BLOCKS)
        return false;
    for (uint32_t k = 0; k < sig->param_count; ++k)
        if (sig->params[k].conv != IR_IN_TRIVIAL || sig->params[k].isolated) return false;
    const IrValue *out = NULL;
    if (sig->results[0].conv == IR_INDIRECT_OUT)
        out = fn->blocks.items[0]->params.items[0];
    else if (sig->results[0].conv != IR_OUT_TRIVIAL) return false;
    uint32_t budget = HOF_MAX_INSTS;
    for (uint32_t b = 0; b < fn->blocks.count; ++b) {
        for (const IrInst *i = fn->blocks.items[b]->first; i; i = i->next) {
            if (!budget--) return false;
            switch (i->op) {
            case IR_INTEGER_LITERAL_OP: case IR_FLOAT_LITERAL_OP:
            case IR_STRUCT_OP: case IR_STRUCT_EXTRACT_OP:
            case IR_TUPLE_OP: case IR_TUPLE_EXTRACT_OP:
            case IR_BR_OP: case IR_COND_BR_OP: case IR_RETURN_OP:
                break;
            case IR_STORE_OP:
                if (i->operands[1] != out || !(i->at.flags & IR_F_TRIVIAL)) return false;
                break;
            case IR_BUILTIN_OP:
                if (ir_effects_builtin(i) != IR_EFF_NONE) return false;
                break;
            default:
                return false;
            }
        }
    }
    return true;
}

static bool is_allowed_hof_closure_inst(IrModule *m, const IrInst *ci) {
    /* Never splice raw-only instructions. */
    if (ir_op_info[ci->op].flags & IR_OPF_RAW) return false;
    switch (ci->op) {
    case IR_ALLOC_STACK_OP:
    case IR_DEALLOC_STACK_OP:
    case IR_INTEGER_LITERAL_OP:
    case IR_FLOAT_LITERAL_OP:
    case IR_METATYPE_OP:
    case IR_FUNCTION_REF_OP:
    case IR_STRUCT_OP:
    case IR_STRUCT_EXTRACT_OP:
    case IR_TUPLE_OP:
    case IR_TUPLE_EXTRACT_OP:
    case IR_ENUM_OP:
    case IR_SELECT_ENUM_OP:
    case IR_BUILTIN_OP:
    case IR_COND_FAIL_OP:
    case IR_COPY_VALUE_OP:
    case IR_MOVE_VALUE_OP:
    case IR_UNCHECKED_BITCAST_OP:
    case IR_UNCHECKED_OWNERSHIP_OP:
    case IR_VALUE_CAST_OP:
    case IR_BR_OP:
    case IR_COND_BR_OP:
    case IR_SWITCH_ENUM_OP:
    case IR_SWITCH_VALUE_OP:
    case IR_RETURN_OP:
    case IR_UNREACHABLE_OP:
        return true;
    case IR_TUPLE_ELEMENT_ADDR_OP:
        /* A checked arithmetic helper can split a trivial result tuple
         * into local slots before forwarding the value. */
        return ci->operand_count == 1 && ci->operands[0]->def &&
               ci->operands[0]->def->op == IR_ALLOC_STACK_OP &&
               is_trivial_ty(m, ci->operands[0]->ty, NULL);
    case IR_LOAD_OP:
    case IR_STORE_OP:
        return (ci->at.flags & IR_F_TRIVIAL) != 0;
    case IR_WITNESS_METHOD_OP:
        return ci->at.decl && sv_eq_cstr(ci->at.decl->name, "&*") &&
               is_swift_nominal(ci->at.ty, "Int");
    case IR_APPLY_OP: {
        const IrValue *cv = ci->operands[0];
        if (!cv || !cv->def) return false;
        if (cv->def->op == IR_FUNCTION_REF_OP && cv->def->at.func) {
            const IrFunc *target = cv->def->at.func;
            return is_known_pure_stdlib_sym(target->symbol) || is_scalar_leaf(target);
        }
        if (cv->def->op == IR_WITNESS_METHOD_OP && cv->def->at.decl &&
            sv_eq_cstr(cv->def->at.decl->name, "&*") &&
            is_swift_nominal(cv->def->at.ty, "Int")) {
            return true;
        }
        return false;
    }
    default:
        (void)m;
        return false;
    }
}

static bool validate_hof_closure(IrModule *m, const HofClosure *cl, uint32_t fixed_params,
                                      uint32_t err_param_idx) {
    const IrFunc *fn = cl->fn;
    if (!fn || fn->is_declaration || fn->refused || fn->generics || fn->context ||
        fn->defers.count || fn->is_dynamic_replaceable)
        return false;
    if (has_debug_vars(m) && fn->scopes.count) return false;
    if (!fn->sig || fn->sig->async || fn->sig->coro != IR_CORO_NONE || fn->sig->caller_iso)
        return false;
    if (!fn->blocks.count || fn->blocks.count > HOF_MAX_BLOCKS || !fn->blocks.items[0]->last)
        return false;
    const IrBlock *entry = fn->blocks.items[0];
    if (entry->params.count != fixed_params + cl->cap_count) return false;
    if (err_param_idx != UINT32_MAX) {
        if (err_param_idx >= entry->params.count || entry->params.items[err_param_idx]->uses != 0)
            return false;
    }
    for (uint32_t k = 0; k < cl->cap_count; k++) {
        const IrValue *pv = entry->params.items[fixed_params + k];
        if (pv->is_addr || pv->own != IR_NONE || pv->ty != cl->caps[k]->ty) return false;
    }

    if (fn->blocks.count == 1) {
        uint32_t n = 0;
        for (const IrInst *ci = entry->first; ci; ci = ci->next) {
            if (++n > HOF_MAX_INSTS) return false;
            if (!is_allowed_hof_closure_inst(m, ci)) return false;
            if (ci->op == IR_BR_OP || ci->op == IR_COND_BR_OP ||
                ci->op == IR_SWITCH_ENUM_OP || ci->op == IR_SWITCH_VALUE_OP)
                return false;
            for (uint32_t r = 0; r < ci->result_count; r++) {
                if (ci->results[r]->own != IR_NONE) return false;
            }
            if (ci->op == IR_RETURN_OP) return ci->next == NULL;
        }
        return false;
    }

    /* Multi-block acyclic closure validation in reverse-postorder with exact
     * LIFO stack balance across every path. */
    Arena tmp;
    arena_init(&tmp, 16u * 1024u);
    uint32_t topo_n = 0;
    IrBlock *const *topo = ir_order((IrFunc *)fn, &tmp, &topo_n);
    bool ok = false;
    if (topo && topo_n > 0 && topo_n <= HOF_MAX_BLOCKS && topo[0] == entry) {
        uint32_t *blk_pos = ONE_NEW_N(&tmp, uint32_t, fn->block_count ? fn->block_count : 1);
        for (uint32_t d = 0; d < fn->block_count; d++) blk_pos[d] = topo_n;
        for (uint32_t d = 0; d < topo_n; d++) {
            if (topo[d]->id < fn->block_count) blk_pos[topo[d]->id] = d;
        }
        const IrValue *blk_in[HOF_MAX_BLOCKS][12];
        uint32_t blk_depth[HOF_MAX_BLOCKS];
        bool blk_seen[HOF_MAX_BLOCKS];
        memset(blk_depth, 0, sizeof blk_depth);
        memset(blk_seen, 0, sizeof blk_seen);
        blk_seen[0] = true;

        uint32_t total_insts = 0;
        uint32_t alloc_count = 0;
        uint32_t ret_count = 0;
        ok = true;
        for (uint32_t b = 0; b < topo_n && ok; b++) {
            const IrBlock *bb = topo[b];
            if (!bb || !bb->last || !blk_seen[b]) { ok = false; break; }
            for (uint32_t p = 0; p < bb->params.count; p++) {
                if (bb->params.items[p]->own != IR_NONE) { ok = false; break; }
            }
            const IrValue *stk[12];
            uint32_t depth = blk_depth[b];
            for (uint32_t k = 0; k < depth; k++) stk[k] = blk_in[b][k];

            for (const IrInst *ci = bb->first; ci && ok; ci = ci->next) {
                if (++total_insts > HOF_MAX_INSTS || !is_allowed_hof_closure_inst(m, ci)) {
                    ok = false;
                    break;
                }
                for (uint32_t r = 0; r < ci->result_count; r++) {
                    if (ci->results[r]->own != IR_NONE) { ok = false; break; }
                }
                if (!ok) break;
                if (ci->op == IR_ALLOC_STACK_OP) {
                    if (++alloc_count > 12u || depth >= 12u ||
                        !is_trivial_ty(m, ci->results[0]->ty, NULL)) {
                        ok = false;
                        break;
                    }
                    stk[depth++] = ci->results[0];
                } else if (ci->op == IR_DEALLOC_STACK_OP) {
                    if (!depth || stk[depth - 1] != ci->operands[0]) { ok = false; break; }
                    depth--;
                }
                if (ci->op == IR_RETURN_OP) {
                    if (depth != 0 || ci->next != NULL) { ok = false; break; }
                    ret_count++;
                }
                for (uint32_t s = 0; s < ci->at.succ_count; s++) {
                    const IrBlock *dst = ci->at.succs[s].block;
                    if (!dst || dst->id >= fn->block_count) { ok = false; break; }
                    uint32_t dst_idx = blk_pos[dst->id];
                    if (dst_idx <= b || dst_idx >= topo_n) { ok = false; break; }
                    if (!blk_seen[dst_idx]) {
                        blk_seen[dst_idx] = true;
                        blk_depth[dst_idx] = depth;
                        for (uint32_t k = 0; k < depth; k++) blk_in[dst_idx][k] = stk[k];
                    } else {
                        if (blk_depth[dst_idx] != depth) { ok = false; break; }
                        for (uint32_t k = 0; k < depth; k++) {
                            if (blk_in[dst_idx][k] != stk[k]) { ok = false; break; }
                        }
                    }
                }
            }
        }
        if (ret_count == 0) ok = false;
    }
    arena_free(&tmp);
    return ok;
}

static bool splice_hof_closure_inst(IrB *cb, const IrInst *ci,
                                    IrValue *const *vmap, uint32_t vcap,
                                    IrBlock *const *bmap, IrBlock *const *topo, uint32_t topo_n,
                                    Arena *arena, IrValue **vmap_out) {
    IrValue **ops = ci->operand_count ? ONE_NEW_N(arena, IrValue *, ci->operand_count) : NULL;
    for (uint32_t k = 0; k < ci->operand_count; k++) {
        uint32_t id = ci->operands[k]->id;
        if (id >= vcap || !vmap[id]) return false;
        ops[k] = vmap[id];
    }
    IrAttrs at = ci->at;
    if (ci->op == IR_ALLOC_STACK_OP) at.decl = NULL;
    if (at.succ_count) {
        IrSucc *ns = ONE_NEW_N(arena, IrSucc, at.succ_count);
        for (uint32_t s = 0; s < at.succ_count; s++) {
            ns[s] = at.succs[s];
            uint32_t idx = topo_n;
            for (uint32_t d = 0; d < topo_n; d++) {
                if (topo[d] == at.succs[s].block) { idx = d; break; }
            }
            if (idx >= topo_n || !bmap[idx]) return false;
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
    IrInst *ni = irb_inst(cb, ci->op, ops, ci->operand_count, &at, rtypes, rcount);
    if (!ni || ni->result_count != ci->result_count) return false;
    for (uint32_t r = 0; r < ci->result_count; r++) vmap_out[ci->results[r]->id] = ni->results[r];
    return true;
}

static bool splice_hof_closure(IrB *cb, const HofClosure *cl, IrValue *const *fixed_args,
                               uint32_t fixed_count, Arena *arena, IrValue **ret_out) {
    const IrFunc *fn = cl->fn;
    const IrBlock *entry = fn->blocks.items[0];
    uint32_t vcap = fn->value_count;
    IrValue **vmap = ONE_NEW_N(arena, IrValue *, vcap ? vcap : 1);
    for (uint32_t k = 0; k < fixed_count; k++) {
        vmap[entry->params.items[k]->id] = fixed_args[k];
    }
    for (uint32_t k = 0; k < cl->cap_count; k++) {
        vmap[entry->params.items[fixed_count + k]->id] = cl->caps[k];
    }

    if (fn->blocks.count == 1) {
        for (const IrInst *ci = entry->first; ci; ci = ci->next) {
            if (ci->op == IR_RETURN_OP) {
                if (ret_out) {
                    if (ci->operand_count != 1) return false;
                    *ret_out = vmap[ci->operands[0]->id];
                    if (!*ret_out) return false;
                }
                return true;
            }
            if (!splice_hof_closure_inst(cb, ci, vmap, vcap, NULL, NULL, 0, arena, vmap))
                return false;
        }
        return false;
    }

    uint32_t topo_n = 0;
    IrBlock *const *topo = ir_order((IrFunc *)fn, arena, &topo_n);
    if (!topo || !topo_n || topo_n > HOF_MAX_BLOCKS) return false;

    IrBlock *cont_bb = irb_block(cb);
    IrValue *ret_param = NULL;
    if (ret_out) {
        const Ty *ret_ty = NULL;
        for (uint32_t b = 0; b < topo_n && !ret_ty; b++) {
            for (const IrInst *ci = topo[b]->first; ci; ci = ci->next) {
                if (ci->op == IR_RETURN_OP && ci->operand_count == 1) {
                    ret_ty = ci->operands[0]->ty;
                    break;
                }
            }
        }
        if (!ret_ty) return false;
        ret_param = irb_param(cb, cont_bb, ret_ty, false, IR_NONE);
    }

    IrBlock **bmap = ONE_NEW_N(arena, IrBlock *, topo_n);
    for (uint32_t b = 0; b < topo_n; b++) {
        bmap[b] = irb_block(cb);
        if (b > 0) {
            const IrBlock *cbb = topo[b];
            for (uint32_t p = 0; p < cbb->params.count; p++) {
                const IrValue *cp = cbb->params.items[p];
                vmap[cp->id] = irb_param(cb, bmap[b], cp->ty, cp->is_addr, cp->own);
            }
        }
    }

    irb_br(cb, bmap[0], NULL, 0);
    for (uint32_t b = 0; b < topo_n; b++) {
        const IrBlock *cbb = topo[b];
        irb_at(cb, bmap[b]);
        for (const IrInst *ci = cbb->first; ci; ci = ci->next) {
            if (ci->op == IR_RETURN_OP) {
                if (ret_out) {
                    if (ci->operand_count != 1) return false;
                    IrValue *rv = vmap[ci->operands[0]->id];
                    if (!rv) return false;
                    irb_br(cb, cont_bb, &rv, 1);
                } else {
                    if (ci->operand_count != 0) return false;
                    irb_br(cb, cont_bb, NULL, 0);
                }
                break;
            }
            if (!splice_hof_closure_inst(cb, ci, vmap, vcap, bmap, topo, topo_n, arena, vmap))
                return false;
        }
    }
    irb_at(cb, cont_bb);
    if (ret_out) *ret_out = ret_param;
    return true;
}

/* Extracts the Builtin.Word bit pattern from a Swift.Array<T> value by walking
 * its three single-field wrapper structs: Array._buffer._storage.rawValue. */
static IrValue *emit_array_raw_bits(IrB *cb, IrValue *arr_val) {
    IrValue *cur = arr_val;
    for (int depth = 0; depth < 4; depth++) {
        if (cur->ty && cur->ty->kind == TY_BUILTIN && sv_eq_cstr(cur->ty->as.builtin, "BridgeObject")) {
            const Ty *word_ty = ty_builtin(cb->m->cx, "Word");
            return irb_inst(cb, IR_BUILTIN_OP, &cur, 1,
                            &(IrAttrs){.text = sv_from_cstr("castBitPatternFromBridgeObject")},
                            &word_ty, 1)->results[0];
        }
        const Dcl *decl = cur->ty ? ty_decl(cur->ty) : NULL;
        if (!decl || decl->kind != DCL_STRUCT) return NULL;
        DclList fields = {0};
        if (!dcl_fields(cb->m->cx, decl, &fields) || fields.count != 1) return NULL;
        IrInst *ex = irb_inst(cb, IR_STRUCT_EXTRACT_OP, &cur, 1,
                              &(IrAttrs){.decl = fields.items[0]}, NULL, 0);
        if (!ex || ex->result_count != 1) return NULL;
        cur = ex->results[0];
    }
    return NULL;
}

static bool can_extract_array_raw_bits(IrModule *m, const Ty *arr_ty) {
    const Ty *cur = arr_ty;
    for (int depth = 0; depth < 4; depth++) {
        if (cur && cur->kind == TY_BUILTIN && sv_eq_cstr(cur->as.builtin, "BridgeObject"))
            return true;
        const Dcl *decl = cur ? ty_decl(cur) : NULL;
        if (!decl || decl->kind != DCL_STRUCT) return false;
        DclList fields;
        if (!dcl_fields(m->cx, decl, &fields) || fields.count != 1) return false;
        cur = ty_of_member(m->cx, cur, fields.items[0], NULL);
    }
    return false;
}

static IrFunc *get_or_make_alloc_uninit_array(IrModule *m, const Ty *arr_ty) {
    IrFunc *fn = ir_find_func(m, k_sym_alloc_uninit_array);
    if (fn && fn->sig && fn->sig->param_count == 1 && fn->sig->result_count == 2 &&
        fn->sig->generics && fn->sig->generics->param_count == 1) {
        return fn;
    }
    const Dcl *arr_dcl = ty_decl(arr_ty);
    if (!arr_dcl) return NULL;
    uint32_t dc = 1;
    GenParam gp = {0};
    const GenSig *gsig = ty_sig(m->cx, &dc, 1, &gp, NULL, 0);
    if (!gsig) return NULL;
    const Ty *p0 = ty_param(m->cx, 0, 0, false);
    const Ty *arr_p = ty_nominal(m->cx, arr_dcl, &p0, 1);
    const Ty *word_ty = ty_builtin(m->cx, "Word");
    const Ty *raw_ty = ty_builtin(m->cx, "RawPointer");
    IrSlotTy param = {.ty = word_ty, .conv = IR_IN_TRIVIAL};
    IrSlotTy results[2] = {
        {.ty = arr_p, .conv = IR_OUT_OWNED},
        {.ty = raw_ty, .conv = IR_OUT_TRIVIAL},
    };
    IrSig s = {
        .rep = IR_REP_THIN, .generics = gsig,
        .params = &param, .param_count = 1,
        .results = results, .result_count = 2,
    };
    const IrSig *sig = ir_sig(m->cx, &s);
    if (!sig) return NULL;
    return ir_func(m, k_sym_alloc_uninit_array, IR_EXTERNAL, sig, NULL);
}

static IrValue *emit_word_lit(IrB *cb, uint64_t val) {
    char buf[32];
    int len = snprintf(buf, sizeof buf, "%llu", (unsigned long long)val);
    StrView text = arena_copy_sv(cb->m->cx->arena, sv_make(buf, (uint32_t)len));
    const Ty *word_ty = ty_builtin(cb->m->cx, "Word");
    return irb_inst(cb, IR_INTEGER_LITERAL_OP, NULL, 0,
                    &(IrAttrs){.ty = word_ty, .text = text}, NULL, 0)->results[0];
}

static IrValue *emit_word_bin(IrB *cb, const char *bi, IrValue *a, IrValue *b, const Ty *res_ty) {
    IrValue *ops[2] = {a, b};
    return irb_inst(cb, IR_BUILTIN_OP, ops, 2,
                    &(IrAttrs){.text = sv_from_cstr(bi)}, &res_ty, 1)->results[0];
}

static IrValue *emit_is_nonnative_check(IrB *cb, IrValue *bits) {
    const Ty *word_ty = ty_builtin(cb->m->cx, "Word");
    const Ty *i1_ty = ty_builtin(cb->m->cx, "Int1");
    IrValue *zero = emit_word_lit(cb, 0);
    IrValue *mask = emit_word_lit(cb, SPEC_BRIDGE_NONNATIVE_MASK);
    IrValue *masked = emit_word_bin(cb, "and_Word", bits, mask, word_ty);
    IrValue *nonnative = emit_word_bin(cb, "cmp_ne_Word", masked, zero, i1_ty);
    IrValue *is_zero = emit_word_bin(cb, "cmp_eq_Word", bits, zero, i1_ty);
    return emit_word_bin(cb, "or_Int1", nonnative, is_zero, i1_ty);
}

static IrValue *emit_array_base_and_count(IrB *cb, IrValue *bits, const Ty *elem_ty,
                                          IrValue **cnt_out, IrValue **elems_out) {
    const Ty *word_ty = ty_builtin(cb->m->cx, "Word");
    const Ty *raw_ty = ty_builtin(cb->m->cx, "RawPointer");
    IrValue *amask = emit_word_lit(cb, SPEC_BRIDGE_ADDR_MASK);
    IrValue *addr_w = emit_word_bin(cb, "and_Word", bits, amask, word_ty);
    IrValue *base_ptr = irb_inst(cb, IR_BUILTIN_OP, &addr_w, 1,
                                 &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")},
                                 &raw_ty, 1)->results[0];
    IrValue *cnt_off = emit_word_lit(cb, (uint64_t)SPEC_ARRAY_COUNT_OFFSET);
    IrValue *cnt_ops[2] = {base_ptr, cnt_off};
    IrValue *cnt_raw = irb_inst(cb, IR_INDEX_RAW_POINTER_OP, cnt_ops, 2, NULL, NULL, 0)->results[0];
    IrValue *cnt_addr = irb_inst(cb, IR_POINTER_TO_ADDRESS_OP, &cnt_raw, 1,
                                 &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
    *cnt_out = irb_inst(cb, IR_LOAD_OP, &cnt_addr, 1,
                        &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];

    IrValue *el_off = emit_word_lit(cb, (uint64_t)SPEC_ARRAY_ELEMS_OFFSET);
    IrValue *el_ops[2] = {base_ptr, el_off};
    IrValue *el_raw = irb_inst(cb, IR_INDEX_RAW_POINTER_OP, el_ops, 2, NULL, NULL, 0)->results[0];
    *elems_out = irb_inst(cb, IR_POINTER_TO_ADDRESS_OP, &el_raw, 1,
                          &(IrAttrs){.ty = elem_ty}, NULL, 0)->results[0];
    return cnt_addr;
}

static void replace_value_and_scopes(IrFunc *f, Arena *arena, IrValue *old_v, IrValue *new_v) {
    uint32_t vc = f->value_count;
    IrValue **by = ONE_NEW_N(arena, IrValue *, vc ? vc : 1);
    by[old_v->id] = new_v;
    ir_replace_uses(f, by);
    for (uint32_t s = 0; s < f->scopes.count; s++) {
        if (f->scopes.items[s]->value == old_v) f->scopes.items[s]->value = new_v;
    }
}

static void split_block_after(IrFunc *f, IrInst *call, IrBlock *cont_bb) {
    (void)f;
    IrBlock *bb = call->block;
    IrInst *after = call->next;
    IrInst *orig_last = bb->last;
    cont_bb->first = after;
    cont_bb->last = after ? orig_last : NULL;
    if (after) after->prev = NULL;
    ir_opt_set_tail_block(after, cont_bb);
    bb->last = call->prev;
    if (call->prev) call->prev->next = NULL;
    else bb->first = NULL;
    call->prev = call->next = NULL;
    call->block = NULL;
}

static bool clone_call_into_block(IrB *cb, const IrInst *orig_call, IrInst **out_call) {
    IrInst *nc = irb_inst(cb, IR_APPLY_OP, orig_call->operands, orig_call->operand_count,
                          &orig_call->at, NULL, 0);
    if (out_call) *out_call = nc;
    return nc != NULL && nc->result_count == orig_call->result_count;
}

static bool parse_i64_lit_bits(const IrValue *v, uint64_t *bits_out);

typedef struct LiteralMap {
    IrValue *base;
    IrInst *finish;
    uint64_t width;
} LiteralMap;

/* Prove that a transform creates one fixed-width literal, writes each
 * element exactly once and returns it without exposing its storage. */
static bool match_literal_map(IrModule *m, const HofClosure *cl, const Ty *src, const Ty *dst,
                              const Ty *elem, LiteralMap *lit) {
    IrFunc *fn = cl->fn;
    if (!fn || fn->is_declaration || fn->refused || fn->generics || fn->context ||
        fn->is_dynamic_replaceable || fn->defers.count || fn->stage != IR_CANONICAL ||
        !fn->sig || fn->sig->async || fn->sig->coro != IR_CORO_NONE || fn->sig->caller_iso ||
        fn->blocks.count != 1) return false;
    IrBlock *body = fn->blocks.items[0];
    IrValue **p = body->params.items;
    if (body->params.count != 2 + cl->cap_count || !p[0]->is_addr || p[0]->ty != dst ||
        p[0]->uses != 1 || !p[1]->is_addr || p[1]->ty != src) return false;
    for (uint32_t j = 0; j < cl->cap_count; j++)
        if (p[2 + j]->is_addr || p[2 + j]->ty != cl->caps[j]->ty) return false;

    IrInst *i = body->first;
    if (!i || i->op != IR_INTEGER_LITERAL_OP || i->results[0]->uses != 1 ||
        !parse_i64_lit_bits(i->results[0], &lit->width) ||
        !lit->width || lit->width > 64) return false;
    IrInst *ref = i->next;
    if (!ref || ref->op != IR_FUNCTION_REF_OP || !ref->at.func || !ref->at.func->symbol ||
        ref->results[0]->uses != 1 || strcmp(ref->at.func->symbol, k_sym_alloc_uninit_array)) return false;
    IrInst *alloc = ref->next;
    if (!alloc || alloc->op != IR_APPLY_OP || alloc->operand_count != 2 || alloc->result_count != 2 ||
        alloc->operands[0] != ref->results[0] || alloc->operands[1] != i->results[0] ||
        alloc->results[0]->ty != dst || alloc->results[0]->uses != 1 || alloc->results[1]->uses != 1 ||
        !alloc->next || alloc->next->op != IR_POINTER_TO_ADDRESS_OP ||
        alloc->next->operands[0] != alloc->results[1] || alloc->next->results[0]->ty != elem) return false;
    lit->base = alloc->next->results[0];
    uint32_t n = 0;
    uint64_t stores = 0;
    for (i = alloc->next->next; i && i->op != IR_FUNCTION_REF_OP; i = i->next) {
        if (++n > HOF_MAX_INSTS) return false;
        switch (i->op) {
        case IR_INTEGER_LITERAL_OP: case IR_FLOAT_LITERAL_OP:
        case IR_STRUCT_OP: case IR_STRUCT_EXTRACT_OP:
        case IR_TUPLE_OP: case IR_TUPLE_EXTRACT_OP:
            break;
        case IR_LOAD_OP:
            if (i->operands[0] != p[1] || !(i->at.flags & IR_F_TRIVIAL)) return false;
            break;
        case IR_INDEX_ADDR_OP:
            if (i->operands[0] != lit->base) return false;
            break;
        case IR_STORE_OP: {
            IrValue *addr = i->operands[1];
            uint64_t index = 0;
            if (!(i->at.flags & IR_F_TRIVIAL) || i->operands[0]->ty != elem ||
                (addr != lit->base && (!addr->def || addr->def->op != IR_INDEX_ADDR_OP ||
                 !parse_i64_lit_bits(addr->def->operands[1], &index))) ||
                index != stores || stores >= lit->width) return false;
            stores++;
            break;
        }
        default: return false;
        }
    }
    lit->finish = i;
    if (stores != lit->width || !i || !i->at.func || !i->at.func->decl ||
        !dcl_is_known(m->cx, i->at.func->decl, DCL_K_FINALIZE_ARRAY)) return false;
    IrInst *finish = i->next;
    if (!finish || finish->op != IR_APPLY_OP || finish->operand_count != 2 ||
        finish->operands[0] != i->results[0] || finish->operands[1] != alloc->results[0] ||
        finish->result_count != 1) return false;
    IrInst *store = finish->next;
    return store && store->op == IR_STORE_OP && (store->at.flags & IR_F_INIT) &&
           store->operands[0] == finish->results[0] && store->operands[1] == p[0] &&
           store->next == body->last && body->last->op == IR_RETURN_OP && !body->last->operand_count;
}

static bool emit_literal_map(IrB *b, Arena *arena, const HofClosure *cl, const LiteralMap *lit,
                             IrValue *src, IrValue *dst) {
    uint32_t cap = cl->fn->value_count;
    IrValue **map = ONE_NEW_N(arena, IrValue *, cap);
    IrValue **p = cl->fn->blocks.items[0]->params.items;
    map[p[1]->id] = src;
    map[lit->base->id] = dst;
    for (uint32_t j = 0; j < cl->cap_count; j++) map[p[2 + j]->id] = cl->caps[j];
    for (IrInst *i = lit->base->def->next; i != lit->finish; i = i->next)
        if (!splice_hof_closure_inst(b, i, map, cap, NULL, NULL, 0, arena, map)) return false;
    return true;
}

static bool is_swift_array_slice(const Ty *t, const Ty **elem_out);
static IrValue *emit_load_word_at_off(IrB *cb, IrValue *addr, int64_t byte_off);

static bool try_specialize_array_map(IrModule *m, IrFunc *f, IrInst *call, Arena *arena,
                                     IrInst **slow_call_out, bool flatten) {
    if (!(call->at.flags & IR_F_NOTHROW) || call->result_count != 1 ||
        call->operand_count != (flatten ? 3u : 4u))
        return false;
    const Substs *subs = call->at.subs;
    if (!subs || !subs->sig || subs->sig->param_count != (flatten ? 2u : 3u)) return false;
    const Ty *src_arr_ty = subs->types[0];
    const Ty *dst_elem_ty = subs->types[1];
    const Ty *src_elem_ty = NULL;
    bool slice = !flatten && is_swift_array_slice(src_arr_ty, &src_elem_ty);
    if (slice) {
        const TlInfo *layout = tl_info(m->cx, src_arr_ty, f->generics);
        const IrFunc *map = call->operands[0]->def->at.func;
        if ((call->at.flags & IR_F_IMPLICIT) || !map->decl || !map->decl->image || !map->sig ||
            map->sig->param_count != 2 || map->sig->params[1].conv != IR_INDIRECT_IN_GUARANTEED ||
            !call->operands[3]->is_addr || call->operands[3]->ty != src_arr_ty ||
            !layout || !layout->fixed || layout->size != 32 || layout->align != 8) return false;
    } else if (!is_swift_array(src_arr_ty, &src_elem_ty) || !can_extract_array_raw_bits(m, src_arr_ty))
        return false;
    if (flatten) {
        if (subs->types[1] != call->results[0]->ty || !is_swift_array(subs->types[1], &dst_elem_ty))
            return false;
    } else if (!is_swift_never(subs->types[2])) return false;
    if (!is_trivial_fixed_ty(m, src_elem_ty, f->generics) ||
        !is_trivial_fixed_ty(m, dst_elem_ty, f->generics))
        return false;
    const Ty *dst_arr_ty = call->results[0]->ty;
    if (!is_swift_array(dst_arr_ty, NULL) || !can_extract_array_raw_bits(m, dst_arr_ty)) return false;

    if (call->result_count && is_value_scope_pinned(m, f, call->results[0])) return false;
    HofClosure cl;
    LiteralMap lit = {.width = 1};
    if (!trace_hof_closure(m, call->operands[flatten ? 1 : 2], &cl)) return false;
    if (flatten) {
        if (!match_literal_map(m, &cl, src_elem_ty, dst_arr_ty, dst_elem_ty, &lit)) return false;
    } else if (!validate_hof_closure(m, &cl, 3u, 1u)) return false;
    IrFunc *alloc_fn = get_or_make_alloc_uninit_array(m, dst_arr_ty);
    if (!alloc_fn) return false;

    IrValue *orig_res = call->results[0];
    IrValue *self_addr = call->operands[call->operand_count - 1];
    IrValue *borrowed_arr = (self_addr->def && self_addr->def->op == IR_STORE_BORROW_OP &&
                             self_addr->def->operand_count == 2 &&
                             self_addr->def->operands[0]->own == IR_GUARANTEED)
                                ? self_addr->def->operands[0]
                                : NULL;

    IrBlock *entry_bb = call->block;
    IrB cb = {.m = m, .f = f, .block = entry_bb, .loc = call->loc, .scope = call->scope};
    IrBlock *bb_slow = irb_block(&cb);
    IrBlock *bb_fast = irb_block(&cb);
    IrBlock *bb_hdr = irb_block(&cb);
    IrBlock *bb_body = irb_block(&cb);
    IrBlock *bb_done = irb_block(&cb);
    IrBlock *bb_join = irb_block(&cb);

    uint32_t join_own = is_trivial_ty(m, dst_arr_ty, f->generics) ? IR_NONE : IR_OWNED;
    IrValue *join_res = irb_param(&cb, bb_join, dst_arr_ty, false, join_own);
    const Ty *word_ty = ty_builtin(m->cx, "Word");
    IrValue *i_param = irb_param(&cb, bb_hdr, word_ty, false, IR_NONE);

    /* Replace uses of orig_res before splitting/removing call. */
    replace_value_and_scopes(f, arena, orig_res, join_res);

    split_block_after(f, call, bb_join);

    /* The borrowed slice owns its buffer through the call. Its base is
     * indexed from zero, even when the first live index is nonzero. */
    irb_at(&cb, entry_bb);
    IrValue *arr_val = borrowed_arr;
    IrValue *bits = NULL, *start = NULL, *end = NULL;
    bool need_destroy = false;
    if (slice) {
        const Ty *i1 = ty_builtin(m->cx, "Int1");
        IrValue *flags = emit_load_word_at_off(&cb, self_addr, SPEC_SLICE_END_OFFSET);
        IrValue *one = emit_word_lit(&cb, 1);
        start = emit_load_word_at_off(&cb, self_addr, SPEC_SLICE_START_OFFSET);
        end = emit_word_bin(&cb, "lshr_Word", flags, one, word_ty);
        IrValue *native = emit_word_bin(&cb, "and_Word", flags, one, word_ty);
        IrValue *ok = emit_word_bin(&cb, "cmp_eq_Word", native, one, i1);
        IrValue *range = emit_word_bin(&cb, "cmp_ule_Word", start, end, i1);
        irb_cond_br(&cb, emit_word_bin(&cb, "and_Int1", ok, range, i1), bb_fast, bb_slow);
    } else {
        if (!arr_val) {
            arr_val = irb_load(&cb, self_addr, IR_F_COPY);
            need_destroy = true;
        }
        bits = emit_array_raw_bits(&cb, arr_val);
        if (!bits) { f->refused = true; return false; }
        irb_cond_br(&cb, emit_is_nonnative_check(&cb, bits), bb_slow, bb_fast);
    }

    /* Slow path: exact original generic call. */
    irb_at(&cb, bb_slow);
    if (need_destroy) irb_destroy(&cb, arr_val);
    IrInst *slow_call = irb_inst(&cb, IR_APPLY_OP, call->operands, call->operand_count,
                                 &call->at, NULL, 0);
    if (!slow_call || slow_call->result_count != 1) { f->refused = true; return false; }
    if (slice) slow_call->at.flags |= IR_F_IMPLICIT;
    if (slow_call_out) *slow_call_out = slow_call;
    irb_br(&cb, bb_join, &slow_call->results[0], 1);

    /* Fast path: allocate output array once and fill elements directly. */
    irb_at(&cb, bb_fast);
    IrValue *count = NULL, *src_elems = NULL;
    if (slice) {
        IrValue *base = emit_load_word_at_off(&cb, self_addr, SPEC_SLICE_BASE_OFFSET);
        IrValue *ptr = irb_builtin(&cb, "inttoptr_Word", NULL, ty_builtin(m->cx, "RawPointer"), &base, 1);
        IrValue *addr = irb_cast(&cb, IR_POINTER_TO_ADDRESS_OP, ptr, src_elem_ty);
        src_elems = irb_index_addr(&cb, addr, start);
        count = emit_word_bin(&cb, "sub_Word", end, start, word_ty);
    } else {
        emit_array_base_and_count(&cb, bits, src_elem_ty, &count, &src_elems);
    }
    IrValue *length = count, *width = NULL;
    if (flatten) {
        uint64_t stride = tl_info(m->cx, dst_elem_ty, f->generics)->stride;
        uint64_t bound = (INT64_MAX - SPEC_ARRAY_ELEMS_OFFSET) / stride / lit.width;
        IrBlock *room = irb_block(&cb);
        IrValue *fits = emit_word_bin(&cb, "cmp_ule_Word", count, emit_word_lit(&cb, bound),
                                      ty_builtin(m->cx, "Int1"));
        irb_cond_br(&cb, fits, room, bb_slow);
        irb_at(&cb, room);
        width = emit_word_lit(&cb, lit.width);
        length = emit_word_bin(&cb, "mul_Word", count, width, word_ty);
    }
    IrValue *fref = irb_func_ref(&cb, alloc_fn);
    const Substs *asubs = ty_substs(m->cx, alloc_fn->sig->generics, &dst_elem_ty, NULL);
    IrValue *aops[2] = {fref, length};
    IrInst *alloc_i = irb_inst(&cb, IR_APPLY_OP, aops, 2, &(IrAttrs){.subs = asubs}, NULL, 0);
    if (!alloc_i || alloc_i->result_count != 2) { f->refused = true; return false; }
    IrValue *out_arr = alloc_i->results[0];
    IrValue *out_raw = alloc_i->results[1];
    IrValue *dst_elems = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &out_raw, 1,
                                  &(IrAttrs){.ty = dst_elem_ty}, NULL, 0)->results[0];
    IrValue *zero = emit_word_lit(&cb, 0);
    irb_br(&cb, bb_hdr, &zero, 1);

    /* Loop header. */
    irb_at(&cb, bb_hdr);
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    IrValue *cond = emit_word_bin(&cb, "cmp_slt_Word", i_param, count, i1_ty);
    irb_cond_br(&cb, cond, bb_body, bb_done);

    /* Loop body: inline closure directly onto (dst_elem_addr, undef, src_elem_addr). */
    irb_at(&cb, bb_body);
    IrValue *s_ops[2] = {src_elems, i_param};
    IrValue *s_addr = irb_inst(&cb, IR_INDEX_ADDR_OP, s_ops, 2, NULL, NULL, 0)->results[0];
    IrValue *index = flatten ? emit_word_bin(&cb, "mul_Word", i_param, width, word_ty) : i_param;
    IrValue *d_ops[2] = {dst_elems, index};
    IrValue *d_addr = irb_inst(&cb, IR_INDEX_ADDR_OP, d_ops, 2, NULL, NULL, 0)->results[0];
    IrValue *fixed[3] = {d_addr, NULL, s_addr};
    bool emitted = flatten ? emit_literal_map(&cb, arena, &cl, &lit, s_addr, d_addr)
                           : splice_hof_closure(&cb, &cl, fixed, 3u, arena, NULL);
    if (!emitted) {
        f->refused = true;
        return false;
    }
    IrValue *one = emit_word_lit(&cb, 1);
    IrValue *i_next = emit_word_bin(&cb, "add_Word", i_param, one, word_ty);
    irb_br(&cb, bb_hdr, &i_next, 1);

    /* Done. */
    irb_at(&cb, bb_done);
    if (need_destroy) irb_destroy(&cb, arr_val);
    irb_br(&cb, bb_join, &out_arr, 1);

    /* Drop detached original call's operand uses. */
    for (uint32_t n = 0; n < call->operand_count; n++) call->operands[n]->uses--;
    ir_preds(f);
    return true;
}

/* Run before lowering the allocations in the transform itself. */
bool ir_opt_spec_literal_maps(IrModule *m, IrFunc *f, Arena *arena) {
    if (!ir_opt_module_mode(m->cx) || has_debug_vars(m) || !f->sig ||
        f->sig->async || f->sig->coro != IR_CORO_NONE) return false;
    bool any = false;
    for (uint32_t j = 0; j < f->blocks.count; j++) {
        for (IrInst *i = f->blocks.items[j]->first; i; i = i->next) {
            if (i->op != IR_APPLY_OP || (i->at.flags & IR_F_IMPLICIT)) continue;
            IrInst *ref = i->operands[0]->def;
            if (!ref || ref->op != IR_FUNCTION_REF_OP || !ref->at.func ||
                !ref->at.func->decl || !ref->at.func->decl->image || !ref->at.func->symbol ||
                strcmp(ref->at.func->symbol, "$sSTsE7flatMapySay7ElementQyd__Gqd__ABQzKXEKSTRd__lF"))
                continue;
            IrInst *slow = NULL;
            if (try_specialize_array_map(m, f, i, arena, &slow, true)) {
                slow->at.flags |= IR_F_IMPLICIT;
                any = true;
                break;
            }
        }
    }
    return any;
}

/* Set the initialized length of a newly allocated, nonempty native buffer. */
static bool emit_filter_count(IrB *b, IrValue *array, IrValue *count) {
    IrValue *bits = emit_array_raw_bits(b, array);
    if (!bits) return false;
    const Ty *word = ty_builtin(b->m->cx, "Word");
    IrValue *addr = emit_word_bin(b, "and_Word", bits, emit_word_lit(b, SPEC_BRIDGE_ADDR_MASK), word);
    IrValue *base = irb_builtin(b, "inttoptr_Word", NULL, ty_builtin(b->m->cx, "RawPointer"), &addr, 1);
    IrValue *offset = emit_word_lit(b, SPEC_ARRAY_COUNT_OFFSET);
    IrValue *raw = irb_inst(b, IR_INDEX_RAW_POINTER_OP, (IrValue *[]){base, offset}, 2,
                            NULL, NULL, 0)->results[0];
    irb_store(b, count, irb_cast(b, IR_POINTER_TO_ADDRESS_OP, raw, word), IR_F_TRIVIAL);
    return true;
}

static bool try_specialize_array_filter(IrModule *m, IrFunc *f, IrInst *call, Arena *arena,
                                        IrInst **slow_call_out) {
    bool throwing = call->op == IR_TRY_APPLY_OP;
    if ((!throwing && !(call->at.flags & IR_F_NOTHROW)) ||
        call->result_count != 0 || call->operand_count != 5)
        return false;
    const Substs *subs = call->at.subs;
    if (!subs || !subs->sig || subs->sig->param_count != 2) return false;
    const Ty *arr_ty = subs->types[0];
    const Ty *err_ty = subs->types[1];
    const Ty *elem_ty = NULL;
    if (!is_swift_array(arr_ty, &elem_ty) || (!throwing && !is_swift_never(err_ty))) return false;
    if (!is_trivial_fixed_ty(m, elem_ty, f->generics)) return false;
    if (!can_extract_array_raw_bits(m, arr_ty)) return false;

    IrValue *out_arr_addr = call->operands[1];
    IrValue *self_addr = call->operands[4];
    if (!out_arr_addr->is_addr || !self_addr->is_addr) return false;
    if (!self_addr->def || self_addr->def->op != IR_ALLOC_STACK_OP) return false;

    IrValue *predicate = call->operands[3], *error = call->operands[2];
    const IrSig *sig = ty_is(predicate->ty, TY_LFUNC) ? predicate->ty->as.lfunc : NULL;
    HofClosure cl = {0};
    if (throwing) {
        if (!ir_opt_module_mode(m->cx) || call->at.succ_count != 2 ||
            call->at.succs[0].block->params.count || call->at.succs[1].block->params.count ||
            !sig || sig->async || sig->caller_iso || sig->coro != IR_CORO_NONE || sig->generics ||
            !error->is_addr || !ir_sig_error_addr(sig) || sig->error->ty != error->ty ||
            sig->param_count != 1 || sig->params[0].conv != IR_INDIRECT_IN_GUARANTEED ||
            sig->params[0].ty != elem_ty || sig->result_count != 1 ||
            sig->results[0].conv != IR_OUT_TRIVIAL || !is_swift_bool(sig->results[0].ty))
            return false;
    } else if (!trace_hof_closure(m, predicate, &cl) || !validate_hof_closure(m, &cl, 2u, 0u))
        return false;
    IrFunc *alloc_fn = get_or_make_alloc_uninit_array(m, arr_ty);
    if (!alloc_fn) return false;

    IrBlock *entry_bb = call->block;
    IrB cb = {.m = m, .f = f, .block = entry_bb, .loc = call->loc, .scope = call->scope};
    IrBlock *bb_slow = irb_block(&cb);
    IrBlock *bb_fast = irb_block(&cb);
    IrBlock *bb_alloc = irb_block(&cb);
    IrBlock *bb_empty = irb_block(&cb);
    IrBlock *bb_hdr = irb_block(&cb);
    IrBlock *bb_body = irb_block(&cb);
    IrBlock *bb_keep = irb_block(&cb);
    IrBlock *bb_skip = irb_block(&cb);
    IrBlock *bb_done = irb_block(&cb);
    IrBlock *bb_join = irb_block(&cb);

    const Ty *word_ty = ty_builtin(m->cx, "Word");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    IrValue *i_param = irb_param(&cb, bb_hdr, word_ty, false, IR_NONE);
    IrValue *o_param = irb_param(&cb, bb_hdr, word_ty, false, IR_NONE);

    split_block_after(f, call, bb_join);

    if (throwing) {
        irb_at(&cb, bb_join);
        irb_br(&cb, call->at.succs[0].block, NULL, 0);
    }
    /* Entry: take self array before branching so both paths consume it once. */
    irb_at(&cb, entry_bb);
    IrValue *arr_val = irb_inst(&cb, IR_LOAD_OP, &self_addr, 1,
                                &(IrAttrs){.flags = IR_F_TAKE}, NULL, 0)->results[0];
    IrValue *bits = emit_array_raw_bits(&cb, arr_val);
    if (!bits) { f->refused = true; return false; }
    IrValue *is_bad = emit_is_nonnative_check(&cb, bits);
    irb_cond_br(&cb, is_bad, bb_slow, bb_fast);

    /* Slow path: restore self array and run original generic call. */
    irb_at(&cb, bb_slow);
    IrValue *rest_ops[2] = {arr_val, self_addr};
    (void)irb_inst(&cb, IR_STORE_OP, rest_ops, 2, &(IrAttrs){.flags = IR_F_INIT}, NULL, 0);
    if (throwing) {
        IrAttrs at = call->at;
        at.flags |= IR_F_IMPLICIT;
        *slow_call_out = irb_inst(&cb, IR_TRY_APPLY_OP, call->operands, call->operand_count, &at, NULL, 0);
    } else {
        if (!clone_call_into_block(&cb, call, slow_call_out)) { f->refused = true; return false; }
        irb_br(&cb, bb_join, NULL, 0);
    }

    /* Fast path: read count/elems; avoid writing count=0 on read-only empty singleton. */
    irb_at(&cb, bb_fast);
    IrValue *count = NULL, *src_elems = NULL;
    emit_array_base_and_count(&cb, bits, elem_ty, &count, &src_elems);
    IrValue *zero = emit_word_lit(&cb, 0);
    IrValue *is_empty = emit_word_bin(&cb, "cmp_sle_Word", count, zero, i1_ty);
    irb_cond_br(&cb, is_empty, bb_empty, bb_alloc);

    /* Empty fast path. */
    irb_at(&cb, bb_empty);
    IrValue *efref = irb_func_ref(&cb, alloc_fn);
    const Substs *asubs = ty_substs(m->cx, alloc_fn->sig->generics, &elem_ty, NULL);
    IrValue *eops[2] = {efref, zero};
    IrInst *ealloc = irb_inst(&cb, IR_APPLY_OP, eops, 2, &(IrAttrs){.subs = asubs}, NULL, 0);
    if (!ealloc || ealloc->result_count != 2) { f->refused = true; return false; }
    IrValue *esops[2] = {ealloc->results[0], out_arr_addr};
    (void)irb_inst(&cb, IR_STORE_OP, esops, 2, &(IrAttrs){.flags = IR_F_INIT}, NULL, 0);
    irb_destroy(&cb, arr_val);
    irb_br(&cb, bb_join, NULL, 0);

    /* Non-empty fast path: single heap allocation of upper-bound size `count`. */
    irb_at(&cb, bb_alloc);
    IrValue *afref = irb_func_ref(&cb, alloc_fn);
    IrValue *aops[2] = {afref, count};
    IrInst *alloc_i = irb_inst(&cb, IR_APPLY_OP, aops, 2, &(IrAttrs){.subs = asubs}, NULL, 0);
    if (!alloc_i || alloc_i->result_count != 2) { f->refused = true; return false; }
    IrValue *out_arr = alloc_i->results[0];
    IrValue *out_raw = alloc_i->results[1];
    IrValue *dst_elems = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &out_raw, 1,
                                  &(IrAttrs){.ty = elem_ty}, NULL, 0)->results[0];
    IrValue *init_args[2] = {zero, zero};
    irb_br(&cb, bb_hdr, init_args, 2);

    /* Loop header. */
    irb_at(&cb, bb_hdr);
    IrValue *cond = emit_word_bin(&cb, "cmp_slt_Word", i_param, count, i1_ty);
    irb_cond_br(&cb, cond, bb_body, bb_done);

    /* Loop body: run inlined predicate on element address. */
    irb_at(&cb, bb_body);
    IrValue *s_ops[2] = {src_elems, i_param};
    IrValue *s_addr = irb_inst(&cb, IR_INDEX_ADDR_OP, s_ops, 2, NULL, NULL, 0)->results[0];
    IrValue *fixed[2] = {NULL, s_addr};
    IrValue *pred_bool = NULL;
    if (throwing) {
        /* Preserve the indirect error slot. On failure only the written
         * prefix is initialized, and the caller's result is still untouched. */
        IrBlock *normal = irb_block(&cb), *failed = irb_block(&cb);
        pred_bool = irb_param(&cb, normal, sig->results[0].ty, false, IR_NONE);
        irb_try_apply(&cb, predicate, NULL, (IrValue *[]){error, s_addr}, 2, 0, normal, failed);
        irb_at(&cb, failed);
        if (!emit_filter_count(&cb, out_arr, o_param)) { f->refused = true; return false; }
        irb_destroy(&cb, out_arr);
        irb_destroy(&cb, arr_val);
        irb_br(&cb, call->at.succs[1].block, NULL, 0);
        irb_at(&cb, normal);
    } else if (!splice_hof_closure(&cb, &cl, fixed, 2u, arena, &pred_bool) || !pred_bool ||
               !is_swift_bool(pred_bool->ty)) {
        f->refused = true;
        return false;
    }
    const Dcl *bool_decl = ty_decl(pred_bool->ty);
    if (!bool_decl) { f->refused = true; return false; }
    DclList bfields;
    if (!dcl_fields(m->cx, bool_decl, &bfields) || bfields.count != 1) {
        f->refused = true;
        return false;
    }
    IrValue *pred_bit = irb_inst(&cb, IR_STRUCT_EXTRACT_OP, &pred_bool, 1,
                                 &(IrAttrs){.decl = bfields.items[0]}, NULL, 0)->results[0];
    irb_cond_br(&cb, pred_bit, bb_keep, bb_skip);

    /* Keep element. */
    irb_at(&cb, bb_keep);
    IrValue *ev = irb_inst(&cb, IR_LOAD_OP, &s_addr, 1,
                           &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *d_ops[2] = {dst_elems, o_param};
    IrValue *d_addr = irb_inst(&cb, IR_INDEX_ADDR_OP, d_ops, 2, NULL, NULL, 0)->results[0];
    IrValue *st_ops[2] = {ev, d_addr};
    (void)irb_inst(&cb, IR_STORE_OP, st_ops, 2, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
    IrValue *one = emit_word_lit(&cb, 1);
    IrValue *i_next_k = emit_word_bin(&cb, "add_Word", i_param, one, word_ty);
    IrValue *o_next_k = emit_word_bin(&cb, "add_Word", o_param, one, word_ty);
    IrValue *k_args[2] = {i_next_k, o_next_k};
    irb_br(&cb, bb_hdr, k_args, 2);

    /* Skip element. */
    irb_at(&cb, bb_skip);
    IrValue *one_s = emit_word_lit(&cb, 1);
    IrValue *i_next_s = emit_word_bin(&cb, "add_Word", i_param, one_s, word_ty);
    IrValue *s_args[2] = {i_next_s, o_param};
    irb_br(&cb, bb_hdr, s_args, 2);

    /* Done: store exact filtered count into heap storage offset 16 (count > 0 guaranteed). */
    irb_at(&cb, bb_done);
    if (!emit_filter_count(&cb, out_arr, o_param)) { f->refused = true; return false; }
    IrValue *fin_ops[2] = {out_arr, out_arr_addr};
    (void)irb_inst(&cb, IR_STORE_OP, fin_ops, 2, &(IrAttrs){.flags = IR_F_INIT}, NULL, 0);
    irb_destroy(&cb, arr_val);
    irb_br(&cb, bb_join, NULL, 0);

    for (uint32_t n = 0; n < call->operand_count; n++) call->operands[n]->uses--;
    ir_preds(f);
    return true;
}

static bool try_specialize_array_reduce(IrModule *m, IrFunc *f, IrInst *call, Arena *arena,
                                        IrInst **slow_call_out) {
    if (!(call->at.flags & IR_F_NOTHROW) || call->result_count != 0 || call->operand_count != 5)
        return false;
    const Substs *subs = call->at.subs;
    if (!subs || !subs->sig || subs->sig->param_count != 2) return false;
    const Ty *arr_ty = subs->types[0];
    const Ty *acc_ty = subs->types[1];
    const Ty *elem_ty = NULL;
    if (!is_swift_array(arr_ty, &elem_ty)) return false;
    if (!is_trivial_fixed_ty(m, elem_ty, f->generics) ||
        !is_trivial_fixed_ty(m, acc_ty, f->generics))
        return false;
    if (!can_extract_array_raw_bits(m, arr_ty)) return false;

    IrValue *out_r_addr = call->operands[1];
    IrValue *init_r_addr = call->operands[2];
    IrValue *self_addr = call->operands[4];
    if (!out_r_addr->is_addr || !init_r_addr->is_addr || !self_addr->is_addr) return false;

    if (call->result_count && is_value_scope_pinned(m, f, call->results[0])) return false;
    HofClosure cl;
    if (!trace_hof_closure(m, call->operands[3], &cl)) return false;
    if (!validate_hof_closure(m, &cl, 3u, UINT32_MAX)) return false;

    IrBlock *entry_bb = call->block;
    IrB cb = {.m = m, .f = f, .block = entry_bb, .loc = call->loc, .scope = call->scope};
    IrBlock *bb_slow = irb_block(&cb);
    IrBlock *bb_fast = irb_block(&cb);
    IrBlock *bb_hdr = irb_block(&cb);
    IrBlock *bb_body = irb_block(&cb);
    IrBlock *bb_done = irb_block(&cb);
    IrBlock *bb_join = irb_block(&cb);

    const Ty *word_ty = ty_builtin(m->cx, "Word");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    IrValue *i_param = irb_param(&cb, bb_hdr, word_ty, false, IR_NONE);
    IrValue *acc_param = irb_param(&cb, bb_hdr, acc_ty, false, IR_NONE);

    split_block_after(f, call, bb_join);

    /* Entry: copy array reference for safe reading across loop. */
    irb_at(&cb, entry_bb);
    IrValue *arr_val = irb_inst(&cb, IR_LOAD_OP, &self_addr, 1,
                                &(IrAttrs){.flags = IR_F_COPY}, NULL, 0)->results[0];
    IrValue *bits = emit_array_raw_bits(&cb, arr_val);
    if (!bits) { f->refused = true; return false; }
    IrValue *is_bad = emit_is_nonnative_check(&cb, bits);
    irb_cond_br(&cb, is_bad, bb_slow, bb_fast);

    /* Slow path. */
    irb_at(&cb, bb_slow);
    irb_destroy(&cb, arr_val);
    if (!clone_call_into_block(&cb, call, slow_call_out)) { f->refused = true; return false; }
    irb_br(&cb, bb_join, NULL, 0);

    /* Fast path. */
    irb_at(&cb, bb_fast);
    IrValue *count = NULL, *src_elems = NULL;
    emit_array_base_and_count(&cb, bits, elem_ty, &count, &src_elems);
    IrValue *init_val = irb_inst(&cb, IR_LOAD_OP, &init_r_addr, 1,
                                 &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *zero = emit_word_lit(&cb, 0);
    IrValue *init_args[2] = {zero, init_val};
    irb_br(&cb, bb_hdr, init_args, 2);

    /* Loop header. */
    irb_at(&cb, bb_hdr);
    IrValue *cond = emit_word_bin(&cb, "cmp_slt_Word", i_param, count, i1_ty);
    irb_cond_br(&cb, cond, bb_body, bb_done);

    /* Loop body: spill acc to a trivial local slot, splice closure, reload next acc. */
    irb_at(&cb, bb_body);
    IrValue *s_ops[2] = {src_elems, i_param};
    IrValue *s_addr = irb_inst(&cb, IR_INDEX_ADDR_OP, s_ops, 2, NULL, NULL, 0)->results[0];
    IrValue *acc_slot = irb_inst(&cb, IR_ALLOC_STACK_OP, NULL, 0,
                                 &(IrAttrs){.ty = acc_ty}, NULL, 0)->results[0];
    IrValue *as_ops[2] = {acc_param, acc_slot};
    (void)irb_inst(&cb, IR_STORE_OP, as_ops, 2, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
    IrValue *next_slot = irb_inst(&cb, IR_ALLOC_STACK_OP, NULL, 0,
                                  &(IrAttrs){.ty = acc_ty}, NULL, 0)->results[0];
    IrValue *fixed[3] = {next_slot, acc_slot, s_addr};
    if (!splice_hof_closure(&cb, &cl, fixed, 3u, arena, NULL)) {
        f->refused = true;
        return false;
    }
    IrValue *acc_next = irb_inst(&cb, IR_LOAD_OP, &next_slot, 1,
                                 &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    (void)irb_inst(&cb, IR_DEALLOC_STACK_OP, &next_slot, 1, NULL, NULL, 0);
    (void)irb_inst(&cb, IR_DEALLOC_STACK_OP, &acc_slot, 1, NULL, NULL, 0);
    IrValue *one = emit_word_lit(&cb, 1);
    IrValue *i_next = emit_word_bin(&cb, "add_Word", i_param, one, word_ty);
    IrValue *next_args[2] = {i_next, acc_next};
    irb_br(&cb, bb_hdr, next_args, 2);

    /* Done. */
    irb_at(&cb, bb_done);
    IrValue *st_out[2] = {acc_param, out_r_addr};
    (void)irb_inst(&cb, IR_STORE_OP, st_out, 2, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
    irb_destroy(&cb, arr_val);
    irb_br(&cb, bb_join, NULL, 0);

    for (uint32_t n = 0; n < call->operand_count; n++) call->operands[n]->uses--;
    ir_preds(f);
    return true;
}

static bool get_optional_cases(IrModule *m, const Dcl **some_out, const Dcl **none_out);

static bool try_specialize_array_compact_map(IrModule *m, IrFunc *f, IrInst *call, Arena *arena,
                                             IrInst **slow_call_out) {
    if (!(call->at.flags & IR_F_NOTHROW) || call->result_count != 1 || call->operand_count != 3)
        return false;
    const Substs *subs = call->at.subs;
    if (!subs || !subs->sig || subs->sig->param_count != 2) return false;
    const Ty *src_arr_ty = subs->types[0];
    const Ty *dst_elem_ty = subs->types[1];
    const Ty *src_elem_ty = NULL;
    if (!is_swift_array(src_arr_ty, &src_elem_ty)) return false;
    if (!is_trivial_fixed_ty(m, src_elem_ty, f->generics) ||
        !is_trivial_fixed_ty(m, dst_elem_ty, f->generics))
        return false;
    if (!can_extract_array_raw_bits(m, src_arr_ty)) return false;
    const Ty *dst_arr_ty = call->results[0]->ty;
    if (!is_swift_array(dst_arr_ty, NULL) || !can_extract_array_raw_bits(m, dst_arr_ty)) return false;
    if (is_value_scope_pinned(m, f, call->results[0])) return false;

    const Dcl *some_case = NULL, *none_case = NULL;
    if (!get_optional_cases(m, &some_case, &none_case)) return false;

    HofClosure cl;
    if (!trace_hof_closure(m, call->operands[1], &cl)) return false;
    const IrFunc *cf = cl.fn;
    if (!cf || cf->is_declaration || cf->refused || cf->generics || cf->context ||
        cf->is_dynamic_replaceable || !cf->sig || cf->sig->async ||
        cf->sig->coro != IR_CORO_NONE || cf->sig->caller_iso)
        return false;

    bool indirect_res = false;
    const Ty *opt_ty = NULL;
    if (ir_sig_error_addr(cf->sig)) return false;
    uint32_t n_ind = ir_sig_indirect_results(cf->sig);
    if (n_ind == 1u && cf->sig->result_count == 1) {
        const IrSlotTy *rslot = &cf->sig->results[0];
        const Ty *wrapped = NULL;
        if (!is_swift_optional(rslot->ty, &wrapped) || wrapped != dst_elem_ty)
            return false;
        indirect_res = true;
        opt_ty = rslot->ty;
    } else if (n_ind == 0u && cf->sig->result_count == 1) {
        const Ty *wrapped = NULL;
        if (!is_swift_optional(cf->sig->results[0].ty, &wrapped) || wrapped != dst_elem_ty)
            return false;
        indirect_res = false;
        opt_ty = cf->sig->results[0].ty;
    } else {
        return false;
    }
    uint32_t expected_sig_params = 1u + cl.cap_count;
    if (cf->sig->param_count != expected_sig_params) return false;
    if (cf->sig->params[0].ty != src_elem_ty || !ir_conv_is_addr(cf->sig->params[0].conv))
        return false;
    for (uint32_t k = 0; k < cl.cap_count; k++) {
        const IrSlotTy *sp = &cf->sig->params[1u + k];
        if (cl.caps[k]->ty != sp->ty || cl.caps[k]->is_addr != ir_conv_is_addr(sp->conv) ||
            cl.caps[k]->own != IR_NONE)
            return false;
    }
    uint32_t expected_params = (indirect_res ? 1u : 0u) + expected_sig_params;

    IrFunc *alloc_fn = get_or_make_alloc_uninit_array(m, dst_arr_ty);
    if (!alloc_fn) return false;

    IrValue *orig_res = call->results[0];
    IrValue *self_addr = call->operands[2];
    if (!self_addr->is_addr) return false;
    IrValue *borrowed_arr = (self_addr->def && self_addr->def->op == IR_STORE_BORROW_OP &&
                             self_addr->def->operand_count == 2 &&
                             self_addr->def->operands[0]->own == IR_GUARANTEED)
                                ? self_addr->def->operands[0]
                                : NULL;

    IrBlock *entry_bb = call->block;
    IrB cb = {.m = m, .f = f, .block = entry_bb, .loc = call->loc, .scope = call->scope};
    IrBlock *bb_slow = irb_block(&cb);
    IrBlock *bb_fast = irb_block(&cb);
    IrBlock *bb_empty = irb_block(&cb);
    IrBlock *bb_alloc = irb_block(&cb);
    IrBlock *bb_hdr = irb_block(&cb);
    IrBlock *bb_body = irb_block(&cb);
    IrBlock *bb_some = irb_block(&cb);
    IrBlock *bb_none = irb_block(&cb);
    IrBlock *bb_done = irb_block(&cb);
    IrBlock *bb_join = irb_block(&cb);

    const Ty *word_ty = ty_builtin(m->cx, "Word");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    uint32_t join_own = is_trivial_ty(m, dst_arr_ty, f->generics) ? IR_NONE : IR_OWNED;
    IrValue *join_res = irb_param(&cb, bb_join, dst_arr_ty, false, join_own);
    IrValue *i_param = irb_param(&cb, bb_hdr, word_ty, false, IR_NONE);
    IrValue *o_param = irb_param(&cb, bb_hdr, word_ty, false, IR_NONE);
    IrValue *some_val = irb_param(&cb, bb_some, dst_elem_ty, false, IR_NONE);

    replace_value_and_scopes(f, arena, orig_res, join_res);
    split_block_after(f, call, bb_join);

    /* Entry: check native BridgeObject bit. */
    irb_at(&cb, entry_bb);
    IrValue *arr_val = borrowed_arr;
    bool need_destroy = false;
    if (!arr_val) {
        uint32_t lflag = is_trivial_ty(m, src_arr_ty, f->generics) ? IR_F_TRIVIAL : IR_F_COPY;
        arr_val = irb_inst(&cb, IR_LOAD_OP, &self_addr, 1,
                           &(IrAttrs){.flags = lflag}, NULL, 0)->results[0];
        need_destroy = (lflag == IR_F_COPY);
    }
    IrValue *bits = emit_array_raw_bits(&cb, arr_val);
    if (!bits) { f->refused = true; return false; }
    IrValue *is_bad = emit_is_nonnative_check(&cb, bits);
    irb_cond_br(&cb, is_bad, bb_slow, bb_fast);

    /* Slow path: exact original generic call. */
    irb_at(&cb, bb_slow);
    if (need_destroy) irb_destroy(&cb, arr_val);
    IrInst *slow_call = irb_inst(&cb, IR_APPLY_OP, call->operands, call->operand_count,
                                 &call->at, NULL, 0);
    if (!slow_call || slow_call->result_count != 1) { f->refused = true; return false; }
    if (slow_call_out) *slow_call_out = slow_call;
    irb_br(&cb, bb_join, &slow_call->results[0], 1);

    /* Fast path: read count/elems. */
    irb_at(&cb, bb_fast);
    IrValue *count = NULL, *src_elems = NULL;
    emit_array_base_and_count(&cb, bits, src_elem_ty, &count, &src_elems);
    IrValue *zero = emit_word_lit(&cb, 0);
    IrValue *is_empty = emit_word_bin(&cb, "cmp_sle_Word", count, zero, i1_ty);
    irb_cond_br(&cb, is_empty, bb_empty, bb_alloc);

    /* Empty fast path. */
    irb_at(&cb, bb_empty);
    IrValue *efref = irb_func_ref(&cb, alloc_fn);
    const Substs *asubs = ty_substs(m->cx, alloc_fn->sig->generics, &dst_elem_ty, NULL);
    IrValue *eops[2] = {efref, zero};
    IrInst *ealloc = irb_inst(&cb, IR_APPLY_OP, eops, 2, &(IrAttrs){.subs = asubs}, NULL, 0);
    if (!ealloc || ealloc->result_count != 2) { f->refused = true; return false; }
    if (need_destroy) irb_destroy(&cb, arr_val);
    irb_br(&cb, bb_join, &ealloc->results[0], 1);

    /* Non-empty fast path: allocate output buffer of upper-bound size `count`. */
    irb_at(&cb, bb_alloc);
    IrValue *afref = irb_func_ref(&cb, alloc_fn);
    IrValue *aops[2] = {afref, count};
    IrInst *alloc_i = irb_inst(&cb, IR_APPLY_OP, aops, 2, &(IrAttrs){.subs = asubs}, NULL, 0);
    if (!alloc_i || alloc_i->result_count != 2) { f->refused = true; return false; }
    IrValue *out_arr = alloc_i->results[0];
    IrValue *out_raw = alloc_i->results[1];
    IrValue *dst_elems = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &out_raw, 1,
                                  &(IrAttrs){.ty = dst_elem_ty}, NULL, 0)->results[0];
    IrValue *init_args[2] = {zero, zero};
    irb_br(&cb, bb_hdr, init_args, 2);

    /* Loop header. */
    irb_at(&cb, bb_hdr);
    IrValue *cond = emit_word_bin(&cb, "cmp_slt_Word", i_param, count, i1_ty);
    irb_cond_br(&cb, cond, bb_body, bb_done);

    /* Loop body: direct non-throwing call to closure body (IPO can inline it). */
    irb_at(&cb, bb_body);
    IrValue *s_ops[2] = {src_elems, i_param};
    IrValue *s_addr = irb_inst(&cb, IR_INDEX_ADDR_OP, s_ops, 2, NULL, NULL, 0)->results[0];
    IrValue *cfref = irb_func_ref(&cb, (IrFunc *)cf);
    IrValue **cops = ONE_NEW_N(arena, IrValue *, expected_params + 1u);
    uint32_t ci = 0;
    cops[ci++] = cfref;
    IrValue *opt_val = NULL;
    if (indirect_res) {
        IrValue *opt_slot = irb_inst(&cb, IR_ALLOC_STACK_OP, NULL, 0,
                                     &(IrAttrs){.ty = opt_ty}, NULL, 0)->results[0];
        cops[ci++] = opt_slot;
        cops[ci++] = s_addr;
        for (uint32_t k = 0; k < cl.cap_count; k++) cops[ci++] = cl.caps[k];
        (void)irb_inst(&cb, IR_APPLY_OP, cops, ci, &(IrAttrs){.flags = IR_F_NOTHROW}, NULL, 0);
        opt_val = irb_inst(&cb, IR_LOAD_OP, &opt_slot, 1,
                           &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
        (void)irb_inst(&cb, IR_DEALLOC_STACK_OP, &opt_slot, 1, NULL, NULL, 0);
    } else {
        cops[ci++] = s_addr;
        for (uint32_t k = 0; k < cl.cap_count; k++) cops[ci++] = cl.caps[k];
        IrInst *rc = irb_inst(&cb, IR_APPLY_OP, cops, ci,
                              &(IrAttrs){.flags = IR_F_NOTHROW}, NULL, 0);
        if (!rc || rc->result_count != 1) { f->refused = true; return false; }
        opt_val = rc->results[0];
    }
    IrCase scases[2] = {{.decl = some_case}, {.decl = none_case}};
    IrSucc ssuccs[2] = {{.block = bb_some, .first = 1, .count = 0},
                        {.block = bb_none, .first = 1, .count = 0}};
    (void)irb_inst(&cb, IR_SWITCH_ENUM_OP, &opt_val, 1,
                   &(IrAttrs){.cases = scases, .case_count = 2, .succs = ssuccs, .succ_count = 2},
                   NULL, 0);

    /* Some: store element and advance output cursor. */
    irb_at(&cb, bb_some);
    IrValue *d_ops[2] = {dst_elems, o_param};
    IrValue *d_addr = irb_inst(&cb, IR_INDEX_ADDR_OP, d_ops, 2, NULL, NULL, 0)->results[0];
    IrValue *st_ops[2] = {some_val, d_addr};
    (void)irb_inst(&cb, IR_STORE_OP, st_ops, 2, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
    IrValue *one_s = emit_word_lit(&cb, 1);
    IrValue *i_next_s = emit_word_bin(&cb, "add_Word", i_param, one_s, word_ty);
    IrValue *o_next_s = emit_word_bin(&cb, "add_Word", o_param, one_s, word_ty);
    IrValue *s_args[2] = {i_next_s, o_next_s};
    irb_br(&cb, bb_hdr, s_args, 2);

    /* None: skip element. */
    irb_at(&cb, bb_none);
    IrValue *one_n = emit_word_lit(&cb, 1);
    IrValue *i_next_n = emit_word_bin(&cb, "add_Word", i_param, one_n, word_ty);
    IrValue *n_args[2] = {i_next_n, o_param};
    irb_br(&cb, bb_hdr, n_args, 2);

    /* Done: store exact count into heap storage offset 16. */
    irb_at(&cb, bb_done);
    IrValue *out_bits = emit_array_raw_bits(&cb, out_arr);
    if (!out_bits) { f->refused = true; return false; }
    IrValue *out_addr_w = emit_word_bin(&cb, "and_Word", out_bits,
                                        emit_word_lit(&cb, SPEC_BRIDGE_ADDR_MASK), word_ty);
    const Ty *raw_ty = ty_builtin(m->cx, "RawPointer");
    IrValue *out_base_ptr = irb_inst(&cb, IR_BUILTIN_OP, &out_addr_w, 1,
                                     &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")},
                                     &raw_ty, 1)->results[0];
    IrValue *ocnt_ops[2] = {out_base_ptr, emit_word_lit(&cb, (uint64_t)SPEC_ARRAY_COUNT_OFFSET)};
    IrValue *ocnt_raw = irb_inst(&cb, IR_INDEX_RAW_POINTER_OP, ocnt_ops, 2, NULL, NULL, 0)->results[0];
    IrValue *ocnt_addr = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &ocnt_raw, 1,
                                  &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
    IrValue *oc_store[2] = {o_param, ocnt_addr};
    (void)irb_inst(&cb, IR_STORE_OP, oc_store, 2, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
    if (need_destroy) irb_destroy(&cb, arr_val);
    irb_br(&cb, bb_join, &out_arr, 1);

    for (uint32_t n = 0; n < call->operand_count; n++) call->operands[n]->uses--;
    ir_preds(f);
    return true;
}

bool ir_opt_spec_fuses_array(const IrFunc *callee) {
    const char *sym = callee->symbol;
    return sym && (!strcmp(sym, k_sym_map) || !strcmp(sym, k_sym_filter) ||
                   !strcmp(sym, k_sym_reduce) || !strcmp(sym, k_sym_compact_map));
}

/* The native buffer and text passes also recognize the nested views and
 * iterators. Keep those operations intact until their loops are lowered. */
bool ir_opt_spec_uses_layout(OneCx *cx, const Dcl *type) {
    for (const Dcl *d = type; d && d->image; d = dcl_nominal(cx, d)) {
        if (dcl_is_known(cx, d, DCL_K_ARRAY) || dcl_is_known(cx, d, DCL_K_DICTIONARY) ||
            dcl_is_known(cx, d, DCL_K_SET) || dcl_is_known(cx, d, DCL_K_STRING) ||
            dcl_is_known(cx, d, DCL_K_SUBSTRING)) return true;
    }
    return false;
}

static bool try_specialize_array_hof(IrModule *m, IrFunc *f, IrInst *call, Arena *arena,
                                     IrInst **slow_call_out) {
    if (!call || call->op != IR_APPLY_OP || !call->at.subs) return false;
    const IrValue *cv = call->operands[0];
    if (!cv || !cv->def || cv->def->op != IR_FUNCTION_REF_OP || !cv->def->at.func ||
        !cv->def->at.func->symbol)
        return false;
    const char *sym = cv->def->at.func->symbol;
    if (strcmp(sym, k_sym_map) == 0) return try_specialize_array_map(m, f, call, arena, slow_call_out, false);
    if (strcmp(sym, k_sym_filter) == 0) return try_specialize_array_filter(m, f, call, arena, slow_call_out);
    if (strcmp(sym, k_sym_reduce) == 0) return try_specialize_array_reduce(m, f, call, arena, slow_call_out);
    if (strcmp(sym, k_sym_compact_map) == 0)
        return try_specialize_array_compact_map(m, f, call, arena, slow_call_out);
    return false;
}

/* ---- Part D: short-circuit Bool.&& / Bool.|| autoclosure lowering ---- */

static bool trace_bool_rhs_closure(const IrValue *v, IrFunc **fn_out,
                                   IrValue *caps_out[HOF_MAX_CAPTURES], uint32_t *ncaps_out) {
    for (int depth = 0; depth < 6 && v && v->def; depth++) {
        const IrInst *d = v->def;
        if (d->op == IR_CONVERT_ESCAPE_OP || d->op == IR_CONVERT_FUNCTION_OP ||
            d->op == IR_COPY_VALUE_OP || d->op == IR_BEGIN_BORROW_OP ||
            d->op == IR_MOVE_VALUE_OP) {
            if (d->operand_count != 1) return false;
            v = d->operands[0];
            continue;
        }
        if (d->op == IR_THIN_TO_THICK_OP && d->operand_count == 1 &&
            d->operands[0]->def && d->operands[0]->def->op == IR_FUNCTION_REF_OP &&
            d->operands[0]->def->at.func) {
            *fn_out = d->operands[0]->def->at.func;
            *ncaps_out = 0;
            return true;
        }
        if (d->op == IR_PARTIAL_APPLY_OP && (d->at.flags & IR_F_ON_STACK) &&
            !(d->at.flags & IR_F_ISOLATED_ANY) && d->operand_count >= 1 &&
            d->operands[0]->def && d->operands[0]->def->op == IR_FUNCTION_REF_OP &&
            d->operands[0]->def->at.func) {
            uint32_t nc = d->operand_count - 1u;
            if (nc > HOF_MAX_CAPTURES) return false;
            for (uint32_t k = 0; k < nc; k++) {
                const IrValue *cap = d->operands[1 + k];
                if (!cap || (cap->own != IR_NONE && cap->own != IR_GUARANTEED)) return false;
                caps_out[k] = (IrValue *)cap;
            }
            *fn_out = d->operands[0]->def->at.func;
            *ncaps_out = nc;
            return true;
        }
        return false;
    }
    return false;
}

static bool can_inline_bool_rhs(IrModule *m, const IrFunc *fn, uint32_t ncaps) {
    if (!fn || fn->is_declaration || fn->refused || fn->generics || fn->context ||
        fn->defers.count || fn->is_dynamic_replaceable)
        return false;
    if (has_debug_vars(m) && fn->scopes.count) return false;
    if (fn->blocks.count != 1 || !fn->blocks.items[0]->last) return false;
    const IrBlock *bb = fn->blocks.items[0];
    if (bb->params.count != ncaps) return false;
    uint32_t n = 0;
    for (const IrInst *ci = bb->first; ci; ci = ci->next) {
        if (++n > 24u) return false;
        if (ir_op_info[ci->op].flags & IR_OPF_RAW) return false;
        switch (ci->op) {
        case IR_ALLOC_STACK_OP:
        case IR_DEALLOC_STACK_OP:
        case IR_BEGIN_ACCESS_OP:
        case IR_END_ACCESS_OP:
        case IR_COPY_ADDR_OP:
        case IR_DESTROY_ADDR_OP:
        case IR_LOAD_OP:
            if (ci->op == IR_LOAD_OP && !(ci->at.flags & IR_F_TRIVIAL)) return false;
            if (ci->op == IR_COPY_ADDR_OP || ci->op == IR_DESTROY_ADDR_OP) {
                if (!ci->operand_count || !is_trivial_ty(m, ci->operands[0]->ty, NULL))
                    return false;
            }
            if (ci->op == IR_ALLOC_STACK_OP && (!ci->at.ty || !is_trivial_ty(m, ci->at.ty, NULL)))
                return false;
            break;
        case IR_LOAD_BORROW_OP:
        case IR_END_BORROW_OP:
            break;
        case IR_INTEGER_LITERAL_OP:
        case IR_FLOAT_LITERAL_OP:
        case IR_STRUCT_OP:
        case IR_STRUCT_EXTRACT_OP:
        case IR_TUPLE_OP:
        case IR_TUPLE_EXTRACT_OP:
        case IR_ENUM_OP:
        case IR_SELECT_ENUM_OP:
        case IR_BUILTIN_OP:
        case IR_COND_FAIL_OP:
        case IR_COPY_VALUE_OP:
        case IR_MOVE_VALUE_OP:
        case IR_UNCHECKED_BITCAST_OP:
        case IR_UNCHECKED_OWNERSHIP_OP:
        case IR_VALUE_CAST_OP:
        case IR_RETURN_OP:
            break;
        default:
            return false;
        }
        for (uint32_t r = 0; r < ci->result_count; r++) {
            if (ci->results[r]->own != IR_NONE &&
                !(ci->op == IR_LOAD_BORROW_OP && ci->results[r]->own == IR_GUARANTEED))
                return false;
        }
        if (ci->op == IR_RETURN_OP) return ci->next == NULL && ci->operand_count == 1;
    }
    return false;
}

static bool try_specialize_bool_short_circuit(IrModule *m, IrFunc *f, IrInst *call, Arena *arena) {
    if (!call || call->op != IR_APPLY_OP || !(call->at.flags & IR_F_NOTHROW)) return false;
    if (call->result_count != 1 || call->operand_count != 4) return false;
    const IrValue *cv = call->operands[0];
    if (!cv || !cv->def || cv->def->op != IR_FUNCTION_REF_OP || !cv->def->at.func ||
        !cv->def->at.func->symbol)
        return false;
    const char *sym = cv->def->at.func->symbol;
    bool is_and = strcmp(sym, k_sym_bool_and) == 0;
    bool is_or = !is_and && strcmp(sym, k_sym_bool_or) == 0;
    if (!is_and && !is_or) return false;

    IrValue *lhs = call->operands[1];
    IrValue *orig_res = call->results[0];
    if (!lhs || lhs->is_addr || lhs->own != IR_NONE || !is_swift_bool(lhs->ty)) return false;
    if (!is_swift_bool(orig_res->ty) || is_value_scope_pinned(m, f, orig_res)) return false;

    IrFunc *rhs_fn = NULL;
    IrValue *caps[HOF_MAX_CAPTURES] = {0};
    uint32_t ncaps = 0;
    if (!trace_bool_rhs_closure(call->operands[2], &rhs_fn, caps, &ncaps)) return false;
    if (!rhs_fn || !rhs_fn->sig || rhs_fn->sig->async || rhs_fn->sig->coro != IR_CORO_NONE ||
        rhs_fn->sig->caller_iso || rhs_fn->sig->generics || rhs_fn->sig->param_count != ncaps ||
        rhs_fn->sig->result_count != 1 || !is_swift_bool(rhs_fn->sig->results[0].ty))
        return false;
    bool all_none_own = true;
    for (uint32_t k = 0; k < ncaps; k++) {
        const IrSlotTy *sp = &rhs_fn->sig->params[k];
        if (caps[k]->ty != sp->ty || caps[k]->is_addr != ir_conv_is_addr(sp->conv))
            return false;
        if (caps[k]->own == IR_NONE) continue;
        if (caps[k]->own == IR_GUARANTEED && sp->conv == IR_IN_GUARANTEED) {
            all_none_own = false;
            continue;
        }
        return false;
    }
    const Dcl *bool_decl = ty_decl(lhs->ty);
    if (!bool_decl) return false;
    DclList bfields;
    if (!dcl_fields(m->cx, bool_decl, &bfields) || bfields.count != 1) return false;

    IrBlock *entry_bb = call->block;
    IrB cb = {.m = m, .f = f, .block = entry_bb, .loc = call->loc, .scope = call->scope};
    IrBlock *bb_rhs = irb_block(&cb);
    IrBlock *bb_short = irb_block(&cb);
    IrBlock *bb_join = irb_block(&cb);
    IrValue *join_res = irb_param(&cb, bb_join, orig_res->ty, false, IR_NONE);

    replace_value_and_scopes(f, arena, orig_res, join_res);

    split_block_after(f, call, bb_join);

    /* Entry: branch strictly on lhs to preserve exact short-circuit semantics. */
    irb_at(&cb, entry_bb);
    IrValue *lhs_bit = irb_inst(&cb, IR_STRUCT_EXTRACT_OP, &lhs, 1,
                                &(IrAttrs){.decl = bfields.items[0]}, NULL, 0)->results[0];
    if (is_and) irb_cond_br(&cb, lhs_bit, bb_rhs, bb_short);
    else irb_cond_br(&cb, lhs_bit, bb_short, bb_rhs);

    /* Short-circuit path: return lhs directly without touching rhs. */
    irb_at(&cb, bb_short);
    irb_br(&cb, bb_join, &lhs, 1);

    /* RHS path: inline pure single-block rhs directly, else direct non-throwing call. */
    irb_at(&cb, bb_rhs);
    IrValue *rhs_val = NULL;
    if (all_none_own && can_inline_bool_rhs(m, rhs_fn, ncaps)) {
        if (!splice_witness_body(&cb, rhs_fn, caps, ncaps, arena, &rhs_val) || !rhs_val) {
            f->refused = true;
            return false;
        }
    } else {
        IrValue *fref = irb_func_ref(&cb, rhs_fn);
        IrValue **ops = ONE_NEW_N(arena, IrValue *, ncaps + 1u);
        ops[0] = fref;
        for (uint32_t k = 0; k < ncaps; k++) ops[1 + k] = caps[k];
        IrInst *rc = irb_inst(&cb, IR_APPLY_OP, ops, ncaps + 1u,
                              &(IrAttrs){.flags = IR_F_NOTHROW}, NULL, 0);
        if (!rc || rc->result_count != 1) { f->refused = true; return false; }
        rhs_val = rc->results[0];
    }
    irb_br(&cb, bb_join, &rhs_val, 1);

    for (uint32_t n = 0; n < call->operand_count; n++) call->operands[n]->uses--;
    ir_preds(f);
    return true;
}

/* ---- Part D2: Concrete Swift scalar Equatable.!= lowering ---- */

static bool is_swift_prim_int_struct(IrModule *m, const Ty *t, const Dcl **field_out,
                                     const Ty **bi_out, StrView *bi_name_out) {
    if (!t || t->kind != TY_NOMINAL || !t->as.nominal.decl) return false;
    const Dcl *d = t->as.nominal.decl;
    if (!d->parent || !sv_eq_cstr(d->parent->name, "Swift")) return false;
    if (!(sv_eq_cstr(d->name, "Int") || sv_eq_cstr(d->name, "UInt") ||
          sv_eq_cstr(d->name, "Int64") || sv_eq_cstr(d->name, "UInt64") ||
          sv_eq_cstr(d->name, "Int32") || sv_eq_cstr(d->name, "UInt32") ||
          sv_eq_cstr(d->name, "Int16") || sv_eq_cstr(d->name, "UInt16") ||
          sv_eq_cstr(d->name, "Int8") || sv_eq_cstr(d->name, "UInt8") ||
          sv_eq_cstr(d->name, "Bool")))
        return false;
    DclList fields;
    if (!dcl_fields(m->cx, d, &fields) || fields.count != 1) return false;
    const Ty *ft = ty_of_member(m->cx, t, fields.items[0], NULL);
    if (!ft || ft->kind != TY_BUILTIN || !sv_starts_with_cstr(ft->as.builtin, "Int")) return false;
    *field_out = fields.items[0];
    *bi_out = ft;
    *bi_name_out = ft->as.builtin;
    return true;
}

static bool try_specialize_equatable_ne(IrModule *m, IrFunc *f, IrInst *call, Arena *arena) {
    if (!call || call->op != IR_APPLY_OP || call->result_count != 1 || call->operand_count != 4)
        return false;
    const IrValue *cv = call->operands[0];
    if (!cv || !cv->def || cv->def->op != IR_FUNCTION_REF_OP || !cv->def->at.func ||
        !cv->def->at.func->symbol)
        return false;
    if (strcmp(cv->def->at.func->symbol, "$sSQsE2neoiySbx_xtFZ") != 0) return false;
    IrValue *a = call->operands[1], *b = call->operands[2];
    IrValue *orig_res = call->results[0];
    if (!a || !b || !a->is_addr || !b->is_addr || a->ty != b->ty) return false;
    if (!is_swift_bool(orig_res->ty) || is_value_scope_pinned(m, f, orig_res)) return false;
    const Dcl *fld = NULL;
    const Ty *bi_ty = NULL;
    StrView bi_name = {0};
    if (!is_swift_prim_int_struct(m, a->ty, &fld, &bi_ty, &bi_name)) return false;
    (void)bi_ty;
    const Dcl *bool_decl = ty_decl(orig_res->ty);
    DclList bfields;
    if (!bool_decl || !dcl_fields(m->cx, bool_decl, &bfields) || bfields.count != 1) return false;
    const Ty *i1_ty = ty_of_member(m->cx, orig_res->ty, bfields.items[0], NULL);
    if (!i1_ty) return false;

    IrInst *la = ir_insert_before(call, IR_LOAD_OP, &a, 1,
                                  &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
    IrInst *lb = ir_insert_before(call, IR_LOAD_OP, &b, 1,
                                  &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
    if (!la || !lb || la->result_count != 1 || lb->result_count != 1) return false;
    IrValue *av = la->results[0], *bv = lb->results[0];
    IrInst *ea = ir_insert_before(call, IR_STRUCT_EXTRACT_OP, &av, 1,
                                  &(IrAttrs){.decl = fld}, NULL, 0);
    IrInst *eb = ir_insert_before(call, IR_STRUCT_EXTRACT_OP, &bv, 1,
                                  &(IrAttrs){.decl = fld}, NULL, 0);
    if (!ea || !eb || ea->result_count != 1 || eb->result_count != 1) return false;
    char cname[32];
    snprintf(cname, sizeof cname, "cmp_ne_%.*s", (int)bi_name.len, bi_name.ptr);
    StrView ctext = arena_copy_sv(m->cx->arena, sv_from_cstr(cname));
    IrValue *cops[2] = {ea->results[0], eb->results[0]};
    IrInst *cmp = ir_insert_before(call, IR_BUILTIN_OP, cops, 2,
                                   &(IrAttrs){.text = ctext}, &i1_ty, 1);
    if (!cmp || cmp->result_count != 1) return false;
    IrValue *cval = cmp->results[0];
    IrInst *bval = ir_insert_before(call, IR_STRUCT_OP, &cval, 1,
                                    &(IrAttrs){.ty = orig_res->ty}, NULL, 0);
    if (!bval || bval->result_count != 1) return false;
    replace_value_and_scopes(f, arena, orig_res, bval->results[0]);
    ir_remove(call);
    return true;
}

/* ---- Part D2b: Concrete Swift.Int.% lowering (exact trap semantics) ---- */

static bool try_specialize_int_rem(IrModule *m, IrFunc *f, IrInst *call, Arena *arena) {
    if (!call || call->op != IR_APPLY_OP || call->result_count != 1 || call->operand_count != 4)
        return false;
    const IrValue *cv = call->operands[0];
    if (!cv || !cv->def || cv->def->op != IR_FUNCTION_REF_OP || !cv->def->at.func ||
        !cv->def->at.func->symbol)
        return false;
    if (strcmp(cv->def->at.func->symbol, "$sSi1roiyS2i_SitFZ") != 0) return false;
    IrValue *lhs = call->operands[1], *rhs = call->operands[2];
    IrValue *orig_res = call->results[0];
    if (!lhs || !rhs || lhs->is_addr || rhs->is_addr) return false;
    if (!is_swift_nominal(lhs->ty, "Int") || !is_swift_nominal(rhs->ty, "Int") ||
        !is_swift_nominal(orig_res->ty, "Int"))
        return false;
    if (is_value_scope_pinned(m, f, orig_res)) return false;
    const Dcl *int_decl = ty_decl(lhs->ty);
    DclList ifields;
    if (!int_decl || !dcl_fields(m->cx, int_decl, &ifields) || ifields.count != 1) return false;
    const Ty *i64_ty = ty_of_member(m->cx, lhs->ty, ifields.items[0], NULL);
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    if (!i64_ty || i64_ty->kind != TY_BUILTIN || !sv_eq_cstr(i64_ty->as.builtin, "Int64"))
        return false;

    IrValue *a = ir_insert_before(call, IR_STRUCT_EXTRACT_OP, &lhs, 1,
                                  &(IrAttrs){.decl = ifields.items[0]}, NULL, 0)->results[0];
    IrValue *b = ir_insert_before(call, IR_STRUCT_EXTRACT_OP, &rhs, 1,
                                  &(IrAttrs){.decl = ifields.items[0]}, NULL, 0)->results[0];
    IrValue *zero = ir_insert_before(call, IR_INTEGER_LITERAL_OP, NULL, 0,
                                     &(IrAttrs){.ty = i64_ty, .text = sv_from_cstr("0")},
                                     NULL, 0)->results[0];
    IrValue *is_zero = ir_insert_before(call, IR_BUILTIN_OP, (IrValue *[]){b, zero}, 2,
                                        &(IrAttrs){.text = sv_from_cstr("cmp_eq_Int64")},
                                        &i1_ty, 1)->results[0];
    (void)ir_insert_before(call, IR_COND_FAIL_OP, &is_zero, 1,
                           &(IrAttrs){.text = sv_from_cstr("Division by zero")}, NULL, 0);
    IrValue *smin = ir_insert_before(call, IR_INTEGER_LITERAL_OP, NULL, 0,
                                     &(IrAttrs){.ty = i64_ty, .text = sv_from_cstr("-9223372036854775808")},
                                     NULL, 0)->results[0];
    IrValue *neg1 = ir_insert_before(call, IR_INTEGER_LITERAL_OP, NULL, 0,
                                     &(IrAttrs){.ty = i64_ty, .text = sv_from_cstr("-1")},
                                     NULL, 0)->results[0];
    IrValue *is_min = ir_insert_before(call, IR_BUILTIN_OP, (IrValue *[]){a, smin}, 2,
                                       &(IrAttrs){.text = sv_from_cstr("cmp_eq_Int64")},
                                       &i1_ty, 1)->results[0];
    IrValue *is_neg1 = ir_insert_before(call, IR_BUILTIN_OP, (IrValue *[]){b, neg1}, 2,
                                        &(IrAttrs){.text = sv_from_cstr("cmp_eq_Int64")},
                                        &i1_ty, 1)->results[0];
    IrValue *ov = ir_insert_before(call, IR_BUILTIN_OP, (IrValue *[]){is_min, is_neg1}, 2,
                                   &(IrAttrs){.text = sv_from_cstr("and_Int1")},
                                   &i1_ty, 1)->results[0];
    (void)ir_insert_before(call, IR_COND_FAIL_OP, &ov, 1,
                           &(IrAttrs){.text = sv_from_cstr("Division results in an overflow")},
                           NULL, 0);
    IrValue *rem = ir_insert_before(call, IR_BUILTIN_OP, (IrValue *[]){a, b}, 2,
                                    &(IrAttrs){.text = sv_from_cstr("srem_Int64")},
                                    &i64_ty, 1)->results[0];
    IrValue *wrapped = ir_insert_before(call, IR_STRUCT_OP, &rem, 1,
                                        &(IrAttrs){.ty = orig_res->ty}, NULL, 0)->results[0];
    replace_value_and_scopes(f, arena, orig_res, wrapped);
    ir_remove(call);
    return true;
}

/* ---- Part D2b: Concrete Array<Array<U>>.subscript.getter fast path ---- */

static bool try_specialize_array_nested_get(IrModule *m, IrFunc *f, IrInst *call,
                                            IrInst **slow_call_out) {
    if (!call || call->op != IR_APPLY_OP || ir_own_operands(call) != call->operand_count)
        return false;
    if (call->result_count != 0 || call->operand_count != 4) return false;
    const IrValue *cv = call->operands[0];
    if (!cv || !cv->def || cv->def->op != IR_FUNCTION_REF_OP || !cv->def->at.func ||
        !cv->def->at.func->symbol ||
        strcmp(cv->def->at.func->symbol, "$sSayxSicig") != 0)
        return false;
    IrValue *out_addr = call->operands[1];
    IrValue *idx_val = call->operands[2];
    IrValue *arr_val = call->operands[3];
    if (!out_addr || !out_addr->is_addr || !idx_val || idx_val->is_addr ||
        !arr_val || arr_val->is_addr || arr_val->own == IR_UNOWNED || arr_val->own == IR_OWNED)
        return false;
    const Ty *elem_ty = out_addr->ty;
    if (!is_swift_array(elem_ty, NULL) || !can_extract_array_raw_bits(m, arr_val->ty))
        return false;
    if (!is_swift_nominal(idx_val->ty, "Int")) return false;
    const Dcl *int_decl = ty_decl(idx_val->ty);
    DclList ifields;
    if (!int_decl || !dcl_fields(m->cx, int_decl, &ifields) || ifields.count != 1)
        return false;
    const Ty *word_ty = ty_builtin(m->cx, "Word");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    if (!word_ty || !i1_ty) return false;

    IrBlock *entry_bb = call->block;
    IrB cb = {.m = m, .f = f, .block = entry_bb, .loc = call->loc, .scope = call->scope};
    IrBlock *bb_fast = irb_block(&cb);
    IrBlock *bb_slow = irb_block(&cb);
    IrBlock *bb_cont = irb_block(&cb);
    split_block_after(f, call, bb_cont);

    irb_at(&cb, entry_bb);
    IrValue *bits = emit_array_raw_bits(&cb, arr_val);
    if (!bits) { f->refused = true; return false; }
    IrValue *is_bad = emit_is_nonnative_check(&cb, bits);
    irb_cond_br(&cb, is_bad, bb_slow, bb_fast);

    irb_at(&cb, bb_fast);
    IrValue *count = NULL, *elems = NULL;
    emit_array_base_and_count(&cb, bits, elem_ty, &count, &elems);
    IrValue *idx64 = irb_inst(&cb, IR_STRUCT_EXTRACT_OP, &idx_val, 1,
                              &(IrAttrs){.decl = ifields.items[0]}, NULL, 0)->results[0];
    IrValue *idx_w = irb_inst(&cb, IR_BUILTIN_OP, &idx64, 1,
                              &(IrAttrs){.text = sv_from_cstr("zextOrBitCast_Int64_Word")},
                              &word_ty, 1)->results[0];
    IrValue *oob = emit_word_bin(&cb, "cmp_uge_Word", idx_w, count, i1_ty);
    irb_inst(&cb, IR_COND_FAIL_OP, &oob, 1,
             &(IrAttrs){.text = sv_from_cstr("Index out of range")}, NULL, 0);
    IrValue *el_a = irb_inst(&cb, IR_INDEX_ADDR_OP, (IrValue *[]){elems, idx_w}, 2,
                             NULL, NULL, 0)->results[0];
    IrValue *el_v = irb_inst(&cb, IR_LOAD_OP, &el_a, 1,
                             &(IrAttrs){.flags = IR_F_COPY}, NULL, 0)->results[0];
    irb_inst(&cb, IR_STORE_OP, (IrValue *[]){el_v, out_addr}, 2,
             &(IrAttrs){.flags = IR_F_INIT}, NULL, 0);
    irb_br(&cb, bb_cont, NULL, 0);

    irb_at(&cb, bb_slow);
    IrValue *slow_callee = call->operands[0];
    if (slow_callee->def && slow_callee->def->op == IR_FUNCTION_REF_OP &&
        slow_callee->def->at.func) {
        slow_callee = irb_func_ref(&cb, slow_callee->def->at.func);
    }
    IrValue *sops[4] = {slow_callee, out_addr, idx_val, arr_val};
    IrInst *slow_call = irb_inst(&cb, IR_APPLY_OP, sops, 4, &call->at, NULL, 0);
    if (!slow_call) { f->refused = true; return false; }
    if (slow_call_out) *slow_call_out = slow_call;
    irb_br(&cb, bb_cont, NULL, 0);

    for (uint32_t k = 0; k < call->operand_count; k++) call->operands[k]->uses--;
    ir_preds(f);
    return true;
}

/* ---- Part D3: Concrete Array append and insert (trivial fixed-size T) ---- */

static IrFunc *get_or_make_is_unique_native(IrModule *m);
static IrValue *emit_bridge_raw_addr(IrB *cb, IrValue *container_addr);
static IrValue *emit_load_bridge_bits_from_addr(IrB *cb, IrValue *raw_addr);
static bool is_local_unaliased_array_slot(const IrFunc *f, const IrValue *arr_addr, Arena *arena) {
    const IrValue *slot = arr_addr;
    while (slot && slot->def && slot->def->op == IR_BEGIN_ACCESS_OP && slot->def->operand_count >= 1)
        slot = slot->def->operands[0];
    if (!slot || !slot->is_addr || !slot->def || slot->def->op != IR_ALLOC_STACK_OP) return false;
    if (!f->blocks.count) return false;

    uint32_t vc = f->value_count;
    bool *is_acc = ONE_NEW_N(arena, bool, vc ? vc : 1);
    is_acc[slot->id] = true;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (i->op == IR_BEGIN_ACCESS_OP && i->result_count == 1 && i->operand_count >= 1 &&
                i->operands[0]->id < vc && is_acc[i->operands[0]->id]) {
                is_acc[i->results[0]->id] = true;
            }
        }
    }

    uint32_t bc = f->block_count ? f->block_count : 1;
    bool *has_append = ONE_NEW_N(arena, bool, bc);
    ONE_VEC(const IrInst *) exit_loads = {0};
    uint32_t init_stores = 0;

    for (uint32_t b = 0; b < f->blocks.count; b++) {
        const IrBlock *bb = f->blocks.items[b];
        for (const IrInst *i = bb->first; i; i = i->next) {
            bool touches = false;
            for (uint32_t n = 0; n < i->operand_count; n++) {
                if (i->operands[n]->id < vc && is_acc[i->operands[n]->id]) {
                    touches = true;
                    break;
                }
            }
            if (!touches) continue;
            if (i->op == IR_BEGIN_ACCESS_OP || i->op == IR_END_ACCESS_OP ||
                i->op == IR_DESTROY_ADDR_OP || i->op == IR_DEALLOC_STACK_OP ||
                i->op == IR_DEBUG_VALUE_OP) {
                continue;
            }
            if (i->op == IR_STORE_OP && i->operand_count == 2 &&
                is_acc[i->operands[1]->id] && !is_acc[i->operands[0]->id] &&
                (i->at.flags & IR_F_INIT)) {
                const IrValue *sv = i->operands[0];
                if (!sv->def || sv->def->op != IR_APPLY_OP || sv->def->result_count != 2 ||
                    !sv->def->operands[0]->def ||
                    sv->def->operands[0]->def->op != IR_FUNCTION_REF_OP ||
                    !sv->def->operands[0]->def->at.func ||
                    !sv->def->operands[0]->def->at.func->symbol ||
                    strcmp(sv->def->operands[0]->def->at.func->symbol,
                           k_sym_alloc_uninit_array) != 0 ||
                    sv->uses != 1) {
                    return false;
                }
                init_stores++;
                continue;
            }
            if (i->op == IR_APPLY_OP && i->operand_count == 3 &&
                i->operands[0]->def && i->operands[0]->def->op == IR_FUNCTION_REF_OP &&
                i->operands[0]->def->at.func && i->operands[0]->def->at.func->symbol &&
                strcmp(i->operands[0]->def->at.func->symbol, k_sym_array_append) == 0 &&
                is_acc[i->operands[2]->id] && !is_acc[i->operands[1]->id]) {
                if (bb->id < bc) has_append[bb->id] = true;
                continue;
            }
            if (i->op == IR_LOAD_OP && i->operand_count == 1 && is_acc[i->operands[0]->id]) {
                *ONE_PUSH(arena, &exit_loads) = i;
                continue;
            }
            return false;
        }
    }
    if (init_stores != 1) return false;

    /* Every exit load must not be able to reach any append call (neither later in
     * its own block nor via any CFG path). */
    for (uint32_t k = 0; k < exit_loads.count; k++) {
        const IrInst *ld = exit_loads.items[k];
        for (const IrInst *p = ld->next; p; p = p->next) {
            if (p->op == IR_APPLY_OP && p->operand_count == 3 &&
                p->operands[0]->def && p->operands[0]->def->op == IR_FUNCTION_REF_OP &&
                p->operands[0]->def->at.func && p->operands[0]->def->at.func->symbol &&
                strcmp(p->operands[0]->def->at.func->symbol, k_sym_array_append) == 0 &&
                is_acc[p->operands[2]->id]) {
                return false;
            }
        }
        bool *seen = ONE_NEW_N(arena, bool, bc);
        const IrBlock **wl = ONE_NEW_N(arena, const IrBlock *, f->blocks.count);
        uint32_t head = 0, tail = 0;
        if (ld->block->last) {
            for (uint32_t s = 0; s < ld->block->last->at.succ_count; s++) {
                const IrBlock *dst = ld->block->last->at.succs[s].block;
                if (dst && dst->id < bc && !seen[dst->id]) {
                    seen[dst->id] = true;
                    wl[tail++] = dst;
                }
            }
        }
        while (head < tail) {
            const IrBlock *cur = wl[head++];
            if (has_append[cur->id]) return false;
            if (!cur->last) continue;
            for (uint32_t s = 0; s < cur->last->at.succ_count; s++) {
                const IrBlock *dst = cur->last->at.succs[s].block;
                if (dst && dst->id < bc && !seen[dst->id]) {
                    seen[dst->id] = true;
                    wl[tail++] = dst;
                }
            }
        }
    }
    return true;
}

/* Match a chain of direct lazy constructors. Only trace slots initialized
 * locally and never exposed between initialization and the use in question.
 * Reading a closure field by type alone would conflate different callbacks. */
static const IrInst *lazy_slot_init(const IrValue *slot, const IrInst *use, IrOp op) {
    if (!slot || !slot->is_addr || !slot->def || slot->def->op != IR_ALLOC_STACK_OP ||
        slot->def->block != use->block) return NULL;
    const IrInst *init = NULL;
    for (const IrInst *i = use->prev; i && i != slot->def; i = i->prev) {
        for (uint32_t n = 0; n < i->operand_count; ++n) {
            if (i->operands[n] != slot) continue;
            if (init || i->op != op || n != 1) return NULL;
            init = i;
        }
    }
    return init;
}

typedef struct LazyStep {
    const Dcl *base, *predicate_bit;
    const Ty *output;
    HofClosure closure;
    IrValue *tmp;
} LazyStep;

static const IrInst *lazy_step(IrModule *m, const IrInst *use, IrValue *slot, LazyStep *step) {
    const Ty *type = slot->ty;
    const bool filter = is_swift_nominal(type, "LazyFilterSequence");
    if ((!filter && !is_swift_nominal(type, "LazyMapSequence")) ||
        (ty_decl(type)->flags & DCL_F_RESILIENT) ||
        type->as.nominal.arg_count != (filter ? 1u : 2u)) return NULL;
    const IrInst *store = lazy_slot_init(slot, use, IR_STORE_OP);
    if (!store || !(store->at.flags & IR_F_INIT)) return NULL;
    const IrInst *load = store->operands[0]->def;
    if (load && load->op == IR_COPY_VALUE_OP) load = load->operands[0]->def;
    if (!load || load->block != use->block || load->op != IR_LOAD_OP ||
        !(load->at.flags & IR_F_TAKE)) return NULL;
    const IrInst *init = lazy_slot_init(load->operands[0], load, IR_APPLY_OP);
    if (!init || init->operand_count != 4 || init->result_count || !init->operands[3]->is_addr)
        return NULL;
    const IrInst *ref = init->operands[0]->def;
    const IrFunc *fn = ref && ref->op == IR_FUNCTION_REF_OP ? ref->at.func : NULL;
    if (fn && fn->spec_origin) fn = fn->spec_origin;
    if (!fn || !fn->decl || !fn->decl->image || fn->decl->image != ty_decl(type)->image ||
        !fn->symbol || strcmp(fn->symbol, filter ?
          "$ss20LazySequenceProtocolPsE6filterys0a6FilterB0Vy8ElementsQzGSb7ElementQzcF" :
          "$ss20LazySequenceProtocolPsE3mapys0a3MapB0Vy8ElementsQzqd__Gqd__7ElementQzclF")) return NULL;

    const Ty *base = type->as.nominal.args[0];
    const Ty *source = init->operands[3]->ty;
    if (source != base && !(is_swift_array(base, NULL) &&
        is_swift_nominal(source, "LazySequence") && source->as.nominal.arg_count == 1 &&
        source->as.nominal.args[0] == base)) return NULL;
    DclList fields;
    if (!dcl_fields(m->cx, ty_decl(type), &fields) || fields.count != 2 ||
        !sv_eq_cstr(fields.items[0]->name, "_base") ||
        tl_field_type(m->cx, type, fields.items[0], NULL) != base) return NULL;
    step->base = fields.items[0];
    if (!trace_hof_closure(m, init->operands[2], &step->closure) || step->closure.cap_count ||
        !validate_hof_closure(m, &step->closure, filter ? 1 : 2, UINT32_MAX)) return NULL;
    const IrSig *s = step->closure.fn->sig;
    if (s->error || s->param_count != 1 || s->params[0].conv != IR_INDIRECT_IN_GUARANTEED ||
        s->result_count != 1) return NULL;
    if (filter) {
        const Ty *bi;
        StrView name;
        if (s->results[0].conv != IR_OUT_TRIVIAL || !is_swift_bool(s->results[0].ty) ||
            !is_swift_prim_int_struct(m, s->results[0].ty, &step->predicate_bit, &bi, &name) ||
            !sv_eq_cstr(name, "Int1")) return NULL;
    } else {
        step->output = type->as.nominal.args[1];
        if (s->results[0].conv != IR_INDIRECT_OUT || s->results[0].ty != step->output ||
            !is_trivial_fixed_ty(m, step->output, NULL)) return NULL;
    }
    return init;
}

static bool try_specialize_lazy_reduce(IrModule *m, IrFunc *f, IrInst *call, Arena *arena,
                                       IrInst **slow) {
    if (call->operand_count != 5 || call->result_count || !call->at.subs ||
        !(call->at.flags & IR_F_NOTHROW) || (call->at.flags & IR_F_IMPLICIT) ||
        !ir_opt_module_mode(m->cx)) return false;
    const IrInst *ref = call->operands[0]->def;
    if (!ref || ref->op != IR_FUNCTION_REF_OP || !ref->at.func || !ref->at.func->decl ||
        !ref->at.func->decl->image || !ref->at.func->symbol) return false;
    bool into = !strcmp(ref->at.func->symbol, "$sSTsE6reduce4into_qd__qd__n_yqd__z_7ElementQztKXEtKlF");
    if (!into && strcmp(ref->at.func->symbol, k_sym_reduce)) return false;
    IrValue *out = call->operands[1], *seed = call->operands[2], *receiver = call->operands[4];
    if (!out->is_addr || !seed->is_addr || out->ty != seed->ty ||
        !is_trivial_fixed_ty(m, out->ty, NULL) || !receiver->is_addr) return false;
    enum { MAX_LAZY_STEPS = 6 };
    LazyStep steps[MAX_LAZY_STEPS] = {0};
    uint32_t count = 0;
    const IrInst *use = call;
    const Ty *type = receiver->ty, *elem = NULL;
    while (!is_swift_array(type, &elem)) {
        if (count == MAX_LAZY_STEPS || receiver->ty != type) return false;
        use = lazy_step(m, use, receiver, &steps[count++]);
        if (!use) return false;
        receiver = use->operands[3];
        type = type->as.nominal.args[0];
    }
    if ((!count && !into) || !dcl_is_known(m->cx, ty_decl(type), DCL_K_ARRAY) ||
        !is_trivial_fixed_ty(m, elem, NULL) || !can_extract_array_raw_bits(m, type))
        return false;
    const Ty *current = elem;
    for (uint32_t k = count; k--;) {
        if (steps[k].closure.fn->sig->params[0].ty != current) return false;
        if (steps[k].output) current = steps[k].output;
    }
    HofClosure reduce = {0};
    if (!trace_hof_closure(m, call->operands[3], &reduce) ||
        !validate_hof_closure(m, &reduce, into ? 2 : 3, UINT32_MAX)) return false;
    const IrSig *r = reduce.fn->sig;
    if (ir_sig_error_addr(r) || r->param_count != 2 + reduce.cap_count ||
        r->params[0].ty != out->ty || r->params[1].ty != current ||
        r->params[1].conv != IR_INDIRECT_IN_GUARANTEED) return false;
    if (into) {
        if (r->result_count || r->params[0].conv != IR_INDIRECT_INOUT) return false;
    } else if (r->result_count != 1 || r->results[0].ty != out->ty ||
               r->results[0].conv != IR_INDIRECT_OUT ||
               r->params[0].conv != IR_INDIRECT_IN_GUARANTEED) return false;

    /* Keep the original receiver and its closures alive. Only traverse their
     * base fields and run the validated callbacks in element order. */
    IrB builder = {.m = m, .f = f, .block = call->block, .loc = call->loc, .scope = call->scope};
    IrB *b = &builder;
    IrBlock *entry = call->block, *generic = irb_block(b), *fast = irb_block(b);
    IrBlock *test = irb_block(b), *body = irb_block(b), *advance = irb_block(b);
    IrBlock *done = irb_block(b), *join = irb_block(b);
    split_block_after(f, call, join);
    irb_at(b, entry);
    IrValue *base = call->operands[4];
    for (uint32_t k = 0; k < count; k++) base = irb_field(b, base, steps[k].base);
    IrValue *array = irb_load(b, base, IR_F_COPY);
    IrValue *bits = emit_array_raw_bits(b, array);
    if (!bits) goto fail;
    irb_cond_br(b, emit_is_nonnative_check(b, bits), generic, fast);
    irb_at(b, generic);
    irb_destroy(b, array);
    if (!clone_call_into_block(b, call, slow) || !*slow) goto fail;
    (*slow)->at.flags |= IR_F_IMPLICIT;
    irb_br(b, join, NULL, 0);

    irb_at(b, fast);
    const Ty *word = ty_builtin(m->cx, "Word"), *i1 = ty_builtin(m->cx, "Int1");
    IrValue *n, *elements;
    emit_array_base_and_count(b, bits, elem, &n, &elements);
    IrValue *acc = irb_alloc_stack(b, out->ty, NULL);
    IrValue *result = into ? NULL : irb_alloc_stack(b, out->ty, NULL);
    irb_store(b, irb_load(b, seed, IR_F_TRIVIAL), acc, IR_F_TRIVIAL);
    for (uint32_t k = 0; k < count; k++)
        if (steps[k].output) steps[k].tmp = irb_alloc_stack(b, steps[k].output, NULL);
    IrValue *zero = emit_word_lit(b, 0);
    irb_br(b, test, &zero, 1);
    IrValue *idx = irb_param(b, test, word, false, IR_NONE);
    irb_at(b, test);
    irb_cond_br(b, emit_word_bin(b, "cmp_ult_Word", idx, n, i1), body, done);

    irb_at(b, body);
    IrValue *item = irb_index_addr(b, elements, idx);
    for (uint32_t k = count; k--;) {
        LazyStep *op = &steps[k];
        if (op->tmp) {
            IrValue *args[] = {op->tmp, item};
            if (!splice_hof_closure(b, &op->closure, args, 2, arena, NULL)) goto fail;
            item = op->tmp;
        } else {
            IrValue *predicate;
            if (!splice_hof_closure(b, &op->closure, &item, 1, arena, &predicate)) goto fail;
            IrBlock *keep = irb_block(b);
            irb_cond_br(b, irb_field(b, predicate, op->predicate_bit), keep, advance);
            irb_at(b, keep);
        }
    }
    if (into) {
        if (!splice_hof_closure(b, &reduce, (IrValue *[]){acc, item}, 2, arena, NULL)) goto fail;
    } else {
        IrValue *arguments[] = {result, acc, item};
        if (!splice_hof_closure(b, &reduce, arguments, 3, arena, NULL)) goto fail;
        irb_store(b, irb_load(b, result, IR_F_TRIVIAL), acc, IR_F_TRIVIAL);
    }
    irb_br(b, advance, NULL, 0);
    irb_at(b, advance);
    IrValue *next = emit_word_bin(b, "add_Word", idx, emit_word_lit(b, 1), word);
    irb_br(b, test, &next, 1);

    irb_at(b, done);
    irb_store(b, irb_load(b, acc, IR_F_TRIVIAL), out, IR_F_TRIVIAL);
    for (uint32_t k = count; k--;)
        if (steps[k].tmp) irb_dealloc_stack(b, steps[k].tmp);
    if (result) irb_dealloc_stack(b, result);
    irb_dealloc_stack(b, acc);
    irb_destroy(b, array);
    irb_br(b, join, NULL, 0);
    for (uint32_t k = 0; k < call->operand_count; k++) call->operands[k]->uses--;
    ir_preds(f);
    return true;
fail:
    f->refused = true;
    return false;
}

static const IrValue *insertion_root(const IrValue *v) {
    while (v->def && v->def->op == IR_BEGIN_ACCESS_OP) v = v->def->operands[0];
    return v;
}

static bool insertion_uses_count(const IrValue *idx, const IrValue *dst) {
    const IrInst *count = idx->def;
    if (!count || count->op != IR_APPLY_OP || count->operand_count != 2) return false;
    const IrInst *ref = count->operands[0]->def;
    if (!ref || ref->op != IR_FUNCTION_REF_OP || !ref->at.func || !ref->at.func->symbol ||
        strcmp(ref->at.func->symbol, "$sSa5countSivg") != 0) return false;
    const IrValue *base = count->operands[1];
    for (;;) {
        base = insertion_root(base);
        dst = insertion_root(dst);
        if (base == dst) return true;
        if (base->def && base->def->op == IR_LOAD_BORROW_OP) {
            base = base->def->operands[0];
            continue;
        }
        if (!base->def || (base->def->op != IR_STRUCT_EXTRACT_OP &&
                          base->def->op != IR_STRUCT_ELEMENT_ADDR_OP) ||
            !dst->def || dst->def->op != IR_STRUCT_ELEMENT_ADDR_OP ||
            base->def->at.decl != dst->def->at.decl) return false;
        base = base->def->operands[0];
        dst = dst->def->operands[0];
    }
}

/* A lowered count getter leaves its original call on the fallback edge.
 * Use it only as a hint. The index may be stale or another edge may pass
 * a different value, so compare against the current length at run time. */
static bool likely_end_insertion(const IrValue *idx, const IrValue *dst) {
    if (idx->def) return insertion_uses_count(idx, dst);
    const IrBlock *bb = idx->block;
    if (!bb || bb->preds.count != 2 || bb->params.count != 1) return false;
    for (uint32_t k = 0; k < 2; k++) {
        const IrInst *br = bb->preds.items[k]->last;
        if (br && br->op == IR_BR_OP && br->operand_count == 1 &&
            insertion_uses_count(br->operands[0], dst)) return true;
    }
    return false;
}

static bool try_specialize_array_insertion(IrModule *m, IrFunc *f, IrInst *call, Arena *arena,
                                           IrInst **slow_out) {
    if (!call || call->op != IR_APPLY_OP || call->result_count != 0 ||
        (call->operand_count != 3 && call->operand_count != 4))
        return false;
    const IrValue *cv = call->operands[0];
    if (!cv || !cv->def || cv->def->op != IR_FUNCTION_REF_OP || !cv->def->at.func ||
        !cv->def->at.func->symbol)
        return false;
    bool insert = call->operand_count == 4;
    bool replace = insert && strcmp(cv->def->at.func->symbol, k_sym_array_replace) == 0;
    if (!replace && strcmp(cv->def->at.func->symbol, insert ? k_sym_array_insert : k_sym_array_append) != 0)
        return false;
    /* Guard against re-specializing any slow-path fallback block. */
    if ((call->at.flags & IR_F_IMPLICIT) && call->next && call->next->op == IR_BR_OP) {
        const IrInst *head = call->prev;
        if (head && head->op == IR_FUNCTION_REF_OP) head = head->prev;
        if (!head && call->block->preds.count >= 1 && call->block->preds.count <= 4) {
            bool all_cond_to_self = true;
            for (uint32_t pi = 0; pi < call->block->preds.count; pi++) {
                const IrBlock *pb = call->block->preds.items[pi];
                if (!pb || !pb->last || pb->last->op != IR_COND_BR_OP ||
                    pb->last->at.succ_count != 2 ||
                    (pb->last->at.succs[0].block != call->block &&
                     pb->last->at.succs[1].block != call->block)) {
                    all_cond_to_self = false;
                    break;
                }
            }
            if (all_cond_to_self) return false;
        }
    }
    IrValue *elem_addr = call->operands[replace ? 2 : 1];
    IrValue *arr_addr = call->operands[call->operand_count - 1];
    const Ty *elem_ty = NULL;
    if (!elem_addr || !arr_addr || !elem_addr->is_addr || !arr_addr->is_addr) return false;
    if (!is_swift_array(arr_addr->ty, &elem_ty)) return false;
    IrValue *position = insert ? call->operands[2] : NULL;
    const Dcl *payload = NULL;
    if (replace) {
        /* Replacing i..<i with a singleton is insertion at i. Match the
         * actual range construction and the frozen, one-field container. */
        IrValue *range = call->operands[1];
        const Ty *one = elem_addr->ty;
        DclList fields;
        if (range->is_addr || !is_swift_nominal(range->ty, "Range") ||
            !range->def || range->def->op != IR_STRUCT_OP || range->def->operand_count != 2 ||
            range->def->operands[0] != range->def->operands[1] ||
            !is_swift_nominal(one, "CollectionOfOne") || one->as.nominal.arg_count != 1 ||
            one->as.nominal.args[0] != elem_ty || !(ty_decl(one)->flags & DCL_F_FROZEN) ||
            !dcl_fields(m->cx, ty_decl(one), &fields) || fields.count != 1 ||
            tl_field_type(m->cx, one, fields.items[0], NULL) != elem_ty ||
            !is_trivial_fixed_ty(m, one, NULL)) return false;
        payload = fields.items[0];
        position = range->def->operands[0];
    } else if (elem_ty != elem_addr->ty) return false;
    if (!is_trivial_fixed_ty(m, elem_ty, NULL)) return false;
    const TlInfo *info = tl_info(m->cx, elem_ty, NULL);
    if (!info || !info->fixed || info->stride == 0) return false;
    const Dcl *index_field = NULL;
    if (insert) {
        const Ty *idx = position->ty, *bi;
        StrView name;
        if (!ir_opt_module_mode(m->cx) || (call->at.flags & IR_F_IMPLICIT) ||
            !cv->def->at.func->decl || !cv->def->at.func->decl->image ||
            !info->is.copyable || !info->takable || info->is.address_only ||
            info->addressable || info->raw_layout || !info->size || info->stride > 16 ||
            position->is_addr ||
            !dcl_is_known(m->cx, ty_decl(idx), DCL_K_INT) ||
            !is_swift_prim_int_struct(m, idx, &index_field, &bi, &name) ||
            !sv_eq_cstr(name, "Int64") || !can_extract_array_raw_bits(m, arr_addr->ty)) return false;
    }
    bool at_end = insert && likely_end_insertion(position, arr_addr);
    IrFunc *uniq_fn = insert ? NULL : get_or_make_is_unique_native(m);
    if (!insert && !uniq_fn) return false;
    /* Check BEFORE emitting emit_bridge_raw_addr's struct_element_addr chain! */
    bool unaliased = !insert && is_local_unaliased_array_slot(f, arr_addr, arena);

    /* Yield straight-line bursts of >= 3 appends on the same array root to
     * ir_opt_array's coalesce_block_appends so the whole burst shares one
     * native/unique/capacity check instead of emitting N separate diamonds. */
    if (!insert) {
        const IrValue *root = arr_addr;
        while (root->def && root->def->op == IR_BEGIN_ACCESS_OP && root->def->operand_count == 1)
            root = root->def->operands[0];
        uint32_t same_cnt = 0;
        for (const IrInst *it = call->block->first; it; it = it->next) {
            if (it->op != IR_APPLY_OP || it->result_count != 0 || it->operand_count != 3) continue;
            const IrValue *icv = it->operands[0];
            if (!icv || !icv->def || icv->def->op != IR_FUNCTION_REF_OP ||
                !icv->def->at.func || !icv->def->at.func->symbol) continue;
            if (strcmp(icv->def->at.func->symbol, k_sym_array_append) != 0) continue;
            const IrValue *ir = it->operands[2];
            while (ir->def && ir->def->op == IR_BEGIN_ACCESS_OP && ir->def->operand_count == 1)
                ir = ir->def->operands[0];
            if (ir == root) same_cnt++;
        }
        if (same_cnt >= 2) return false;
    }

    const Ty *word_ty = ty_builtin(m->cx, "Word");
    const Ty *raw_ty = ty_builtin(m->cx, "RawPointer");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");

    IrBlock *entry_bb = call->block;
    IrB cb = {.m = m, .f = f, .block = entry_bb, .loc = call->loc, .scope = call->scope};
    IrBlock *bb_chk = irb_block(&cb);
    IrBlock *bb_fast = irb_block(&cb);
    IrBlock *bb_slow = irb_block(&cb);
    IrBlock *bb_cont = irb_block(&cb);

    split_block_after(f, call, bb_cont);

    irb_at(&cb, entry_bb);
    IrValue *raw_addr = emit_bridge_raw_addr(&cb, arr_addr);
    if (!raw_addr) { f->refused = true; return false; }
    IrValue *bits = emit_load_bridge_bits_from_addr(&cb, raw_addr);
    IrValue *is_nonnative = emit_is_nonnative_check(&cb, bits);
    irb_cond_br(&cb, is_nonnative, bb_slow, bb_chk);

    irb_at(&cb, bb_chk);
    IrValue *addr_w = emit_word_bin(&cb, "and_Word", bits,
                                    emit_word_lit(&cb, SPEC_BRIDGE_ADDR_MASK), word_ty);
    IrValue *base_ptr = irb_inst(&cb, IR_BUILTIN_OP, &addr_w, 1,
                                 &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")},
                                 &raw_ty, 1)->results[0];
    IrValue *cnt_raw = irb_inst(&cb, IR_INDEX_RAW_POINTER_OP,
                                (IrValue *[]){base_ptr, emit_word_lit(&cb, (uint64_t)SPEC_ARRAY_COUNT_OFFSET)},
                                2, NULL, NULL, 0)->results[0];
    IrValue *cnt_addr = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &cnt_raw, 1,
                                 &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
    IrValue *cnt = irb_inst(&cb, IR_LOAD_OP, &cnt_addr, 1,
                            &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *cap_raw = irb_inst(&cb, IR_INDEX_RAW_POINTER_OP,
                                (IrValue *[]){base_ptr, emit_word_lit(&cb, (uint64_t)SPEC_ARRAY_CAP_OFFSET)},
                                2, NULL, NULL, 0)->results[0];
    IrValue *cap_addr = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &cap_raw, 1,
                                 &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
    IrValue *cap_bits = irb_inst(&cb, IR_LOAD_OP, &cap_addr, 1,
                                 &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *cap = emit_word_bin(&cb, "lshr_Word", cap_bits, emit_word_lit(&cb, 1), word_ty);
    IrValue *has_room = emit_word_bin(&cb, "cmp_ult_Word", cnt, cap, i1_ty);
    IrValue *can_fast = has_room;
    IrValue *pos = cnt, *tail = NULL;
    if (insert) {
        IrValue *index = irb_field(&cb, position, index_field);
        pos = irb_builtin(&cb, "zextOrBitCast_Int64_Word", NULL, word_ty, &index, 1);
        /* Unsigned comparison also rejects negative indices. */
        IrValue *valid = emit_word_bin(&cb, at_end ? "cmp_eq_Word" : "cmp_ule_Word", pos, cnt, i1_ty);
        can_fast = emit_word_bin(&cb, "and_Int1", has_room, valid, i1_ty);
        if (!at_end) {
            /* Leave large suffixes to the bulk move in the original implementation. */
            tail = emit_word_bin(&cb, "sub_Word", cnt, pos, word_ty);
            IrValue *small = emit_word_bin(&cb, "cmp_ule_Word", tail, emit_word_lit(&cb, 64), i1_ty);
            can_fast = emit_word_bin(&cb, "and_Int1", can_fast, small, i1_ty);
        }
        IrValue *uniq = irb_inst(&cb, IR_IS_UNIQUE_OP, &raw_addr, 1, NULL, NULL, 0)->results[0];
        can_fast = emit_word_bin(&cb, "and_Int1", can_fast, uniq, i1_ty);
    } else if (!unaliased) {
        IrValue *uniq_fref = irb_func_ref(&cb, uniq_fn);
        IrValue *is_uniq = irb_inst(&cb, IR_APPLY_OP, (IrValue *[]){uniq_fref, base_ptr}, 2,
                                    NULL, NULL, 0)->results[0];
        can_fast = emit_word_bin(&cb, "and_Int1", can_fast, is_uniq, i1_ty);
    }
    irb_cond_br(&cb, can_fast, bb_fast, bb_slow);

    irb_at(&cb, bb_fast);
    if (payload) elem_addr = irb_field(&cb, elem_addr, payload);
    IrValue *el_val = irb_inst(&cb, IR_LOAD_OP, &elem_addr, 1,
                               &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *el_off = emit_word_bin(&cb, "add_Word",
                                    emit_word_bin(&cb, "mul_Word", pos,
                                                  emit_word_lit(&cb, (uint64_t)info->stride),
                                                  word_ty),
                                    emit_word_lit(&cb, (uint64_t)SPEC_ARRAY_ELEMS_OFFSET),
                                    word_ty);
    IrValue *dst_raw = irb_inst(&cb, IR_INDEX_RAW_POINTER_OP,
                                (IrValue *[]){base_ptr, el_off}, 2, NULL, NULL, 0)->results[0];
    IrValue *dst_addr = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &dst_raw, 1,
                                 &(IrAttrs){.ty = elem_ty}, NULL, 0)->results[0];
    if (tail) {
        /* Shift the overlapping suffix backwards before filling the gap.
         * Keep the mutation a leaf operation inside a field access. */
        IrBlock *test = irb_block(&cb), *shift = irb_block(&cb), *fill = irb_block(&cb);
        IrValue *n = irb_param(&cb, test, word_ty, false, IR_NONE);
        irb_br(&cb, test, &tail, 1);
        irb_at(&cb, test);
        IrValue *more = emit_word_bin(&cb, "cmp_ne_Word", n, emit_word_lit(&cb, 0), i1_ty);
        irb_cond_br(&cb, more, shift, fill);
        irb_at(&cb, shift);
        IrValue *prev = emit_word_bin(&cb, "sub_Word", n, emit_word_lit(&cb, 1), word_ty);
        IrValue *from = irb_inst(&cb, IR_INDEX_ADDR_OP, (IrValue *[]){dst_addr, prev},
                                 2, NULL, NULL, 0)->results[0];
        IrValue *to = irb_inst(&cb, IR_INDEX_ADDR_OP, (IrValue *[]){dst_addr, n},
                               2, NULL, NULL, 0)->results[0];
        IrAttrs trivial = {.flags = IR_F_TRIVIAL};
        IrValue *v = irb_inst(&cb, IR_LOAD_OP, &from, 1, &trivial, NULL, 0)->results[0];
        irb_inst(&cb, IR_STORE_OP, (IrValue *[]){v, to}, 2, &trivial, NULL, 0);
        irb_br(&cb, test, &prev, 1);
        irb_at(&cb, fill);
    }
    irb_inst(&cb, IR_STORE_OP, (IrValue *[]){el_val, dst_addr}, 2,
             &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
    IrValue *new_cnt = emit_word_bin(&cb, "add_Word", cnt, emit_word_lit(&cb, 1), word_ty);
    irb_inst(&cb, IR_STORE_OP, (IrValue *[]){new_cnt, cnt_addr}, 2,
             &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
    irb_br(&cb, bb_cont, NULL, 0);

    irb_at(&cb, bb_slow);
    IrInst *slow = NULL;
    if (!clone_call_into_block(&cb, call, &slow) || !slow) {
        f->refused = true;
        return false;
    }
    slow->at.flags |= IR_F_IMPLICIT;
    irb_br(&cb, bb_cont, NULL, 0);

    for (uint32_t n = 0; n < call->operand_count; n++) call->operands[n]->uses--;
    ir_preds(f);
    if (slow_out) *slow_out = slow;
    return true;
}

/* ---- Part D4: Concrete ArraySlice<T> Collection witness fast paths ---- */

static bool is_swift_array_slice(const Ty *t, const Ty **elem_out) {
    if (!is_swift_nominal(t, "ArraySlice") || t->as.nominal.arg_count != 1) return false;
    if (elem_out) *elem_out = t->as.nominal.args[0];
    return true;
}

static IrValue *emit_load_word_at_off(IrB *cb, IrValue *addr, int64_t byte_off) {
    const Ty *word_ty = ty_builtin(cb->m->cx, "Word");
    IrValue *rp = irb_inst(cb, IR_ADDRESS_TO_POINTER_OP, &addr, 1, NULL, NULL, 0)->results[0];
    if (byte_off != 0) {
        IrValue *off = emit_word_lit(cb, (uint64_t)byte_off);
        rp = irb_inst(cb, IR_INDEX_RAW_POINTER_OP, (IrValue *[]){rp, off}, 2, NULL, NULL, 0)->results[0];
    }
    IrValue *pa = irb_inst(cb, IR_POINTER_TO_ADDRESS_OP, &rp, 1,
                           &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
    return irb_inst(cb, IR_LOAD_OP, &pa, 1, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
}

static bool try_specialize_arrayslice_apply(IrModule *m, IrFunc *f, IrInst *call) {
    if (!call || call->op != IR_APPLY_OP || call->operand_count < 2) return false;
    const IrValue *cv = call->operands[0];
    if (!cv || !cv->def || cv->def->op != IR_WITNESS_METHOD_OP || !cv->def->at.decl)
        return false;
    const IrInst *wm = cv->def;
    const Ty *elem_ty = NULL;
    if (!is_swift_array_slice(wm->at.ty, &elem_ty) || !is_trivial_fixed_ty(m, elem_ty, NULL))
        return false;
    StrView rname = wm->at.decl->name;
    const Ty *word_ty = ty_builtin(m->cx, "Word");
    IrB cb = {.m = m, .f = f, .block = call->block, .loc = call->loc, .scope = call->scope};

    /* count: () -> Int */
    if (sv_eq_cstr(rname, "count") && call->result_count == 1 && call->operand_count == 2) {
        IrValue *sl = call->operands[1];
        IrValue *res = call->results[0];
        const Dcl *id = ty_decl(res->ty);
        if (!sl->is_addr || !is_swift_nominal(res->ty, "Int") || !id) return false;
        IrInst *ins = call;
        IrValue *rp = ir_insert_before(ins, IR_ADDRESS_TO_POINTER_OP, &sl, 1, NULL, NULL, 0)->results[0];
        IrValue *s_rp = ir_insert_before(ins, IR_INDEX_RAW_POINTER_OP,
                                         (IrValue *[]){rp, ir_insert_before(ins, IR_INTEGER_LITERAL_OP, NULL, 0, &(IrAttrs){.ty = word_ty, .text = sv_from_cstr("16")}, NULL, 0)->results[0]},
                                         2, NULL, NULL, 0)->results[0];
        IrValue *s_a = ir_insert_before(ins, IR_POINTER_TO_ADDRESS_OP, &s_rp, 1,
                                        &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
        IrValue *start_w = ir_insert_before(ins, IR_LOAD_OP, &s_a, 1,
                                            &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
        IrValue *e_rp = ir_insert_before(ins, IR_INDEX_RAW_POINTER_OP,
                                         (IrValue *[]){rp, ir_insert_before(ins, IR_INTEGER_LITERAL_OP, NULL, 0, &(IrAttrs){.ty = word_ty, .text = sv_from_cstr("24")}, NULL, 0)->results[0]},
                                         2, NULL, NULL, 0)->results[0];
        IrValue *e_a = ir_insert_before(ins, IR_POINTER_TO_ADDRESS_OP, &e_rp, 1,
                                        &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
        IrValue *end_bits = ir_insert_before(ins, IR_LOAD_OP, &e_a, 1,
                                             &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
        IrValue *one = ir_insert_before(ins, IR_INTEGER_LITERAL_OP, NULL, 0,
                                        &(IrAttrs){.ty = word_ty, .text = sv_from_cstr("1")}, NULL, 0)->results[0];
        IrValue *end_w = ir_insert_before(ins, IR_BUILTIN_OP, (IrValue *[]){end_bits, one}, 2,
                                          &(IrAttrs){.text = sv_from_cstr("lshr_Word")}, &word_ty, 1)->results[0];
        IrValue *cnt_w = ir_insert_before(ins, IR_BUILTIN_OP, (IrValue *[]){end_w, start_w}, 2,
                                          &(IrAttrs){.text = sv_from_cstr("sub_Word")}, &word_ty, 1)->results[0];
        const Ty *i64_ty = ty_builtin(m->cx, "Int64");
        IrValue *cnt_64 = ir_insert_before(ins, IR_BUILTIN_OP, &cnt_w, 1,
                                           &(IrAttrs){.text = sv_from_cstr("zextOrBitCast_Word_Int64")},
                                           &i64_ty, 1)->results[0];
        IrValue *cnt_i = ir_insert_before(ins, IR_STRUCT_OP, &cnt_64, 1,
                                          &(IrAttrs){.ty = res->ty}, NULL, 0)->results[0];
        (void)cb;
        Arena tmp;
        arena_init(&tmp, 4096);
        replace_value_and_scopes(f, &tmp, res, cnt_i);
        arena_free(&tmp);
        ir_remove(call);
        return true;
    }

    /* startIndex / endIndex: (@out Int, @in_guaranteed ArraySlice) -> () */
    if ((sv_eq_cstr(rname, "startIndex") || sv_eq_cstr(rname, "endIndex")) &&
        call->result_count == 0 && call->operand_count == 3) {
        IrValue *out_a = call->operands[1];
        IrValue *sl = call->operands[2];
        if (!out_a->is_addr || !sl->is_addr || !is_swift_nominal(out_a->ty, "Int")) return false;
        bool is_end = sv_eq_cstr(rname, "endIndex");
        IrInst *ins = call;
        IrValue *rp = ir_insert_before(ins, IR_ADDRESS_TO_POINTER_OP, &sl, 1, NULL, NULL, 0)->results[0];
        IrValue *off = ir_insert_before(ins, IR_INTEGER_LITERAL_OP, NULL, 0,
                                        &(IrAttrs){.ty = word_ty,
                                                   .text = sv_from_cstr(is_end ? "24" : "16")},
                                        NULL, 0)->results[0];
        IrValue *f_rp = ir_insert_before(ins, IR_INDEX_RAW_POINTER_OP,
                                         (IrValue *[]){rp, off}, 2, NULL, NULL, 0)->results[0];
        IrValue *f_a = ir_insert_before(ins, IR_POINTER_TO_ADDRESS_OP, &f_rp, 1,
                                        &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
        IrValue *val_w = ir_insert_before(ins, IR_LOAD_OP, &f_a, 1,
                                          &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
        if (is_end) {
            IrValue *one = ir_insert_before(ins, IR_INTEGER_LITERAL_OP, NULL, 0,
                                            &(IrAttrs){.ty = word_ty, .text = sv_from_cstr("1")},
                                            NULL, 0)->results[0];
            val_w = ir_insert_before(ins, IR_BUILTIN_OP, (IrValue *[]){val_w, one}, 2,
                                     &(IrAttrs){.text = sv_from_cstr("lshr_Word")},
                                     &word_ty, 1)->results[0];
        }
        const Ty *i64_ty = ty_builtin(m->cx, "Int64");
        IrValue *val_64 = ir_insert_before(ins, IR_BUILTIN_OP, &val_w, 1,
                                           &(IrAttrs){.text = sv_from_cstr("zextOrBitCast_Word_Int64")},
                                           &i64_ty, 1)->results[0];
        IrValue *val_i = ir_insert_before(ins, IR_STRUCT_OP, &val_64, 1,
                                          &(IrAttrs){.ty = out_a->ty}, NULL, 0)->results[0];
        ir_insert_before(ins, IR_STORE_OP, (IrValue *[]){val_i, out_a}, 2,
                         &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
        ir_remove(call);
        return true;
    }

    /* index(after:): (@out Int, @in_guaranteed Int, @in_guaranteed ArraySlice) -> () */
    if (sv_eq_cstr(rname, "index") && call->result_count == 0 && call->operand_count == 4) {
        IrValue *out_a = call->operands[1];
        IrValue *idx_a = call->operands[2];
        if (!out_a->is_addr || !idx_a->is_addr || !is_swift_nominal(out_a->ty, "Int") ||
            !is_swift_nominal(idx_a->ty, "Int"))
            return false;
        const Dcl *int_decl = ty_decl(out_a->ty);
        DclList ifields;
        if (!int_decl || !dcl_fields(m->cx, int_decl, &ifields) || ifields.count != 1)
            return false;
        IrInst *ins = call;
        IrValue *idx_i = ir_insert_before(ins, IR_LOAD_OP, &idx_a, 1,
                                          &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
        IrValue *idx_w = ir_insert_before(ins, IR_STRUCT_EXTRACT_OP, &idx_i, 1,
                                          &(IrAttrs){.decl = ifields.items[0]}, NULL, 0)->results[0];
        const Ty *i64_ty = ty_builtin(m->cx, "Int64");
        IrValue *one = ir_insert_before(ins, IR_INTEGER_LITERAL_OP, NULL, 0,
                                        &(IrAttrs){.ty = i64_ty, .text = sv_from_cstr("1")},
                                        NULL, 0)->results[0];
        IrValue *next_w = ir_insert_before(ins, IR_BUILTIN_OP, (IrValue *[]){idx_w, one}, 2,
                                           &(IrAttrs){.text = sv_from_cstr("add_Int64")},
                                           &i64_ty, 1)->results[0];
        IrValue *next_i = ir_insert_before(ins, IR_STRUCT_OP, &next_w, 1,
                                           &(IrAttrs){.ty = out_a->ty}, NULL, 0)->results[0];
        ir_insert_before(ins, IR_STORE_OP, (IrValue *[]){next_i, out_a}, 2,
                         &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
        ir_remove(call);
        return true;
    }

    return false;
}

/* ---- Part D4b: Generic concrete Collection.count O(1) devirtualization ---- */

static IrFunc *find_concrete_method_by_decl(const IrModule *m, const Dcl *d, const Ty *self_ty) {
    if (!m || !d || !self_ty) return NULL;
    const Dcl *getter = (d->kind == DCL_VAR || d->kind == DCL_SUBSCRIPT)
        ? dcl_accessor(m->cx, d, DCL_GET) : NULL;
    for (uint32_t i = 0; i < m->funcs.count; i++) {
        IrFunc *cf = m->funcs.items[i];
        if (!cf || cf->is_declaration || cf->refused || cf->stage != IR_CANONICAL) continue;
        if (cf->generics || cf->is_thunk || cf->context || cf->is_dynamic_replaceable) continue;
        if (cf->decl != d && (!getter || cf->decl != getter)) continue;
        if (!cf->sig || cf->sig->rep != IR_REP_METHOD) continue;
        if (cf->sig->error || cf->sig->async || cf->sig->coro != IR_CORO_NONE) continue;
        if (!cf->sig->param_count) continue;
        if (cf->sig->params[cf->sig->param_count - 1u].ty != self_ty) continue;
        return cf;
    }
    return NULL;
}

static bool is_int_step_plus_one(OneCx *cx, const IrFunc *fn, const Ty *int_ty,
                                 const Dcl *int_field) {
    if (!fn || !fn->sig || fn->sig->param_count != 2 || fn->sig->result_count != 1) return false;
    if (fn->sig->params[0].ty != int_ty || fn->sig->results[0].ty != int_ty) return false;
    if (ir_conv_is_addr(fn->sig->params[0].conv) || ir_conv_is_addr(fn->sig->results[0].conv))
        return false;
    if (fn->blocks.count != 1 || !fn->blocks.items[0]->last) return false;
    const IrBlock *bb = fn->blocks.items[0];
    if (bb->params.count != 2 || bb->last->op != IR_RETURN_OP || bb->last->operand_count != 1)
        return false;
    const IrValue *p0 = bb->params.items[0];
    const IrValue *ret = bb->last->operands[0];

    /* Only allow pure arithmetic on p0 returning p0 + 1 (wrapping or trapping). */
    for (const IrInst *ci = bb->first; ci; ci = ci->next) {
        switch (ci->op) {
        case IR_INTEGER_LITERAL_OP:
        case IR_STRUCT_OP:
        case IR_STRUCT_EXTRACT_OP:
        case IR_TUPLE_EXTRACT_OP:
        case IR_BUILTIN_OP:
        case IR_COND_FAIL_OP:
        case IR_RETURN_OP:
        case IR_DEBUG_VALUE_OP:
            break;
        default:
            return false;
        }
    }
    const IrValue *val = ret;
    if (val->def && val->def->op == IR_STRUCT_OP && val->def->operand_count == 1)
        val = val->def->operands[0];
    if (!val || !val->def) return false;
    const IrInst *op = val->def;
    if (op->op == IR_TUPLE_EXTRACT_OP && op->at.index == 0 && op->operand_count == 1 &&
        op->operands[0]->def && op->operands[0]->def->op == IR_BUILTIN_OP &&
        sv_eq_cstr(op->operands[0]->def->at.text, "sadd_with_overflow_Int64") &&
        op->operands[0]->def->operand_count == 3) {
        op = op->operands[0]->def;
    } else if (op->op != IR_BUILTIN_OP || !sv_eq_cstr(op->at.text, "add_Int64") ||
               op->operand_count != 2) {
        return false;
    }
    const IrValue *a = op->operands[0], *b = op->operands[1];
    uint64_t lit = 0;
    bool a_is_p0 = (a && a->def && a->def->op == IR_STRUCT_EXTRACT_OP &&
                    a->def->at.decl == int_field && a->def->operands[0] == p0);
    bool b_is_p0 = (b && b->def && b->def->op == IR_STRUCT_EXTRACT_OP &&
                    b->def->at.decl == int_field && b->def->operands[0] == p0);
    if (a_is_p0 && b && b->def && b->def->op == IR_INTEGER_LITERAL_OP &&
        sv_eq_cstr(b->def->at.text, "1")) {
        (void)cx; (void)lit;
        return true;
    }
    if (b_is_p0 && a && a->def && a->def->op == IR_INTEGER_LITERAL_OP &&
        sv_eq_cstr(a->def->at.text, "1")) {
        return true;
    }
    return false;
}

static bool emit_call_or_inline_getter(IrModule *m, IrFunc *caller, IrInst *before,
                                       IrFunc *getter, IrValue *self_arg, Arena *arena,
                                       IrValue **out_val) {
    if (!getter || !getter->sig || getter->sig->param_count != 1 || getter->sig->result_count != 1)
        return false;
    const IrSlotTy *sp = &getter->sig->params[0];
    bool need_borrow_end = false;
    IrValue *arg = self_arg;
    if (self_arg->is_addr && !ir_conv_is_addr(sp->conv)) {
        if (sp->conv == IR_IN_TRIVIAL && is_trivial_ty(m, self_arg->ty, NULL)) {
            IrInst *ld = ir_insert_before(before, IR_LOAD_OP, &self_arg, 1,
                                          &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
            if (!ld || ld->result_count != 1) return false;
            arg = ld->results[0];
        } else if (sp->conv == IR_IN_GUARANTEED) {
            IrInst *lb = ir_insert_before(before, IR_LOAD_BORROW_OP, &self_arg, 1, NULL, NULL, 0);
            if (!lb || lb->result_count != 1) return false;
            arg = lb->results[0];
            need_borrow_end = true;
        } else {
            return false;
        }
    } else if (!self_arg->is_addr && ir_conv_is_addr(sp->conv)) {
        return false;
    }

    if (can_inline_witness_body(getter)) {
        const IrBlock *bb = getter->blocks.items[0];
        if (bb->params.count != 1) return false;
        uint32_t vcap = getter->value_count;
        IrValue **vmap = ONE_NEW_N(arena, IrValue *, vcap ? vcap : 1);
        vmap[bb->params.items[0]->id] = arg;
        IrValue *rv = NULL;
        for (const IrInst *ci = bb->first; ci; ci = ci->next) {
            if (ci->op == IR_RETURN_OP) {
                if (ci->operand_count != 1) return false;
                rv = vmap[ci->operands[0]->id];
                break;
            }
            IrValue **ops = ci->operand_count ? ONE_NEW_N(arena, IrValue *, ci->operand_count) : NULL;
            for (uint32_t k = 0; k < ci->operand_count; k++) {
                uint32_t id = ci->operands[k]->id;
                if (id >= vcap || !vmap[id]) return false;
                ops[k] = vmap[id];
            }
            const Ty **rtypes = NULL;
            uint32_t rcount = 0;
            if (ci->op == IR_BUILTIN_OP && ci->result_count) {
                rtypes = ONE_NEW_N(arena, const Ty *, ci->result_count);
                for (uint32_t r = 0; r < ci->result_count; r++) rtypes[r] = ci->results[r]->ty;
                rcount = ci->result_count;
            }
            IrInst *ni = ir_insert_before(before, ci->op, ops, ci->operand_count,
                                          &ci->at, rtypes, rcount);
            if (!ni || ni->result_count != ci->result_count) return false;
            for (uint32_t r = 0; r < ci->result_count; r++)
                vmap[ci->results[r]->id] = ni->results[r];
        }
        if (need_borrow_end)
            (void)ir_insert_before(before, IR_END_BORROW_OP, &arg, 1, NULL, NULL, 0);
        if (!rv) return false;
        *out_val = rv;
        (void)caller;
        return true;
    }

    IrInst *fref = ir_insert_before(before, IR_FUNCTION_REF_OP, NULL, 0,
                                    &(IrAttrs){.func = getter}, NULL, 0);
    if (!fref || fref->result_count != 1) return false;
    IrValue *ops[2] = {fref->results[0], arg};
    IrInst *ap = ir_insert_before(before, IR_APPLY_OP, ops, 2,
                                  &(IrAttrs){.flags = IR_F_NOTHROW}, NULL, 0);
    if (need_borrow_end)
        (void)ir_insert_before(before, IR_END_BORROW_OP, &arg, 1, NULL, NULL, 0);
    if (!ap || ap->result_count != 1) return false;
    *out_val = ap->results[0];
    return true;
}

static IrFunc *get_or_make_libc_memchr(IrModule *m) {
    static const char *const sym = "memchr";
    IrFunc *fn = ir_find_func(m, sym);
    if (fn) return fn;
    const Ty *raw_ty = ty_builtin(m->cx, "RawPointer");
    const Ty *word_ty = ty_builtin(m->cx, "Word");
    if (!raw_ty || !word_ty) return NULL;
    IrSlotTy params[3] = {
        {.ty = raw_ty, .conv = IR_IN_TRIVIAL},
        {.ty = word_ty, .conv = IR_IN_TRIVIAL},
        {.ty = word_ty, .conv = IR_IN_TRIVIAL},
    };
    IrSlotTy res = {.ty = raw_ty, .conv = IR_OUT_TRIVIAL};
    IrSig s = {
        .rep = IR_REP_THIN,
        .params = params, .param_count = 3,
        .results = &res, .result_count = 1,
    };
    const IrSig *sig = ir_sig(m->cx, &s);
    if (!sig) return NULL;
    return ir_func(m, sym, IR_EXTERNAL, sig, NULL);
}

/* Lower Unsafe[Mutable]RawBufferPointer.firstIndex(of:) to libc memchr. */
static bool try_specialize_rawbuf_first_index(IrModule *m, IrFunc *f, IrInst *call, Arena *arena) {
    OneCx *cx = m->cx;
    if (!m->opt_high_level || !call || call->op != IR_APPLY_OP ||
        ir_own_operands(call) != call->operand_count)
        return false;
    bool indirect = (call->result_count == 0 && call->operand_count == 4);
    bool direct = (call->result_count == 1 && call->operand_count == 3);
    if (!indirect && !direct) return false;
    const IrInst *cdef = call->operands[0] ? call->operands[0]->def : NULL;
    if (!cdef || cdef->op != IR_FUNCTION_REF_OP || !cdef->at.func) return false;
    const Dcl *d = cdef->at.func->decl;
    const Dcl *int_decl = dcl_known(cx, DCL_K_INT);
    if (!d || !int_decl || !d->image || d->image != int_decl->image ||
        d->kind != DCL_FUNC || !sv_eq_cstr(d->name, "firstIndex"))
        return false;
    const DclParam *params = NULL;
    uint32_t pcount = 0;
    if (!dcl_params(cx, d, &params, &pcount) || pcount != 1 ||
        !sv_eq_cstr(params[0].label, "of"))
        return false;

    IrValue *out_addr = indirect ? call->operands[1] : NULL;
    IrValue *needle_arg = indirect ? call->operands[2] : call->operands[1];
    IrValue *self_arg = indirect ? call->operands[3] : call->operands[2];
    const Ty *ret_ty = indirect ? out_addr->ty : call->results[0]->ty;
    const Ty *raw = self_arg->ty;
    if (!raw || (!is_swift_nominal(raw, "UnsafeMutableRawBufferPointer") &&
                 !is_swift_nominal(raw, "UnsafeRawBufferPointer")))
        return false;
    if (!(ty_decl(raw)->flags & DCL_F_FROZEN)) return false;

    const Ty *needle_ty = needle_arg->ty;
    const Ty *i8_ty = ty_builtin(cx, "Int8");
    const Ty *i64_ty = ty_builtin(cx, "Int64");
    const Ty *word_ty = ty_builtin(cx, "Word");
    const Ty *raw_ty = ty_builtin(cx, "RawPointer");
    const Ty *i1_ty = ty_builtin(cx, "Int1");
    if (!i8_ty || !i64_ty || !word_ty || !raw_ty || !i1_ty) return false;
    if (!is_swift_nominal(needle_ty, "UInt8") || !ty_decl(needle_ty) ||
        !(ty_decl(needle_ty)->flags & DCL_F_FROZEN))
        return false;
    DclList u8f = {0};
    if (!dcl_fields(cx, ty_decl(needle_ty), &u8f) || u8f.count != 1 ||
        tl_field_type(cx, needle_ty, u8f.items[0], NULL) != i8_ty)
        return false;

    const Ty *int_ty = NULL;
    if (!is_swift_optional(ret_ty, &int_ty) || ty_decl(int_ty) != int_decl)
        return false;
    DclList intf = {0}, rf = {0}, pf = {0};
    if (!dcl_fields(cx, int_decl, &intf) || intf.count != 1 ||
        tl_field_type(cx, int_ty, intf.items[0], NULL) != i64_ty)
        return false;
    if (!dcl_fields(cx, ty_decl(raw), &rf) || rf.count != 2 ||
        !sv_eq_cstr(rf.items[0]->name, "_position") ||
        !sv_eq_cstr(rf.items[1]->name, "_end"))
        return false;
    const Ty *pos_opt = tl_field_type(cx, raw, rf.items[0], NULL);
    const Ty *pos_ty = NULL;
    if (!pos_opt || tl_field_type(cx, raw, rf.items[1], NULL) != pos_opt ||
        !is_swift_optional(pos_opt, &pos_ty) || !ty_decl(pos_ty) ||
        !(ty_decl(pos_ty)->flags & DCL_F_FROZEN) ||
        !dcl_fields(cx, ty_decl(pos_ty), &pf) || pf.count != 1 ||
        tl_field_type(cx, pos_ty, pf.items[0], NULL) != raw_ty)
        return false;
    const Dcl *some = NULL, *none = NULL;
    if (!get_optional_cases(m, &some, &none)) return false;
    IrFunc *memchr_fn = get_or_make_libc_memchr(m);
    if (!memchr_fn) return false;

    IrBlock *entry = call->block;
    IrB cb = {.m = m, .f = f, .block = entry, .loc = call->loc, .scope = call->scope, .implicit = true};
    IrBlock *bb_start = irb_block(&cb);
    IrBlock *bb_end = irb_block(&cb);
    IrBlock *bb_call = irb_block(&cb);
    IrBlock *bb_some = irb_block(&cb);
    IrBlock *bb_none = irb_block(&cb);
    IrBlock *bb_join = irb_block(&cb);
    IrValue *join_res = direct ? irb_param(&cb, bb_join, ret_ty, false, IR_NONE) : NULL;

    if (direct) replace_value_and_scopes(f, arena, call->results[0], join_res);
    split_block_after(f, call, bb_join);

    irb_at(&cb, entry);
    IrValue *raw_val = self_arg->is_addr
        ? irb_load(&cb, self_arg, IR_F_TRIVIAL)
        : self_arg;
    IrValue *needle_val = needle_arg->is_addr
        ? irb_load(&cb, needle_arg, IR_F_TRIVIAL)
        : needle_arg;
    IrValue *pos_v = irb_field(&cb, raw_val, rf.items[0]);
    IrValue *end_v = irb_field(&cb, raw_val, rf.items[1]);
    IrCase cases[2] = {{.decl = some}, {.decl = none}};
    IrValue *a = irb_param(&cb, bb_start, pos_ty, false, IR_NONE);
    IrValue *z = irb_param(&cb, bb_end, pos_ty, false, IR_NONE);
    irb_switch_enum(&cb, pos_v, cases, (IrBlock *[]){bb_start, bb_none}, 2);

    irb_at(&cb, bb_start);
    irb_switch_enum(&cb, end_v, cases, (IrBlock *[]){bb_end, bb_none}, 2);

    irb_at(&cb, bb_end);
    IrValue *ap = irb_field(&cb, a, pf.items[0]);
    IrValue *zp = irb_field(&cb, z, pf.items[0]);
    IrValue *lo = irb_builtin(&cb, "ptrtoint_Word", NULL, word_ty, &ap, 1);
    IrValue *hi = irb_builtin(&cb, "ptrtoint_Word", NULL, word_ty, &zp, 1);
    IrValue *nonempty = emit_word_bin(&cb, "cmp_ugt_Word", hi, lo, i1_ty);
    irb_cond_br(&cb, nonempty, bb_call, bb_none);

    irb_at(&cb, bb_call);
    IrValue *len_w = emit_word_bin(&cb, "sub_Word", hi, lo, word_ty);
    IrValue *nb = irb_field(&cb, needle_val, u8f.items[0]);
    IrValue *nw = irb_builtin(&cb, "zext_Int8_Word", NULL, word_ty, &nb, 1);
    IrValue *fref = irb_func_ref(&cb, memchr_fn);
    IrValue *hit_p = irb_inst(&cb, IR_APPLY_OP, (IrValue *[]){fref, ap, nw, len_w}, 4,
                              NULL, NULL, 0)->results[0];
    IrValue *hp = irb_builtin(&cb, "ptrtoint_Word", NULL, word_ty, &hit_p, 1);
    IrValue *found = emit_word_bin(&cb, "cmp_ne_Word", hp, emit_word_lit(&cb, 0), i1_ty);
    irb_cond_br(&cb, found, bb_some, bb_none);

    irb_at(&cb, bb_some);
    IrValue *diff_w = emit_word_bin(&cb, "sub_Word", hp, lo, word_ty);
    IrValue *diff64 = irb_builtin(&cb, "zextOrBitCast_Word_Int64", NULL, i64_ty, &diff_w, 1);
    IrValue *idx_v = irb_struct(&cb, int_ty, &diff64, 1);
    IrValue *some_v = irb_enum(&cb, ret_ty, some, idx_v);
    if (direct) irb_br(&cb, bb_join, &some_v, 1);
    else { irb_store(&cb, some_v, out_addr, IR_F_INIT); irb_br(&cb, bb_join, NULL, 0); }

    irb_at(&cb, bb_none);
    IrValue *none_v = irb_enum(&cb, ret_ty, none, NULL);
    if (direct) irb_br(&cb, bb_join, &none_v, 1);
    else { irb_store(&cb, none_v, out_addr, IR_F_INIT); irb_br(&cb, bb_join, NULL, 0); }

    for (uint32_t k = 0; k < call->operand_count; k++) call->operands[k]->uses--;
    ir_preds(f);
    return true;
}

static bool try_specialize_collection_count(IrModule *m, IrFunc *f, IrInst *call, Arena *arena) {
    if (!call || call->op != IR_APPLY_OP || call->result_count != 1 || call->operand_count != 2)
        return false;
    const IrValue *cv = call->operands[0];
    if (!cv || !cv->def || cv->def->op != IR_WITNESS_METHOD_OP || !cv->def->at.decl)
        return false;
    const IrInst *wm = cv->def;
    if (!sv_eq_cstr(wm->at.decl->name, "count")) return false;
    const Dcl *req_cnt = wm->at.decl;
    const Dcl *proto = req_cnt->parent;
    if (proto && proto->kind == DCL_VAR && sv_eq_cstr(proto->name, "count")) {
        req_cnt = proto;
        proto = proto->parent;
    }
    if (!proto || !proto->parent || !sv_eq_cstr(proto->parent->name, "Swift") ||
        !sv_eq_cstr(proto->name, "Collection"))
        return false;

    const Ty *self_ty = wm->at.ty;
    if (!is_concrete_ty(self_ty) || self_ty->kind != TY_NOMINAL || !self_ty->as.nominal.decl)
        return false;
    const Ty *int_ty = call->results[0]->ty;
    if (!is_swift_nominal(int_ty, "Int")) return false;
    if (is_value_scope_pinned(m, f, call->results[0])) return false;

    const Dcl *t_decl = self_ty->as.nominal.decl;
    const DclConf *conf = NULL;
    if (wm->at.conf_count && wm->at.confs && wm->at.confs[0] &&
        wm->at.confs[0]->kind == CONF_CONCRETE && wm->at.confs[0]->stated) {
        conf = wm->at.confs[0]->stated;
    } else if (!dcl_find_conformance(m->cx, t_decl, proto, &conf) || !conf) {
        return false;
    }
    if (conf->conditional || conf->sig) return false;

    /* First check if the type provides a concrete custom count implementation in module. */
    DclWitness w_cnt = {0};
    if (dcl_witness(m->cx, conf, req_cnt, &w_cnt) && w_cnt.decl && !w_cnt.is_default &&
        (!w_cnt.subs || !w_cnt.subs->sig || !w_cnt.subs->sig->param_count)) {
        IrFunc *cnt_fn = find_concrete_method_by_decl(m, w_cnt.decl, self_ty);
        if (cnt_fn && cnt_fn->sig->result_count == 1 && cnt_fn->sig->results[0].ty == int_ty) {
            IrValue *res_v = NULL;
            if (emit_call_or_inline_getter(m, f, call, cnt_fn, call->operands[1], arena, &res_v)) {
                replace_value_and_scopes(f, arena, call->results[0], res_v);
                ir_remove(call);
                return true;
            }
        }
    }

    /* Otherwise, if index(after:) is a pure +1 step on Swift.Int, compute count = end - start in O(1). */
    const Dcl *int_decl = ty_decl(int_ty);
    DclList ifields;
    if (!int_decl || !dcl_fields(m->cx, int_decl, &ifields) || ifields.count != 1) return false;
    const Ty *i64_ty = ty_of_member(m->cx, int_ty, ifields.items[0], NULL);
    if (!i64_ty || i64_ty->kind != TY_BUILTIN || !sv_eq_cstr(i64_ty->as.builtin, "Int64"))
        return false;

    DclList reqs;
    if (!dcl_members(m->cx, proto, &reqs)) return false;
    const Dcl *req_start = NULL, *req_end = NULL, *req_after = NULL;
    for (uint32_t k = 0; k < reqs.count; k++) {
        const Dcl *r = reqs.items[k];
        if (!r) continue;
        if (!req_start && sv_eq_cstr(r->name, "startIndex")) req_start = r;
        else if (!req_end && sv_eq_cstr(r->name, "endIndex")) req_end = r;
        else if (!req_after && sv_eq_cstr(r->name, "index") && r->kind == DCL_FUNC) {
            const DclParam *ps = NULL;
            uint32_t pc = 0;
            if (dcl_params(m->cx, r, &ps, &pc) && pc == 1 && ps[0].label.ptr &&
                sv_eq_cstr(ps[0].label, "after")) {
                req_after = r;
            }
        }
    }
    if (!req_start || !req_end || !req_after) return false;

    DclWitness w_s = {0}, w_e = {0}, w_a = {0};
    if (!dcl_witness(m->cx, conf, req_start, &w_s) || !w_s.decl || w_s.is_default ||
        (w_s.subs && w_s.subs->sig && w_s.subs->sig->param_count)) return false;
    if (!dcl_witness(m->cx, conf, req_end, &w_e) || !w_e.decl || w_e.is_default ||
        (w_e.subs && w_e.subs->sig && w_e.subs->sig->param_count)) return false;
    if (!dcl_witness(m->cx, conf, req_after, &w_a) || !w_a.decl || w_a.is_default ||
        (w_a.subs && w_a.subs->sig && w_a.subs->sig->param_count)) return false;

    IrFunc *fn_s = find_concrete_method_by_decl(m, w_s.decl, self_ty);
    IrFunc *fn_e = find_concrete_method_by_decl(m, w_e.decl, self_ty);
    IrFunc *fn_a = find_concrete_method_by_decl(m, w_a.decl, self_ty);
    if (!fn_s || !fn_e || !fn_a) return false;
    if (fn_s->sig->param_count != 1 || fn_s->sig->result_count != 1 ||
        fn_s->sig->results[0].ty != int_ty || ir_conv_is_addr(fn_s->sig->results[0].conv))
        return false;
    if (fn_e->sig->param_count != 1 || fn_e->sig->result_count != 1 ||
        fn_e->sig->results[0].ty != int_ty || ir_conv_is_addr(fn_e->sig->results[0].conv))
        return false;
    if (!is_int_step_plus_one(m->cx, fn_a, int_ty, ifields.items[0])) return false;

    /* Ensure the witness is only used by this apply before mutating. */
    IrValue *start_i = NULL, *end_i = NULL;
    if (!emit_call_or_inline_getter(m, f, call, fn_s, call->operands[1], arena, &start_i))
        return false;
    if (!emit_call_or_inline_getter(m, f, call, fn_e, call->operands[1], arena, &end_i))
        return false;
    IrValue *s64 = ir_insert_before(call, IR_STRUCT_EXTRACT_OP, &start_i, 1,
                                    &(IrAttrs){.decl = ifields.items[0]}, NULL, 0)->results[0];
    IrValue *e64 = ir_insert_before(call, IR_STRUCT_EXTRACT_OP, &end_i, 1,
                                    &(IrAttrs){.decl = ifields.items[0]}, NULL, 0)->results[0];
    IrValue *diff = ir_insert_before(call, IR_BUILTIN_OP, (IrValue *[]){e64, s64}, 2,
                                     &(IrAttrs){.text = sv_from_cstr("sub_Int64")},
                                     &i64_ty, 1)->results[0];
    IrValue *cnt_i = ir_insert_before(call, IR_STRUCT_OP, &diff, 1,
                                      &(IrAttrs){.ty = int_ty}, NULL, 0)->results[0];
    replace_value_and_scopes(f, arena, call->results[0], cnt_i);
    ir_remove(call);
    return true;
}

static bool try_drop_dead_stack_partial_apply(IrModule *m, IrFunc *f, Arena *arena) {
    (void)m;
    if (!f || !f->blocks.count) return false;
    bool any = false;
    bool progress = true;
    while (progress) {
        progress = false;
        for (uint32_t b = 0; b < f->blocks.count && !progress; b++) {
            IrBlock *bb = f->blocks.items[b];
            for (IrInst *pa = bb->first; pa; pa = pa->next) {
                if (pa->op != IR_PARTIAL_APPLY_OP || !(pa->at.flags & IR_F_ON_STACK) ||
                    pa->result_count != 1)
                    continue;
                /* Guaranteed captures of a nonescaping closure are
                 * borrowed, so dropping it consumes nothing. */
                bool own_ok = true;
                for (uint32_t k = 0; k < pa->operand_count; k++) {
                    IrOwn own = pa->operands[k]->own;
                    if (own != IR_NONE && own != IR_GUARANTEED) { own_ok = false; break; }
                }
                if (!own_ok || (pa->at.flags & IR_F_ISOLATED_ANY)) continue;
                IrValue *pv = pa->results[0];
                ONE_VEC(IrInst *) dead_uses = {0};
                bool dead = true;
                for (uint32_t ub = 0; ub < f->blocks.count && dead; ub++) {
                    for (IrInst *u = f->blocks.items[ub]->first; u; u = u->next) {
                        for (uint32_t k = 0; k < u->operand_count; k++) {
                            if (u->operands[k] != pv) continue;
                            if ((u->op == IR_DEALLOC_STACK_OP && k == 0) ||
                                u->op == IR_DEBUG_VALUE_OP) {
                                *ONE_PUSH(arena, &dead_uses) = u;
                            } else {
                                dead = false;
                                break;
                            }
                        }
                        if (!dead) break;
                    }
                }
                if (!dead) continue;
                for (uint32_t k = 0; k < dead_uses.count; k++) {
                    if (dead_uses.items[k]->block) ir_remove(dead_uses.items[k]);
                }
                ir_remove(pa);
                any = true;
                progress = true;
                break;
            }
        }
    }
    return any;
}

static bool is_readonly_ing_ptr(const IrFunc *f, const IrValue *ptr, uint32_t depth) {
    if (!ptr || depth > 4u) return false;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            for (uint32_t n = 0; n < i->operand_count; n++) {
                if (i->operands[n] != ptr) continue;
                if (i->op == IR_INDEX_RAW_POINTER_OP && n == 0 && i->result_count == 1) {
                    if (!is_readonly_ing_ptr(f, i->results[0], depth + 1u)) return false;
                } else if (i->op == IR_POINTER_TO_ADDRESS_OP && n == 0 && i->result_count == 1) {
                    const IrValue *a = i->results[0];
                    for (uint32_t b2 = 0; b2 < f->blocks.count; b2++) {
                        for (const IrInst *j = f->blocks.items[b2]->first; j; j = j->next) {
                            for (uint32_t m = 0; m < j->operand_count; m++) {
                                if (j->operands[m] != a) continue;
                                if (j->op != IR_LOAD_OP || m != 0 || !(j->at.flags & IR_F_TRIVIAL))
                                    return false;
                            }
                        }
                    }
                } else if (i->op == IR_DEBUG_VALUE_OP) {
                    continue;
                } else {
                    return false;
                }
            }
        }
    }
    return true;
}

static bool is_readonly_ing_param(OneCx *cx, const IrFunc *f, const IrValue *addr, uint32_t depth) {
    if (!f || !f->sig || !f->blocks.count || !addr || !addr->is_addr || addr->def || depth > 2u)
        return false;
    if (addr->block != f->blocks.items[0] || addr->index >= f->sig->param_count)
        return false;
    if (f->sig->params[addr->index].conv != IR_INDIRECT_IN_GUARANTEED)
        return false;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            for (uint32_t n = 0; n < i->operand_count; n++) {
                if (i->operands[n] != addr) continue;
                switch (i->op) {
                case IR_LOAD_OP:
                case IR_LOAD_BORROW_OP:
                case IR_COPY_ADDR_OP:
                    if (n != 0) return false;
                    break;
                case IR_BEGIN_ACCESS_OP:
                    if (i->at.flags & IR_F_MUTABLE) return false;
                    break;
                case IR_ADDRESS_TO_POINTER_OP:
                    if (n != 0 || i->result_count != 1 ||
                        !is_readonly_ing_ptr(f, i->results[0], 0))
                        return false;
                    break;
                case IR_UNCHECKED_BITCAST_OP:
                    if (n != 0 || i->result_count != 1 ||
                        !is_readonly_ing_ptr(f, i->results[0], 0))
                        return false;
                    break;
                case IR_PARTIAL_APPLY_OP: {
                    if (!(i->at.flags & IR_F_ON_STACK) || n == 0 || !i->operands[0]->def ||
                        i->operands[0]->def->op != IR_FUNCTION_REF_OP ||
                        !i->operands[0]->def->at.func)
                        return false;
                    const IrFunc *cf = i->operands[0]->def->at.func;
                    if (!cf || cf->is_declaration || !cf->sig || !cf->blocks.count) return false;
                    uint32_t ncaps = i->operand_count - 1u;
                    if (ncaps > cf->sig->param_count) return false;
                    uint32_t cap_idx = cf->sig->param_count - ncaps + (n - 1u);
                    if (cap_idx >= cf->blocks.items[0]->params.count) return false;
                    if (!is_readonly_ing_param(cx, cf, cf->blocks.items[0]->params.items[cap_idx],
                                               depth + 1u))
                        return false;
                    break;
                }
                case IR_BEGIN_APPLY_OP:
                    if (n != i->operand_count - 1u) return false;
                    if (i->operands[0]->def && i->operands[0]->def->op == IR_WITNESS_METHOD_OP) {
                        const Dcl *d = i->operands[0]->def->at.decl;
                        if (d && d->kind == DCL_ACCESSOR && cx &&
                            dcl_accessor(cx, d, DCL_MODIFY) == d)
                            return false;
                    }
                    break;
                case IR_STRUCT_ELEMENT_ADDR_OP:
                case IR_APPLY_OP:
                case IR_DEBUG_VALUE_OP:
                case IR_END_ACCESS_OP:
                    break;
                default:
                    return false;
                }
            }
        }
    }
    return true;
}

static bool try_specialize_arrayslice_subscript(IrModule *m, IrFunc *f, Arena *arena) {
    bool changed = false;
    const Ty *word_ty = ty_builtin(m->cx, "Word");
    const Ty *raw_ty = ty_builtin(m->cx, "RawPointer");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");

    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        for (IrInst *ba = bb->first; ba; ba = ba->next) {
            if (ba->op != IR_BEGIN_APPLY_OP || ba->result_count != 2 || ba->operand_count != 3)
                continue;
            const IrValue *cv = ba->operands[0];
            if (!cv || !cv->def || cv->def->op != IR_WITNESS_METHOD_OP || !cv->def->at.decl)
                continue;
            const IrInst *wm = cv->def;
            if (!sv_eq_cstr(wm->at.decl->name, "subscript")) continue;
            const Ty *elem_ty = NULL;
            if (!is_swift_array_slice(wm->at.ty, &elem_ty) ||
                !is_trivial_fixed_ty(m, elem_ty, NULL))
                continue;
            const TlInfo *info = tl_info(m->cx, elem_ty, NULL);
            if (!info || !info->fixed || info->stride == 0) continue;

            IrValue *idx_a = ba->operands[1];
            IrValue *sl_a = ba->operands[2];
            IrValue *yval = ba->results[0];
            IrValue *tok = ba->results[1];
            if (!idx_a->is_addr || !sl_a->is_addr || !yval->is_addr) continue;
            if (!is_swift_nominal(idx_a->ty, "Int") || yval->ty != elem_ty) continue;
            const Dcl *int_decl = ty_decl(idx_a->ty);
            DclList ifields;
            if (!int_decl || !dcl_fields(m->cx, int_decl, &ifields) || ifields.count != 1)
                continue;

            /* Require exactly one end_apply(tok) in same block with LIFO stack=0 and
             * read-only uses of yval. */
            IrInst *ea = NULL;
            uint32_t tok_uses = 0;
            bool ok = true;
            for (uint32_t ub = 0; ub < f->blocks.count && ok; ub++) {
                for (IrInst *u = f->blocks.items[ub]->first; u; u = u->next) {
                    for (uint32_t n = 0; n < u->operand_count; n++) {
                        if (u->operands[n] == tok) {
                            tok_uses++;
                            if (u->op == IR_END_APPLY_OP && u->block == bb && n == 0 && !ea)
                                ea = u;
                            else { ok = false; break; }
                        }
                        if (u->operands[n] == yval) {
                            if (u->op != IR_LOAD_OP && u->op != IR_LOAD_BORROW_OP &&
                                u->op != IR_COPY_ADDR_OP && u->op != IR_DEBUG_VALUE_OP) {
                                ok = false;
                                break;
                            }
                        }
                    }
                }
            }
            if (!ok || !ea || tok_uses != 1) continue;
            int depth = 0;
            bool seen_ea = false;
            for (const IrInst *p = ba->next; p; p = p->next) {
                if (p == ea) { seen_ea = true; break; }
                if (p->op == IR_ALLOC_STACK_OP ||
                    (p->op == IR_PARTIAL_APPLY_OP && (p->at.flags & IR_F_ON_STACK))) {
                    depth++;
                } else if (p->op == IR_DEALLOC_STACK_OP) {
                    if (--depth < 0) return false;
                } else if (p->op == IR_APPLY_OP || p->op == IR_BEGIN_APPLY_OP) {
                    /* Avoid interfering with nested calls; only fast-path simple spans. */
                    if (p->at.succ_count) return false;
                }
            }
            if (!seen_ea || depth != 0) continue;

            /* Also prevent re-splitting our own bb_slow block on later passes. */
            if ((!ba->prev || (ba->prev->op == IR_WITNESS_METHOD_OP && !ba->prev->prev)) &&
                ba->block->preds.count == 1) {
                const IrBlock *pr = ba->block->preds.items[0];
                if (pr->last && pr->last->op == IR_COND_BR_OP &&
                    pr->last->at.succ_count == 2 &&
                    pr->last->at.succs[1].block == ba->block) {
                    continue;
                }
            }
            /* Fast-path via conditional branch populating a local alloc_stack $T. */
            IrInst *slot = ir_insert_before(ba, IR_ALLOC_STACK_OP, NULL, 0,
                                            &(IrAttrs){.ty = elem_ty}, NULL, 0);
            if (!slot || slot->result_count != 1) continue;
            IrValue *slot_v = slot->results[0];
            replace_value_and_scopes(f, arena, yval, slot_v);

            /* If the slice is a read-only @in_guaranteed parameter, hoist its
             * 4-word header decode and native check to the entry block. */
            IrValue *h_base_rp = NULL, *h_start_w = NULL, *h_end_w = NULL, *h_is_nat = NULL;
            if (bb != f->blocks.items[0] && f->blocks.items[0]->last &&
                is_readonly_ing_param(m->cx, f, sl_a, 0)) {
                IrBlock *ent = f->blocks.items[0];
                IrInst *ent_end = ent->last;
                IrB hb = {.m = m, .f = f, .block = ent, .loc = ba->loc, .scope = ba->scope};
                IrInst *saved_last = ent->last;
                /* Emit header loads before ent_end by splitting via ir_insert_before is verbose;
                 * emit into a temporary detached sequence is unnecessary — instead unlink ent_end. */
                if (saved_last->prev) saved_last->prev->next = NULL;
                else ent->first = NULL;
                ent->last = saved_last->prev;
                saved_last->prev = saved_last->next = NULL;
                saved_last->block = NULL;

                IrValue *hw_own = emit_load_word_at_off(&hb, sl_a, SPEC_SLICE_OWNER_OFFSET);
                IrValue *hw_base = emit_load_word_at_off(&hb, sl_a, SPEC_SLICE_BASE_OFFSET);
                h_start_w = emit_load_word_at_off(&hb, sl_a, SPEC_SLICE_START_OFFSET);
                IrValue *hw_ebits = emit_load_word_at_off(&hb, sl_a, SPEC_SLICE_END_OFFSET);
                h_end_w = emit_word_bin(&hb, "lshr_Word", hw_ebits, emit_word_lit(&hb, 1), word_ty);
                IrValue *hw_nn = emit_is_nonnative_check(&hb, hw_own);
                IrValue *hw_one1 = irb_inst(&hb, IR_INTEGER_LITERAL_OP, NULL, 0,
                                            &(IrAttrs){.ty = i1_ty, .text = sv_from_cstr("1")},
                                            NULL, 0)->results[0];
                h_is_nat = emit_word_bin(&hb, "xor_Int1", hw_nn, hw_one1, i1_ty);
                h_base_rp = irb_inst(&hb, IR_BUILTIN_OP, &hw_base, 1,
                                     &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")},
                                     &raw_ty, 1)->results[0];

                saved_last->block = ent;
                saved_last->prev = ent->last;
                saved_last->next = NULL;
                if (ent->last) ent->last->next = saved_last;
                else ent->first = saved_last;
                ent->last = saved_last;
                (void)ent_end;
            }

            IrBlock *entry_bb = ba->block;
            IrB cb = {.m = m, .f = f, .block = entry_bb, .loc = ba->loc, .scope = ba->scope};
            IrBlock *bb_fast = irb_block(&cb);
            IrBlock *bb_slow = irb_block(&cb);
            IrBlock *bb_cont = irb_block(&cb);
            split_block_after(f, ba, bb_cont);

            irb_at(&cb, entry_bb);
            IrValue *base_rp = h_base_rp;
            IrValue *start_w = h_start_w;
            IrValue *end_w = h_end_w;
            IrValue *is_nat = h_is_nat;
            if (!base_rp) {
                IrValue *owner_w = emit_load_word_at_off(&cb, sl_a, SPEC_SLICE_OWNER_OFFSET);
                IrValue *base_w = emit_load_word_at_off(&cb, sl_a, SPEC_SLICE_BASE_OFFSET);
                start_w = emit_load_word_at_off(&cb, sl_a, SPEC_SLICE_START_OFFSET);
                IrValue *end_bits = emit_load_word_at_off(&cb, sl_a, SPEC_SLICE_END_OFFSET);
                end_w = emit_word_bin(&cb, "lshr_Word", end_bits, emit_word_lit(&cb, 1), word_ty);
                IrValue *nonnative = emit_is_nonnative_check(&cb, owner_w);
                is_nat = emit_word_bin(&cb, "xor_Int1", nonnative,
                                       irb_inst(&cb, IR_INTEGER_LITERAL_OP, NULL, 0,
                                                &(IrAttrs){.ty = i1_ty, .text = sv_from_cstr("1")},
                                                NULL, 0)->results[0],
                                       i1_ty);
                base_rp = irb_inst(&cb, IR_BUILTIN_OP, &base_w, 1,
                                   &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")},
                                   &raw_ty, 1)->results[0];
            }
            IrValue *idx_i = irb_inst(&cb, IR_LOAD_OP, &idx_a, 1,
                                      &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
            IrValue *idx_64 = irb_inst(&cb, IR_STRUCT_EXTRACT_OP, &idx_i, 1,
                                       &(IrAttrs){.decl = ifields.items[0]}, NULL, 0)->results[0];
            IrValue *idx_w = irb_inst(&cb, IR_BUILTIN_OP, &idx_64, 1,
                                      &(IrAttrs){.text = sv_from_cstr("zextOrBitCast_Int64_Word")},
                                      &word_ty, 1)->results[0];
            IrValue *ge_start = emit_word_bin(&cb, "cmp_sge_Word", idx_w, start_w, i1_ty);
            IrValue *lt_end = emit_word_bin(&cb, "cmp_slt_Word", idx_w, end_w, i1_ty);
            IrValue *in_b = emit_word_bin(&cb, "and_Int1", ge_start, lt_end, i1_ty);
            IrValue *fast_ok = emit_word_bin(&cb, "and_Int1", in_b, is_nat, i1_ty);
            irb_cond_br(&cb, fast_ok, bb_fast, bb_slow);

            irb_at(&cb, bb_fast);
            IrValue *el_off = emit_word_bin(&cb, "mul_Word", idx_w,
                                            emit_word_lit(&cb, (uint64_t)info->stride), word_ty);
            IrValue *el_rp = irb_inst(&cb, IR_INDEX_RAW_POINTER_OP,
                                      (IrValue *[]){base_rp, el_off}, 2, NULL, NULL, 0)->results[0];
            IrValue *el_a = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &el_rp, 1,
                                     &(IrAttrs){.ty = elem_ty}, NULL, 0)->results[0];
            IrValue *el_v = irb_inst(&cb, IR_LOAD_OP, &el_a, 1,
                                     &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
            irb_inst(&cb, IR_STORE_OP, (IrValue *[]){el_v, slot_v}, 2,
                     &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
            irb_br(&cb, bb_cont, NULL, 0);

            irb_at(&cb, bb_slow);
            IrValue *slow_callee = ba->operands[0];
            if (slow_callee->def && slow_callee->def->op == IR_WITNESS_METHOD_OP &&
                slow_callee->def->operand_count == 0 && slow_callee->uses == 1) {
                IrInst *wm_d = slow_callee->def;
                IrInst *wm_c = irb_inst(&cb, wm_d->op, NULL, 0, &wm_d->at, NULL, 0);
                if (wm_c && wm_c->result_count == 1) slow_callee = wm_c->results[0];
            }
            IrValue *sba_ops[3] = {slow_callee, ba->operands[1], ba->operands[2]};
            IrInst *sba = irb_inst(&cb, IR_BEGIN_APPLY_OP, sba_ops, ba->operand_count,
                                   &ba->at, NULL, 0);
            if (!sba || sba->result_count != 2) { f->refused = true; return false; }
            IrValue *sy = sba->results[0], *stok = sba->results[1];
            IrValue *sv = irb_inst(&cb, IR_LOAD_OP, &sy, 1,
                                   &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
            irb_inst(&cb, IR_STORE_OP, (IrValue *[]){sv, slot_v}, 2,
                     &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
            irb_inst(&cb, IR_END_APPLY_OP, &stok, 1, NULL, NULL, 0);
            irb_br(&cb, bb_cont, NULL, 0);

            for (uint32_t n = 0; n < ba->operand_count; n++) ba->operands[n]->uses--;
            ir_insert_before(ea, IR_DEALLOC_STACK_OP, &slot_v, 1, NULL, NULL, 0);
            ir_remove(ea);
            ir_preds(f);
            changed = true;
            break; /* restart scan after CFG split */
        }
    }
    return changed;
}

/* ---- Part D5: Concrete Array<T> Sequence.makeIterator/next fast path ---- */

static bool is_indexing_iter_next_callee(const IrInst *def) {
    if (!def) return false;
    if (def->op == IR_WITNESS_METHOD_OP)
        return def->at.decl && sv_eq_cstr(def->at.decl->name, "next");
    if (def->op == IR_FUNCTION_REF_OP && def->at.func) {
        const Dcl *d = def->at.func->decl;
        if (d && sv_eq_cstr(d->name, "next") && d->parent &&
            sv_eq_cstr(d->parent->name, "IndexingIterator"))
            return true;
        if (def->at.func->symbol &&
            strcmp(def->at.func->symbol, "$ss16IndexingIteratorV4next7ElementQzSgyF") == 0)
            return true;
    }
    return false;
}

static bool is_array_iter_src_immutable(IrFunc *f, const IrBlock *entry, const IrValue *arr_src,
                                        const IrInst *cp_inst, const IrInst *mk_call,
                                        const IrInst *nx_call, Arena *arena) {
    if (!arr_src || !arr_src->is_addr) return false;
    if (!arr_src->def && arr_src->block == entry) return true;
    if (!arr_src->def || arr_src->def->op != IR_ALLOC_STACK_OP) return false;
    if (cp_inst->at.flags & IR_F_TAKE) return false;

    /* For a local alloc_stack (e.g. a temporary Array returned by subscript),
     * verify it is never mutated after cp_inst and never destroyed on any path
     * that can still reach nx_call. */
    uint32_t bc = f->block_count ? f->block_count : 1;
    bool *can_reach_nx = ONE_NEW_N(arena, bool, bc);
    IrBlock **wl = ONE_NEW_N(arena, IrBlock *, bc);
    uint32_t head = 0, tail = 0;
    if (nx_call->block && nx_call->block->id < bc) {
        can_reach_nx[nx_call->block->id] = true;
        wl[tail++] = nx_call->block;
    }
    while (head < tail) {
        IrBlock *cur = wl[head++];
        if (cur == mk_call->block) continue;
        for (uint32_t p = 0; p < cur->preds.count; p++) {
            IrBlock *pr = cur->preds.items[p];
            if (pr && pr->id < bc && !can_reach_nx[pr->id]) {
                can_reach_nx[pr->id] = true;
                wl[tail++] = pr;
            }
        }
    }

    for (uint32_t ub = 0; ub < f->blocks.count; ub++) {
        IrBlock *ubb = f->blocks.items[ub];
        for (const IrInst *u = ubb->first; u; u = u->next) {
            bool uses = false;
            for (uint32_t n = 0; n < u->operand_count; n++) {
                if (u->operands[n] == arr_src) { uses = true; break; }
            }
            if (!uses || u == cp_inst || u->op == IR_DEBUG_VALUE_OP) continue;
            if (u->op == IR_DESTROY_ADDR_OP || u->op == IR_DEALLOC_STACK_OP) {
                if (ubb == mk_call->block) {
                    /* Must appear strictly before cp_inst? No, destroy can't precede use. */
                    return false;
                }
                if (ubb->id < bc && can_reach_nx[ubb->id]) {
                    if (ubb == nx_call->block) {
                        bool after_nx = false;
                        for (const IrInst *s = nx_call->next; s; s = s->next) {
                            if (s == u) { after_nx = true; break; }
                        }
                        if (!after_nx) return false;
                    } else {
                        return false;
                    }
                }
                continue;
            }
            /* Any other use must appear strictly before cp_inst in cp_inst->block
             * (or in a block strictly before mk_call->block, not reachable from nx_call). */
            if (ubb == cp_inst->block) {
                bool before_cp = false;
                for (const IrInst *s = u->next; s; s = s->next) {
                    if (s == cp_inst) { before_cp = true; break; }
                }
                if (!before_cp) return false;
            } else if (ubb->id < bc && can_reach_nx[ubb->id]) {
                return false;
            }
        }
    }
    return true;
}

static bool is_nested_get_outer_immutable(const IrFunc *f, const IrValue *outer_v) {
    if (!outer_v || outer_v->is_addr ||
        outer_v->own == IR_UNOWNED || outer_v->own == IR_OWNED)
        return false;
    const IrValue *cur = outer_v;
    for (uint32_t d = 0; d < 6u && cur && cur->def; d++) {
        if (cur->def->op == IR_COPY_VALUE_OP || cur->def->op == IR_MOVE_VALUE_OP ||
            cur->def->op == IR_BEGIN_BORROW_OP) {
            if (cur->def->operand_count != 1) return false;
            cur = cur->def->operands[0];
            continue;
        }
        break;
    }
    if (!cur) return false;
    if (!cur->def && f->blocks.count && cur->block == f->blocks.items[0] && !cur->is_addr)
        return true;
    if ((cur->def && (cur->def->op == IR_LOAD_OP || cur->def->op == IR_LOAD_BORROW_OP)) &&
        cur->def->operand_count == 1) {
        const IrValue *a = cur->def->operands[0];
        while (a && a->def && a->def->op == IR_BEGIN_ACCESS_OP &&
               a->def->at.number == IR_ACCESS_READ && a->def->operand_count == 1)
            a = a->def->operands[0];
        if (a && a->is_addr && !a->def && f->blocks.count && a->block == f->blocks.items[0])
            return true;
    }
    return false;
}

static bool is_harmless_between_init_and_mk(const IrInst *i) {
    switch (i->op) {
    case IR_WITNESS_METHOD_OP:
    case IR_FUNCTION_REF_OP:
    case IR_METATYPE_OP:
    case IR_DEBUG_VALUE_OP:
    case IR_FIX_LIFETIME_OP:
    case IR_END_ACCESS_OP:
    case IR_END_BORROW_OP:
        return true;
    default:
        return false;
    }
}

static bool is_nested_array_get_call(const IrInst *u) {
    return u && u->op == IR_APPLY_OP && u->result_count == 0 && u->operand_count == 4 &&
           ir_own_operands(u) == u->operand_count &&
           u->operands[0] && u->operands[0]->def &&
           u->operands[0]->def->op == IR_FUNCTION_REF_OP &&
           u->operands[0]->def->at.func &&
           u->operands[0]->def->at.func->symbol &&
           strcmp(u->operands[0]->def->at.func->symbol, "$sSayxSicig") == 0;
}

static bool match_store_from_nested_get(const IrFunc *f, const IrInst *store_inst,
                                        const IrBlock *mk_block,
                                        IrInst **get_out, IrInst **load_out,
                                        IrValue **idx_out, IrValue **outer_out) {
    if (!store_inst || store_inst->op != IR_STORE_OP || store_inst->operand_count != 2 ||
        (store_inst->at.flags & IR_F_ASSIGN) || store_inst->block != mk_block)
        return false;
    const IrValue *sv = store_inst->operands[0];
    if (!sv || !sv->def || sv->def->op != IR_LOAD_OP || sv->def->operand_count != 1 ||
        sv->def->result_count != 1 || sv->uses != 1 || sv->def->block != mk_block)
        return false;
    IrInst *ld = sv->def;
    const IrValue *tmp = ld->operands[0];
    if (!tmp || !tmp->is_addr || !tmp->def || tmp->def->op != IR_ALLOC_STACK_OP)
        return false;
    IrInst *get_call = NULL;
    uint32_t seen = 0;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            for (uint32_t n = 0; n < i->operand_count; n++) {
                if (i->operands[n] != tmp) continue;
                seen++;
                if (i == ld && n == 0) continue;
                if (i->op == IR_DEALLOC_STACK_OP && n == 0) continue;
                if (is_nested_array_get_call(i) && n == 1 && i->block == mk_block && !get_call) {
                    get_call = i;
                    continue;
                }
                return false;
            }
        }
    }
    if (!get_call || seen != tmp->uses) return false;
    /* Ensure get_call -> ld -> store_inst are in the same block with only harmless ops between. */
    bool saw_ld = false, ok = false;
    for (const IrInst *g = get_call->next; g; g = g->next) {
        if (g == ld) { saw_ld = true; continue; }
        if (g == store_inst) { ok = saw_ld; break; }
        if (!is_harmless_between_init_and_mk(g)) return false;
    }
    if (!ok) return false;
    if (get_out) *get_out = get_call;
    if (load_out) *load_out = ld;
    if (idx_out) *idx_out = get_call->operands[2];
    if (outer_out) *outer_out = get_call->operands[3];
    return true;
}

/* A read-only method can borrow a native element from the retained snapshot.
 * The ordinary iterator still delivers an owned optional. Share the method
 * and its continuation, destroying only the value delivered by that path. */
static bool borrow_iterator_element(IrB *b, IrBlock *cont, IrValue *opt, const Dcl *some,
                                    IrValue *element, IrValue *native) {
    IrInst *sw = cont->first;
    if (!sw || sw->op != IR_SWITCH_ENUM_ADDR_OP || sw->operand_count != 1 ||
        sw->operands[0] != opt || !opt->def || opt->def->op != IR_ALLOC_STACK_OP ||
        opt->uses != 6 || sw->at.case_count != 2 || sw->at.cases[0].decl != some) return false;
    IrBlock *yes = sw->at.succs[0].block;
    IrInst *no = sw->at.succs[1].block->first;
    if (yes->preds.count != 1 || yes->params.count || !no || no->op != IR_DESTROY_ADDR_OP ||
        no->operands[0] != opt || !no->next || no->next->op != IR_DEALLOC_STACK_OP ||
        no->next->operands[0] != opt) return false;
    IrInst *take = yes->first;
    if (!take || take->op != IR_TAKE_ENUM_DATA_ADDR_OP || take->operands[0] != opt ||
        take->at.decl != some || take->results[0]->uses != 2) return false;
    IrValue *payload = take->results[0];
    IrInst *open = take->next;
    while (open && open->op == IR_METATYPE_OP) open = open->next;
    if (!open || open->op != IR_OPEN_EXISTENTIAL_ADDR_OP || (open->at.flags & IR_F_MUTABLE) ||
        open->operands[0] != payload || open->results[0]->uses != 1) return false;
    IrInst *wm = open->next;
    if (!wm || wm->op != IR_WITNESS_METHOD_OP || wm->at.ty != open->at.ty) return false;
    IrInst *call = wm->next;
    const IrSig *sig = wm->at.sig;
    if (!call || call->op != IR_APPLY_OP || call->operand_count != 2 || call->at.sig ||
        call->operands[0] != wm->results[0] || call->operands[1] != open->results[0] ||
        !sig || sig->async || sig->error || sig->coro != IR_CORO_NONE || sig->param_count != 1 ||
        sig->params[0].conv != IR_INDIRECT_IN_GUARANTEED || sig->result_count != 1 ||
        sig->results[0].conv != IR_OUT_TRIVIAL) return false;
    IrInst *drop = call->next;
    while (drop && !(drop->op == IR_DESTROY_ADDR_OP && drop->operands[0] == payload))
        drop = drop->next;
    if (!drop || !drop->next || drop->next->op != IR_DEALLOC_STACK_OP ||
        drop->next->operands[0] != opt) return false;

    IrBlock *body = irb_block(b), *cleanup = irb_block(b), *end = irb_block(b);
    /* The two storage owners differ. Both the snapshot and the optional
     * stack slot stay alive across the shared read. Merge their pointers. */
    IrValue *raw = irb_param(b, body, element->ty, false, IR_NONE);
    split_block_after(b->f, drop, end);
    body->first = take->next;
    body->last = yes->last;
    body->first->prev = NULL;
    ir_opt_set_tail_block(body->first, body);
    yes->last = take;
    take->next = NULL;
    IrValue *arg = ir_insert_before(open, IR_POINTER_TO_ADDRESS_OP, &raw, 1,
                                    &(IrAttrs){.ty = payload->ty}, NULL, 0)->results[0];
    open->operands[0] = arg;
    arg->uses++;
    payload->uses -= 2;
    irb_br(b, body, &element, 1);
    irb_at(b, yes);
    IrValue *ptr = irb_inst(b, IR_ADDRESS_TO_POINTER_OP, &payload, 1, NULL, NULL, 0)->results[0];
    irb_br(b, body, &ptr, 1);
    irb_at(b, body);
    irb_cond_br(b, native, end, cleanup);
    irb_at(b, cleanup);
    irb_destroy_addr(b, arg);
    irb_br(b, end, NULL, 0);
    return true;
}

static bool try_specialize_array_iter(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m || !f || !f->blocks.count) return false;
    const Ty *word_ty = ty_builtin(m->cx, "Word");
    const Ty *raw_ty = ty_builtin(m->cx, "RawPointer");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    const Dcl *some_case = NULL, *none_case = NULL;
    if (!get_optional_cases(m, &some_case, &none_case)) return false;

    bool any = false;
    for (uint32_t round = 0; round < 8u; round++) {
        bool did_one = false;
        IrBlock *entry = f->blocks.items[0];
        for (uint32_t b = 0; b < f->blocks.count && !did_one; b++) {
            IrBlock *bb = f->blocks.items[b];
            for (IrInst *it_alloc = bb->first; it_alloc; it_alloc = it_alloc->next) {
            if (it_alloc->op != IR_ALLOC_STACK_OP || it_alloc->result_count != 1) continue;
            IrValue *it_v = it_alloc->results[0];
            const Ty *it_ty = it_v->ty;
            if (!is_swift_nominal(it_ty, "IndexingIterator") || it_ty->as.nominal.arg_count != 1)
                continue;
            const Ty *arr_ty = it_ty->as.nominal.args[0];
            const Ty *elem_ty = NULL;
            if (!is_swift_array(arr_ty, &elem_ty) || !is_concrete_ty(elem_ty)) continue;
            const TlInfo *info = tl_info(m->cx, elem_ty, NULL);
            if (!info || !info->fixed || !info->is.known || !info->stride || info->align > 16) continue;
            bool indirect = info->is.address_only;
            bool needs_owner = indirect || !info->is.trivial;
            if (needs_owner && (!info->is.copyable || info->raw_layout)) continue;
            if (!indirect && !info->is.trivial &&
                (!ty_is(elem_ty, TY_NOMINAL) || ty_decl(elem_ty)->kind != DCL_STRUCT)) continue;

            IrInst *mk_call = NULL, *nx_call = NULL;
            ONE_VEC(IrInst *) destroys = {0};
            ONE_VEC(IrInst *) deallocs = {0};
            bool ok = true;
            for (uint32_t ub = 0; ub < f->blocks.count && ok; ub++) {
                for (IrInst *u = f->blocks.items[ub]->first; u; u = u->next) {
                    for (uint32_t n = 0; n < u->operand_count; n++) {
                        if (u->operands[n] != it_v) continue;
                        if (u->op == IR_APPLY_OP && u->operand_count == 3 && n == 1 &&
                            u->operands[0]->def && u->operands[0]->def->op == IR_WITNESS_METHOD_OP &&
                            u->operands[0]->def->at.decl &&
                            sv_eq_cstr(u->operands[0]->def->at.decl->name, "makeIterator")) {
                            if (mk_call) { ok = false; break; }
                            mk_call = u;
                        } else if (u->op == IR_APPLY_OP && u->operand_count == 3 && n == 2 &&
                                   u->operands[0]->def &&
                                   is_indexing_iter_next_callee(u->operands[0]->def)) {
                            if (nx_call) { ok = false; break; }
                            nx_call = u;
                        } else if (u->op == IR_DESTROY_ADDR_OP && n == 0) {
                            *ONE_PUSH(arena, &destroys) = u;
                        } else if (u->op == IR_DEALLOC_STACK_OP && n == 0) {
                            *ONE_PUSH(arena, &deallocs) = u;
                        } else {
                            ok = false;
                            break;
                        }
                    }
                }
            }
            if (!ok || !mk_call || !nx_call || !destroys.count || !deallocs.count) continue;
            if (mk_call->result_count != 0 || nx_call->result_count != 0) continue;
            if (it_alloc->block != mk_call->block) continue;

            IrValue *arr_copy = mk_call->operands[2];
            IrValue *opt_out = nx_call->operands[1];
            const Ty *wrapped_ty = NULL;
            if (!arr_copy->is_addr || arr_copy->ty != arr_ty || !arr_copy->def ||
                arr_copy->def->op != IR_ALLOC_STACK_OP)
                continue;
            if (!opt_out->is_addr || !is_swift_optional(opt_out->ty, &wrapped_ty) ||
                wrapped_ty != elem_ty)
                continue;

            /* Match either:
             *  (a) copy_addr %arr_src to [init] %arr_copy  (where arr_src is immutable)
             *  (b) store [init] %arr_val to %arr_copy      (when makeIterator consumes %arr_copy)
             *  (c) apply $sSayxSicig(%arr_copy, %idx, %outer_arr) or
             *      apply $sSayxSicig(%tmp, %idx, %outer_arr); load %tmp; store to %arr_copy */
            IrInst *cp_inst = NULL;
            IrInst *ng_load_inst = NULL;
            IrInst *ng_store_inst = NULL;
            IrValue *arr_src = NULL;
            bool is_store_init = false;
            bool is_nested_get = false;
            IrValue *outer_arr = NULL;
            IrValue *outer_idx = NULL;
            ONE_VEC(IrInst *) arr_copy_destroys = {0};
            bool cp_ok = true;
            for (uint32_t ub = 0; ub < f->blocks.count && cp_ok; ub++) {
                for (IrInst *u = f->blocks.items[ub]->first; u; u = u->next) {
                    for (uint32_t n = 0; n < u->operand_count; n++) {
                        if (u->operands[n] != arr_copy) continue;
                        IrInst *ng_call = NULL, *ng_ld = NULL;
                        IrValue *ng_idx = NULL, *ng_outer = NULL;
                        if (u->op == IR_COPY_ADDR_OP && n == 1 && (u->at.flags & IR_F_INIT) &&
                            u->block == mk_call->block && !cp_inst) {
                            cp_inst = u;
                            arr_src = u->operands[0];
                        } else if (u->op == IR_STORE_OP && n == 1 && !cp_inst &&
                                   match_store_from_nested_get(f, u, mk_call->block,
                                                               &ng_call, &ng_ld,
                                                               &ng_idx, &ng_outer) &&
                                   is_nested_get_outer_immutable(f, ng_outer) &&
                                   can_extract_array_raw_bits(m, ng_outer->ty) &&
                                   is_swift_nominal(ng_idx->ty, "Int")) {
                            cp_inst = ng_call;
                            ng_load_inst = ng_ld;
                            ng_store_inst = u;
                            arr_src = arr_copy;
                            is_nested_get = true;
                            outer_idx = ng_idx;
                            outer_arr = ng_outer;
                        } else if (u->op == IR_STORE_OP && n == 1 && !(u->at.flags & IR_F_ASSIGN) &&
                                   u->block == mk_call->block && !cp_inst &&
                                   u->operands[0]->own == IR_OWNED) {
                            cp_inst = u;
                            arr_src = arr_copy;
                            is_store_init = true;
                        } else if (is_nested_array_get_call(u) && n == 1 &&
                                   u->block == mk_call->block && !cp_inst &&
                                   is_nested_get_outer_immutable(f, u->operands[3]) &&
                                   can_extract_array_raw_bits(m, u->operands[3]->ty) &&
                                   is_swift_nominal(u->operands[2]->ty, "Int")) {
                            cp_inst = u;
                            arr_src = arr_copy;
                            is_nested_get = true;
                            outer_idx = u->operands[2];
                            outer_arr = u->operands[3];
                        } else if (u->op == IR_DESTROY_ADDR_OP && n == 0 && !is_store_init) {
                            *ONE_PUSH(arena, &arr_copy_destroys) = u;
                        } else if ((u == mk_call && n == 2) ||
                                   (u->op == IR_DEALLOC_STACK_OP && n == 0)) {
                            continue;
                        } else {
                            cp_ok = false;
                            break;
                        }
                    }
                }
            }
            if (!cp_ok || !cp_inst || !arr_src || !arr_src->is_addr || arr_src->ty != arr_ty)
                continue;
            /* Keep the consumed snapshot live across element copies. */
            if (needs_owner && !is_store_init) continue;
            if (!is_nested_get && arr_copy_destroys.count != 0) continue;
            if (is_nested_get) {
                const Dcl *int_decl = ty_decl(outer_idx->ty);
                DclList ifields;
                if (!int_decl || !dcl_fields(m->cx, int_decl, &ifields) || ifields.count != 1)
                    continue;
                /* Allow only harmless setup ops between nested get and makeIterator. */
                bool gap_ok = false;
                for (const IrInst *g = cp_inst->next; g; g = g->next) {
                    if (g == mk_call) { gap_ok = true; break; }
                    if (g == ng_load_inst || g == ng_store_inst) continue;
                    if (!is_harmless_between_init_and_mk(g)) break;
                }
                if (!gap_ok) continue;
            } else {
                /* Ensure init is immediately before mk_call (no conflicting instructions). */
                if (cp_inst->next != mk_call) continue;
            }
            bool src_is_param = (!arr_src->def && arr_src->block == entry);
            if (!src_is_param && !is_store_init && !is_nested_get) {
                if (!arr_src->def || arr_src->def->op != IR_ALLOC_STACK_OP) continue;
                bool src_ro = true;
                uint32_t init_count = 0;
                IrBlock *init_bb = NULL;
                for (uint32_t ub = 0; ub < f->blocks.count && src_ro; ub++) {
                    for (IrInst *u = f->blocks.items[ub]->first; u; u = u->next) {
                        for (uint32_t n = 0; n < u->operand_count; n++) {
                            if (u->operands[n] != arr_src) continue;
                            if (u->op == IR_STORE_OP && n == 1 && !(u->at.flags & IR_F_ASSIGN)) {
                                if (++init_count > 1) { src_ro = false; break; }
                                init_bb = u->block;
                            } else if (u->op == IR_COPY_ADDR_OP && n == 0) {
                                continue;
                            } else if (u->op == IR_LOAD_OP && n == 0 &&
                                       !(u->at.flags & IR_F_TAKE)) {
                                continue;
                            } else if (u->op == IR_DESTROY_ADDR_OP || u->op == IR_DEALLOC_STACK_OP ||
                                       u->op == IR_DEBUG_VALUE_OP) {
                                continue;
                            } else if (u->op == IR_APPLY_OP && u->operands[0]->def &&
                                       u->operands[0]->def->op == IR_FUNCTION_REF_OP &&
                                       u->operands[0]->def->at.func &&
                                       u->operands[0]->def->at.func->symbol &&
                                       strcmp(u->operands[0]->def->at.func->symbol,
                                              "$sSa5countSivg") == 0) {
                                continue;
                            } else {
                                src_ro = false;
                                break;
                            }
                        }
                    }
                }
                if (!src_ro || init_count != 1 || !init_bb) continue;
                IrDom *dom0 = ir_dom(f, arena);
                if (!dom0 || !ir_dominates(dom0, init_bb, mk_call->block)) continue;
            }
            ir_preds(f);
            if (!is_store_init && !is_nested_get &&
                !is_array_iter_src_immutable(f, entry, arr_src, cp_inst, mk_call, nx_call, arena))
                continue;
            /* Ensure mk_call block dominates nx_call and all destroys. */
            IrDom *dom = ir_dom(f, arena);
            if (!dom || !ir_dominates(dom, mk_call->block, nx_call->block)) continue;
            bool d_ok = true;
            for (uint32_t k = 0; k < destroys.count; k++) {
                if (!ir_dominates(dom, mk_call->block, destroys.items[k]->block)) {
                    d_ok = false;
                    break;
                }
            }
            for (uint32_t k = 0; k < arr_copy_destroys.count && d_ok; k++) {
                if (!ir_dominates(dom, mk_call->block, arr_copy_destroys.items[k]->block)) {
                    d_ok = false;
                    break;
                }
            }
            if (!d_ok) continue;

            /* Ensure no other alloc/dealloc crosses it_alloc -> deallocs cleanly:
             * place 4 trivial slots right after it_alloc, pop right before each dealloc_stack. */
            IrInst *after_it = it_alloc->next;
            if (!after_it) continue;
            IrValue *s_fast = ir_insert_before(after_it, IR_ALLOC_STACK_OP, NULL, 0,
                                               &(IrAttrs){.ty = i1_ty}, NULL, 0)->results[0];
            IrValue *s_idx = ir_insert_before(after_it, IR_ALLOC_STACK_OP, NULL, 0,
                                              &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
            IrValue *s_cnt = ir_insert_before(after_it, IR_ALLOC_STACK_OP, NULL, 0,
                                              &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
            IrValue *s_base = ir_insert_before(after_it, IR_ALLOC_STACK_OP, NULL, 0,
                                               &(IrAttrs){.ty = raw_ty}, NULL, 0)->results[0];
            IrValue *s_keep = is_store_init
                ? ir_insert_before(after_it, IR_ALLOC_STACK_OP, NULL, 0,
                                   &(IrAttrs){.ty = arr_ty}, NULL, 0)->results[0]
                : NULL;
            for (uint32_t k = 0; k < deallocs.count; k++) {
                IrInst *da = deallocs.items[k];
                if (s_keep) ir_insert_before(da, IR_DEALLOC_STACK_OP, &s_keep, 1, NULL, NULL, 0);
                ir_insert_before(da, IR_DEALLOC_STACK_OP, &s_base, 1, NULL, NULL, 0);
                ir_insert_before(da, IR_DEALLOC_STACK_OP, &s_cnt, 1, NULL, NULL, 0);
                ir_insert_before(da, IR_DEALLOC_STACK_OP, &s_idx, 1, NULL, NULL, 0);
                ir_insert_before(da, IR_DEALLOC_STACK_OP, &s_fast, 1, NULL, NULL, 0);
            }

            /* Rewrite makeIterator (plus cp_inst). */
            {
                IrBlock *m_bb = mk_call->block;
                IrB cb = {.m = m, .f = f, .block = m_bb, .loc = mk_call->loc, .scope = mk_call->scope};
                IrBlock *m_inner = is_nested_get ? irb_block(&cb) : NULL;
                IrBlock *m_fast = irb_block(&cb);
                IrBlock *m_slow = irb_block(&cb);
                IrBlock *m_cont = irb_block(&cb);
                split_block_after(f, mk_call, m_cont);
                /* For copy_addr init and nested_get, detach cp_inst so it only runs on m_slow.
                 * For store init, keep cp_inst in m_bb so m_fast can inspect & take arr_copy. */
                ONE_VEC(IrInst *) gap_insts = {0};
                if (is_nested_get) {
                    /* Detach cp_inst (plus optional ng_load_inst / ng_store_inst) to move to m_slow. */
                    IrInst *detach[3] = {cp_inst, ng_load_inst, ng_store_inst};
                    for (int dk = 0; dk < 3; dk++) {
                        IrInst *di = detach[dk];
                        if (!di) continue;
                        IrInst *dp = di->prev;
                        IrInst *dn = di->next;
                        if (dp) dp->next = dn;
                        else m_bb->first = dn;
                        if (dn) dn->prev = dp;
                        else m_bb->last = dp;
                        di->prev = di->next = NULL;
                        di->block = NULL;
                    }
                    for (IrInst *g = m_bb->first; g && g != mk_call; g = g->next) {
                        *ONE_PUSH(arena, &gap_insts) = g;
                    }
                } else if (!is_store_init) {
                    IrInst *cp_prev = cp_inst->prev;
                    if (cp_prev) cp_prev->next = NULL;
                    else m_bb->first = NULL;
                    m_bb->last = cp_prev;
                    cp_inst->prev = cp_inst->next = NULL;
                    cp_inst->block = NULL;
                }
                (void)gap_insts;

                if (is_nested_get) {
                    const Dcl *int_decl = ty_decl(outer_idx->ty);
                    DclList ifields;
                    (void)dcl_fields(m->cx, int_decl, &ifields);

                    irb_at(&cb, m_bb);
                    IrValue *obits = emit_array_raw_bits(&cb, outer_arr);
                    if (!obits) { f->refused = true; return false; }
                    IrValue *o_nonnative = emit_is_nonnative_check(&cb, obits);
                    irb_cond_br(&cb, o_nonnative, m_slow, m_inner);

                    irb_at(&cb, m_inner);
                    IrValue *o_cnt = NULL, *o_elems = NULL;
                    emit_array_base_and_count(&cb, obits, arr_ty, &o_cnt, &o_elems);
                    IrValue *idx64 = irb_inst(&cb, IR_STRUCT_EXTRACT_OP, &outer_idx, 1,
                                              &(IrAttrs){.decl = ifields.items[0]}, NULL, 0)->results[0];
                    IrValue *idx_w = irb_inst(&cb, IR_BUILTIN_OP, &idx64, 1,
                                              &(IrAttrs){.text = sv_from_cstr("zextOrBitCast_Int64_Word")},
                                              &word_ty, 1)->results[0];
                    IrValue *oob = emit_word_bin(&cb, "cmp_uge_Word", idx_w, o_cnt, i1_ty);
                    irb_inst(&cb, IR_COND_FAIL_OP, &oob, 1,
                             &(IrAttrs){.text = sv_from_cstr("Index out of range")}, NULL, 0);
                    IrValue *el_a = irb_inst(&cb, IR_INDEX_ADDR_OP,
                                             (IrValue *[]){o_elems, idx_w}, 2, NULL, NULL, 0)->results[0];
                    IrValue *el_rp = irb_inst(&cb, IR_ADDRESS_TO_POINTER_OP, &el_a, 1,
                                              NULL, NULL, 0)->results[0];
                    IrValue *bits_a = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &el_rp, 1,
                                               &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
                    IrValue *bits = irb_inst(&cb, IR_LOAD_OP, &bits_a, 1,
                                             &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
                    IrValue *nonnative = emit_is_nonnative_check(&cb, bits);
                    irb_cond_br(&cb, nonnative, m_slow, m_fast);

                    irb_at(&cb, m_fast);
                    IrValue *addr_w = emit_word_bin(&cb, "and_Word", bits,
                                                    emit_word_lit(&cb, SPEC_BRIDGE_ADDR_MASK), word_ty);
                    IrValue *base_p = irb_inst(&cb, IR_BUILTIN_OP, &addr_w, 1,
                                               &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")},
                                               &raw_ty, 1)->results[0];
                    IrValue *cnt_rp = irb_inst(&cb, IR_INDEX_RAW_POINTER_OP,
                                               (IrValue *[]){base_p, emit_word_lit(&cb, (uint64_t)SPEC_ARRAY_COUNT_OFFSET)},
                                               2, NULL, NULL, 0)->results[0];
                    IrValue *cnt_a = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &cnt_rp, 1,
                                              &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
                    IrValue *cnt_w = irb_inst(&cb, IR_LOAD_OP, &cnt_a, 1,
                                              &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
                    IrValue *el_rp2 = irb_inst(&cb, IR_INDEX_RAW_POINTER_OP,
                                               (IrValue *[]){base_p, emit_word_lit(&cb, (uint64_t)SPEC_ARRAY_ELEMS_OFFSET)},
                                               2, NULL, NULL, 0)->results[0];
                    IrValue *v1 = irb_inst(&cb, IR_INTEGER_LITERAL_OP, NULL, 0,
                                           &(IrAttrs){.ty = i1_ty, .text = sv_from_cstr("1")},
                                           NULL, 0)->results[0];
                    irb_inst(&cb, IR_STORE_OP, (IrValue *[]){v1, s_fast}, 2,
                             &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                    irb_inst(&cb, IR_STORE_OP, (IrValue *[]){emit_word_lit(&cb, 0), s_idx}, 2,
                             &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                    irb_inst(&cb, IR_STORE_OP, (IrValue *[]){cnt_w, s_cnt}, 2,
                             &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                    irb_inst(&cb, IR_STORE_OP, (IrValue *[]){el_rp2, s_base}, 2,
                             &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                    irb_br(&cb, m_cont, NULL, 0);

                    irb_at(&cb, m_slow);
                    IrValue *v0 = irb_inst(&cb, IR_INTEGER_LITERAL_OP, NULL, 0,
                                           &(IrAttrs){.ty = i1_ty, .text = sv_from_cstr("0")},
                                           NULL, 0)->results[0];
                    irb_inst(&cb, IR_STORE_OP, (IrValue *[]){v0, s_fast}, 2,
                             &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                    IrValue *slow_get_callee = cp_inst->operands[0];
                    if (slow_get_callee->def && slow_get_callee->def->op == IR_FUNCTION_REF_OP &&
                        slow_get_callee->def->at.func) {
                        slow_get_callee = irb_func_ref(&cb, slow_get_callee->def->at.func);
                    }
                    IrValue *gops[4] = {slow_get_callee, cp_inst->operands[1],
                                        cp_inst->operands[2], cp_inst->operands[3]};
                    (void)irb_inst(&cb, IR_APPLY_OP, gops, 4, &cp_inst->at, NULL, 0);
                    if (ng_load_inst && ng_store_inst) {
                        IrInst *sld = irb_inst(&cb, IR_LOAD_OP, ng_load_inst->operands,
                                               ng_load_inst->operand_count, &ng_load_inst->at,
                                               NULL, 0);
                        IrValue *sops[2] = {sld->results[0], ng_store_inst->operands[1]};
                        (void)irb_inst(&cb, IR_STORE_OP, sops, 2, &ng_store_inst->at, NULL, 0);
                        for (uint32_t n = 0; n < ng_load_inst->operand_count; n++)
                            ng_load_inst->operands[n]->uses--;
                        for (uint32_t n = 0; n < ng_store_inst->operand_count; n++)
                            ng_store_inst->operands[n]->uses--;
                    }
                    IrValue *slow_mk_callee = mk_call->operands[0];
                    if (slow_mk_callee->def &&
                        (slow_mk_callee->def->op == IR_WITNESS_METHOD_OP ||
                         slow_mk_callee->def->op == IR_FUNCTION_REF_OP) &&
                        slow_mk_callee->def->operand_count == 0 && slow_mk_callee->uses == 1) {
                        IrInst *cd = slow_mk_callee->def;
                        IrInst *cc = irb_inst(&cb, cd->op, NULL, 0, &cd->at, NULL, 0);
                        if (cc && cc->result_count == 1) slow_mk_callee = cc->results[0];
                    }
                    IrValue *mops[3] = {slow_mk_callee, mk_call->operands[1], mk_call->operands[2]};
                    (void)irb_inst(&cb, IR_APPLY_OP, mops, 3, &mk_call->at, NULL, 0);
                    irb_br(&cb, m_cont, NULL, 0);

                    for (uint32_t n = 0; n < cp_inst->operand_count; n++) cp_inst->operands[n]->uses--;
                    for (uint32_t n = 0; n < mk_call->operand_count; n++) mk_call->operands[n]->uses--;
                } else {
                    irb_at(&cb, m_bb);
                    IrValue *raw_a = emit_bridge_raw_addr(&cb, arr_src);
                    if (!raw_a) { f->refused = true; return false; }
                    IrValue *bits = emit_load_bridge_bits_from_addr(&cb, raw_a);
                    IrValue *nonnative = emit_is_nonnative_check(&cb, bits);
                    irb_cond_br(&cb, nonnative, m_slow, m_fast);

                    irb_at(&cb, m_fast);
                    IrValue *addr_w = emit_word_bin(&cb, "and_Word", bits,
                                                    emit_word_lit(&cb, SPEC_BRIDGE_ADDR_MASK), word_ty);
                    IrValue *base_p = irb_inst(&cb, IR_BUILTIN_OP, &addr_w, 1,
                                               &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")},
                                               &raw_ty, 1)->results[0];
                    IrValue *cnt_rp = irb_inst(&cb, IR_INDEX_RAW_POINTER_OP,
                                               (IrValue *[]){base_p, emit_word_lit(&cb, (uint64_t)SPEC_ARRAY_COUNT_OFFSET)},
                                               2, NULL, NULL, 0)->results[0];
                    IrValue *cnt_a = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &cnt_rp, 1,
                                              &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
                    IrValue *cnt_w = irb_inst(&cb, IR_LOAD_OP, &cnt_a, 1,
                                              &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
                    IrValue *el_rp = irb_inst(&cb, IR_INDEX_RAW_POINTER_OP,
                                              (IrValue *[]){base_p, emit_word_lit(&cb, (uint64_t)SPEC_ARRAY_ELEMS_OFFSET)},
                                              2, NULL, NULL, 0)->results[0];
                    IrValue *v1 = irb_inst(&cb, IR_INTEGER_LITERAL_OP, NULL, 0,
                                           &(IrAttrs){.ty = i1_ty, .text = sv_from_cstr("1")},
                                           NULL, 0)->results[0];
                    irb_inst(&cb, IR_STORE_OP, (IrValue *[]){v1, s_fast}, 2,
                             &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                    irb_inst(&cb, IR_STORE_OP, (IrValue *[]){emit_word_lit(&cb, 0), s_idx}, 2,
                             &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                    irb_inst(&cb, IR_STORE_OP, (IrValue *[]){cnt_w, s_cnt}, 2,
                             &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                    irb_inst(&cb, IR_STORE_OP, (IrValue *[]){el_rp, s_base}, 2,
                             &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                    if (s_keep) {
                        IrValue *kops[2] = {arr_copy, s_keep};
                        irb_inst(&cb, IR_COPY_ADDR_OP, kops, 2,
                                 &(IrAttrs){.flags = IR_F_TAKE | IR_F_INIT}, NULL, 0);
                    }
                    irb_br(&cb, m_cont, NULL, 0);

                    irb_at(&cb, m_slow);
                    IrValue *v0 = irb_inst(&cb, IR_INTEGER_LITERAL_OP, NULL, 0,
                                           &(IrAttrs){.ty = i1_ty, .text = sv_from_cstr("0")},
                                           NULL, 0)->results[0];
                    irb_inst(&cb, IR_STORE_OP, (IrValue *[]){v0, s_fast}, 2,
                             &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                    if (!is_store_init) {
                        irb_inst(&cb, IR_COPY_ADDR_OP, cp_inst->operands, cp_inst->operand_count,
                                 &cp_inst->at, NULL, 0);
                    }
                    (void)irb_inst(&cb, IR_APPLY_OP, mk_call->operands, mk_call->operand_count,
                                   &mk_call->at, NULL, 0);
                    irb_br(&cb, m_cont, NULL, 0);

                    if (!is_store_init) {
                        for (uint32_t n = 0; n < cp_inst->operand_count; n++) cp_inst->operands[n]->uses--;
                    }
                    for (uint32_t n = 0; n < mk_call->operand_count; n++) mk_call->operands[n]->uses--;
                }
            }

            /* Rewrite next(%opt_out, %it). */
            {
                IrBlock *n_bb = nx_call->block;
                IrB cb = {.m = m, .f = f, .block = n_bb, .loc = nx_call->loc, .scope = nx_call->scope};
                IrBlock *n_fast = irb_block(&cb);
                IrBlock *n_some = irb_block(&cb);
                IrBlock *n_none = irb_block(&cb);
                IrBlock *n_slow = irb_block(&cb);
                IrBlock *n_cont = irb_block(&cb);
                split_block_after(f, nx_call, n_cont);

                irb_at(&cb, n_bb);
                IrValue *is_fast = irb_inst(&cb, IR_LOAD_OP, &s_fast, 1,
                                            &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
                irb_cond_br(&cb, is_fast, n_fast, n_slow);

                irb_at(&cb, n_fast);
                IrValue *idx_w = irb_inst(&cb, IR_LOAD_OP, &s_idx, 1,
                                          &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
                IrValue *cnt_w = irb_inst(&cb, IR_LOAD_OP, &s_cnt, 1,
                                          &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
                IrValue *has_more = emit_word_bin(&cb, "cmp_ult_Word", idx_w, cnt_w, i1_ty);
                irb_cond_br(&cb, has_more, n_some, n_none);

                irb_at(&cb, n_some);
                IrValue *base_p = irb_inst(&cb, IR_LOAD_OP, &s_base, 1,
                                           &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
                IrValue *off_w = emit_word_bin(&cb, "mul_Word", idx_w,
                                               emit_word_lit(&cb, (uint64_t)info->stride), word_ty);
                IrValue *el_rp = irb_inst(&cb, IR_INDEX_RAW_POINTER_OP,
                                          (IrValue *[]){base_p, off_w}, 2, NULL, NULL, 0)->results[0];
                IrValue *next_idx = emit_word_bin(&cb, "add_Word", idx_w, emit_word_lit(&cb, 1), word_ty);
                irb_inst(&cb, IR_STORE_OP, (IrValue *[]){next_idx, s_idx}, 2,
                         &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                if (!indirect || !borrow_iterator_element(&cb, n_cont, opt_out, some_case, el_rp, is_fast)) {
                    IrValue *el_a = irb_cast(&cb, IR_POINTER_TO_ADDRESS_OP, el_rp, elem_ty);
                    if (indirect) {
                        IrAttrs some = {.decl = some_case};
                        IrValue *slot = irb_inst(&cb, IR_INIT_ENUM_DATA_ADDR_OP, &opt_out, 1,
                                                 &some, NULL, 0)->results[0];
                        irb_copy_addr(&cb, el_a, slot, IR_F_INIT);
                        irb_inst(&cb, IR_INJECT_ENUM_ADDR_OP, &opt_out, 1, &some, NULL, 0);
                    } else {
                        IrValue *el_v = irb_load(&cb, el_a, IR_F_COPY);
                        irb_store(&cb, irb_enum(&cb, opt_out->ty, some_case, el_v), opt_out, IR_F_INIT);
                    }
                    irb_br(&cb, n_cont, NULL, 0);
                }

                irb_at(&cb, n_none);
                if (indirect)
                    irb_inst(&cb, IR_INJECT_ENUM_ADDR_OP, &opt_out, 1, &(IrAttrs){.decl = none_case}, NULL, 0);
                else
                    irb_store(&cb, irb_enum(&cb, opt_out->ty, none_case, NULL), opt_out, IR_F_INIT);
                irb_br(&cb, n_cont, NULL, 0);

                irb_at(&cb, n_slow);
                IrValue *slow_nx_callee = nx_call->operands[0];
                if (slow_nx_callee->def &&
                    (slow_nx_callee->def->op == IR_WITNESS_METHOD_OP ||
                     slow_nx_callee->def->op == IR_FUNCTION_REF_OP) &&
                    slow_nx_callee->def->operand_count == 0 && slow_nx_callee->uses == 1) {
                    IrInst *cd = slow_nx_callee->def;
                    IrInst *cc = irb_inst(&cb, cd->op, NULL, 0, &cd->at, NULL, 0);
                    if (cc && cc->result_count == 1) slow_nx_callee = cc->results[0];
                }
                IrValue *nx_ops[3] = {slow_nx_callee, nx_call->operands[1], nx_call->operands[2]};
                (void)irb_inst(&cb, IR_APPLY_OP, nx_ops, nx_call->operand_count,
                               &nx_call->at, NULL, 0);
                irb_br(&cb, n_cont, NULL, 0);

                for (uint32_t n = 0; n < nx_call->operand_count; n++) nx_call->operands[n]->uses--;
            }

            /* Rewrite each destroy_addr %it: for copy_addr init, skip on the fast path;
             * for store init, destroy s_keep on the fast path and it_v on the slow path. */
            for (uint32_t k = 0; k < destroys.count; k++) {
                IrInst *di = destroys.items[k];
                IrBlock *d_bb = di->block;
                IrB cb = {.m = m, .f = f, .block = d_bb, .loc = di->loc, .scope = di->scope};
                IrBlock *d_slow = irb_block(&cb);
                IrBlock *d_cont = irb_block(&cb);
                IrBlock *d_fast = is_store_init ? irb_block(&cb) : d_cont;
                split_block_after(f, di, d_cont);
                irb_at(&cb, d_bb);
                IrValue *is_fast = irb_inst(&cb, IR_LOAD_OP, &s_fast, 1,
                                            &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
                irb_cond_br(&cb, is_fast, d_fast, d_slow);
                if (s_keep) {
                    irb_at(&cb, d_fast);
                    irb_inst(&cb, IR_DESTROY_ADDR_OP, &s_keep, 1, NULL, NULL, 0);
                    irb_br(&cb, d_cont, NULL, 0);
                }
                irb_at(&cb, d_slow);
                irb_inst(&cb, IR_DESTROY_ADDR_OP, di->operands, di->operand_count, &di->at, NULL, 0);
                irb_br(&cb, d_cont, NULL, 0);
                for (uint32_t n = 0; n < di->operand_count; n++) di->operands[n]->uses--;
            }
            for (uint32_t k = 0; k < arr_copy_destroys.count; k++) {
                IrInst *di = arr_copy_destroys.items[k];
                IrBlock *d_bb = di->block;
                IrB cb = {.m = m, .f = f, .block = d_bb, .loc = di->loc, .scope = di->scope};
                IrBlock *d_slow = irb_block(&cb);
                IrBlock *d_cont = irb_block(&cb);
                split_block_after(f, di, d_cont);
                irb_at(&cb, d_bb);
                IrValue *is_fast = irb_inst(&cb, IR_LOAD_OP, &s_fast, 1,
                                            &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
                irb_cond_br(&cb, is_fast, d_cont, d_slow);
                irb_at(&cb, d_slow);
                irb_inst(&cb, IR_DESTROY_ADDR_OP, di->operands, di->operand_count, &di->at, NULL, 0);
                irb_br(&cb, d_cont, NULL, 0);
                for (uint32_t n = 0; n < di->operand_count; n++) di->operands[n]->uses--;
            }

            ir_preds(f);
            did_one = true;
            any = true;
            break;
        }
        }
        if (!did_one) break;
    }
    return any;
}

/* ---- Part E: Concrete Dictionary<K, V> subscript fast paths ---- */

static bool is_hasher_int_key(IrModule *m, const Ty *key_ty, const Dcl **field_out,
                              uint32_t *bytes_out) {
    uint32_t kb = 0;
    const char *builtin_nm = NULL;
    if (is_swift_nominal(key_ty, "Int") || is_swift_nominal(key_ty, "UInt")) {
        kb = 8;
    } else if (is_swift_nominal(key_ty, "Int64") || is_swift_nominal(key_ty, "UInt64")) {
        kb = 8; builtin_nm = "Int64";
    } else if (is_swift_nominal(key_ty, "Int32") || is_swift_nominal(key_ty, "UInt32")) {
        kb = 4; builtin_nm = "Int32";
    } else if (is_swift_nominal(key_ty, "Int16") || is_swift_nominal(key_ty, "UInt16")) {
        kb = 2; builtin_nm = "Int16";
    } else if (is_swift_nominal(key_ty, "Int8") || is_swift_nominal(key_ty, "UInt8")) {
        kb = 1; builtin_nm = "Int8";
    } else {
        return false;
    }
    const Dcl *d = ty_decl(key_ty);
    DclList fields;
    if (!d || !dcl_fields(m->cx, d, &fields) || fields.count != 1) return false;
    const Ty *ft = ty_of_member(m->cx, key_ty, fields.items[0], NULL);
    bool ft_ok = builtin_nm
        ? (ft && ft->kind == TY_BUILTIN && sv_eq_cstr(ft->as.builtin, builtin_nm))
        : is_word_builtin(ft);
    if (!ft_ok) return false;
    if (field_out) *field_out = fields.items[0];
    if (bytes_out) *bytes_out = kb;
    return true;
}

static bool is_hasher_word_key(IrModule *m, const Ty *key_ty, const Dcl **field_out) {
    uint32_t kb = 0;
    return is_hasher_int_key(m, key_ty, field_out, &kb) && kb == 8;
}

static bool is_native_class_ref_ty(IrModule *m, const Ty *t, const GenSig *gen) {
    if (!t || t->kind != TY_NOMINAL) return false;
    const TlInfo *info = tl_info(m->cx, t, gen);
    if (!info || !info->is.known || info->is.address_only || info->is.trivial ||
        !info->fixed || info->size != 8 || info->stride != 8 || !info->takable)
        return false;
    for (const Ty *cur = t; cur; cur = ty_superclass(m->cx, cur, gen)) {
        const Dcl *d = ty_decl(cur);
        if (!d) return false;
        if (d->kind == DCL_ACTOR) return true;
        if (d->kind != DCL_CLASS || dcl_foreign(m->cx, d) || dcl_reach(m->cx, d) == DCL_OBJC)
            return false;
    }
    return true;
}

static IrFunc *get_or_make_rc_fn(IrModule *m, const char *sym, bool has_result) {
    IrFunc *fn = ir_find_func(m, sym);
    if (fn && fn->sig && fn->sig->param_count == 1 &&
        fn->sig->result_count == (has_result ? 1u : 0u))
        return fn;
    const Ty *raw_ty = ty_builtin(m->cx, "RawPointer");
    IrSlotTy p = {.ty = raw_ty, .conv = IR_IN_TRIVIAL};
    IrSlotTy r = {.ty = raw_ty, .conv = IR_OUT_TRIVIAL};
    IrSig s = {
        .rep = IR_REP_THIN,
        .params = &p, .param_count = 1,
        .results = has_result ? &r : NULL,
        .result_count = has_result ? 1u : 0u,
    };
    const IrSig *sig = ir_sig(m->cx, &s);
    return sig ? ir_func(m, sym, IR_EXTERNAL, sig, NULL) : NULL;
}

static const Ty *dict_key_builtin_ty(IrModule *m, uint32_t key_bytes) {
    if (key_bytes == 1) return ty_builtin(m->cx, "Int8");
    if (key_bytes == 2) return ty_builtin(m->cx, "Int16");
    if (key_bytes == 4) return ty_builtin(m->cx, "Int32");
    return ty_builtin(m->cx, "Word");
}

static IrValue *emit_dict_key_slot_addr(IrB *cb, IrValue *keys_w, IrValue *bucket,
                                        uint32_t key_bytes) {
    const Ty *word_ty = ty_builtin(cb->m->cx, "Word");
    const Ty *raw_ty = ty_builtin(cb->m->cx, "RawPointer");
    const Ty *k_ty = dict_key_builtin_ty(cb->m, key_bytes);
    uint64_t sh = (key_bytes == 1) ? 0 : (key_bytes == 2) ? 1 : (key_bytes == 4) ? 2 : 3;
    IrValue *off = sh ? emit_word_bin(cb, "shl_Word", bucket, emit_word_lit(cb, sh), word_ty) : bucket;
    IrValue *k_addr_w = emit_word_bin(cb, "add_Word", keys_w, off, word_ty);
    IrValue *k_rp = irb_inst(cb, IR_BUILTIN_OP, &k_addr_w, 1,
                             &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")}, &raw_ty, 1)->results[0];
    return irb_inst(cb, IR_POINTER_TO_ADDRESS_OP, &k_rp, 1,
                    &(IrAttrs){.ty = k_ty}, NULL, 0)->results[0];
}

static IrValue *emit_dict_load_key_w(IrB *cb, IrValue *keys_w, IrValue *bucket,
                                     uint32_t key_bytes) {
    const Ty *word_ty = ty_builtin(cb->m->cx, "Word");
    IrValue *k_addr = emit_dict_key_slot_addr(cb, keys_w, bucket, key_bytes);
    IrValue *k_raw = irb_inst(cb, IR_LOAD_OP, &k_addr, 1,
                              &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    if (key_bytes == 8) return k_raw;
    const char *zop = (key_bytes == 1) ? "zext_Int8_Word"
                    : (key_bytes == 2) ? "zext_Int16_Word"
                                       : "zext_Int32_Word";
    return irb_inst(cb, IR_BUILTIN_OP, &k_raw, 1,
                    &(IrAttrs){.text = sv_from_cstr(zop)}, &word_ty, 1)->results[0];
}

static void emit_dict_store_key_w(IrB *cb, IrValue *keys_w, IrValue *bucket,
                                  IrValue *key_w, uint32_t key_bytes) {
    IrValue *k_addr = emit_dict_key_slot_addr(cb, keys_w, bucket, key_bytes);
    IrValue *kv = key_w;
    if (key_bytes != 8) {
        const Ty *k_ty = dict_key_builtin_ty(cb->m, key_bytes);
        const char *top = (key_bytes == 1) ? "trunc_Word_Int8"
                        : (key_bytes == 2) ? "trunc_Word_Int16"
                                           : "trunc_Word_Int32";
        kv = irb_inst(cb, IR_BUILTIN_OP, &key_w, 1,
                      &(IrAttrs){.text = sv_from_cstr(top)}, &k_ty, 1)->results[0];
    }
    IrValue *ks_ops[2] = {kv, k_addr};
    (void)irb_inst(cb, IR_STORE_OP, ks_ops, 2, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
}

static bool get_optional_cases(IrModule *m, const Dcl **some_out, const Dcl **none_out) {
    const Dcl *opt = dcl_known(m->cx, DCL_K_OPTIONAL);
    DclList all;
    if (!opt || !dcl_cases(m->cx, opt, &all) || all.count != 2) return false;
    const Dcl *s = NULL, *n = NULL;
    for (uint32_t i = 0; i < 2; i++) {
        const DclParam *ps = NULL;
        uint32_t pc = 0;
        if (!dcl_params(m->cx, all.items[i], &ps, &pc)) return false;
        if (pc) s = all.items[i];
        else n = all.items[i];
    }
    if (!s || !n) return false;
    if (some_out) *some_out = s;
    if (none_out) *none_out = n;
    return true;
}

static IrValue *emit_extract_key_word_b(IrB *cb, IrValue *key_val, const Dcl *key_field,
                                        uint32_t key_bytes) {
    const Ty *word_ty = ty_builtin(cb->m->cx, "Word");
    IrValue *raw = irb_inst(cb, IR_STRUCT_EXTRACT_OP, &key_val, 1,
                            &(IrAttrs){.decl = key_field}, NULL, 0)->results[0];
    if (raw->ty == word_ty) return raw;
    const char *zop = (key_bytes == 1) ? "zext_Int8_Word"
                    : (key_bytes == 2) ? "zext_Int16_Word"
                    : (key_bytes == 4) ? "zext_Int32_Word"
                                       : "zextOrBitCast_Int64_Word";
    return irb_inst(cb, IR_BUILTIN_OP, &raw, 1,
                    &(IrAttrs){.text = sv_from_cstr(zop)},
                    &word_ty, 1)->results[0];
}

static IrValue *emit_extract_key_word(IrB *cb, IrValue *key_val, const Dcl *key_field) {
    return emit_extract_key_word_b(cb, key_val, key_field, 8);
}

static IrValue *emit_bridge_raw_addr(IrB *cb, IrValue *container_addr) {
    IrValue *cur = container_addr;
    for (int depth = 0; depth < 4; depth++) {
        if (cur->ty && cur->ty->kind == TY_BUILTIN &&
            sv_eq_cstr(cur->ty->as.builtin, "BridgeObject")) {
            return cur;
        }
        const Dcl *decl = cur->ty ? ty_decl(cur->ty) : NULL;
        if (!decl || decl->kind != DCL_STRUCT) return NULL;
        DclList fields;
        if (!dcl_fields(cb->m->cx, decl, &fields) || fields.count != 1) return NULL;
        IrInst *gep = irb_inst(cb, IR_STRUCT_ELEMENT_ADDR_OP, &cur, 1,
                               &(IrAttrs){.decl = fields.items[0]}, NULL, 0);
        if (!gep || gep->result_count != 1) return NULL;
        cur = gep->results[0];
    }
    return NULL;
}

static IrValue *emit_load_bridge_bits_from_addr(IrB *cb, IrValue *raw_addr) {
    const Ty *word_ty = ty_builtin(cb->m->cx, "Word");
    IrValue *rp = irb_inst(cb, IR_ADDRESS_TO_POINTER_OP, &raw_addr, 1, NULL, NULL, 0)->results[0];
    IrValue *ba = irb_inst(cb, IR_POINTER_TO_ADDRESS_OP, &rp, 1,
                           &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
    return irb_inst(cb, IR_LOAD_OP, &ba, 1, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
}

static IrValue *emit_dict_nonnative_check(IrB *cb, IrValue *bits) {
    const Ty *word_ty = ty_builtin(cb->m->cx, "Word");
    const Ty *i1_ty = ty_builtin(cb->m->cx, "Int1");
    IrValue *zero = emit_word_lit(cb, 0);
    IrValue *mask = emit_word_lit(cb, SPEC_DICT_NONNATIVE_MASK);
    IrValue *masked = emit_word_bin(cb, "and_Word", bits, mask, word_ty);
    IrValue *nonnat = emit_word_bin(cb, "cmp_ne_Word", masked, zero, i1_ty);
    IrValue *is_zero = emit_word_bin(cb, "cmp_eq_Word", bits, zero, i1_ty);
    return emit_word_bin(cb, "or_Int1", nonnat, is_zero, i1_ty);
}

static IrValue *emit_dict_field_addr(IrB *cb, IrValue *base_ptr, int64_t off, const Ty *ty) {
    IrValue *ops[2] = {base_ptr, emit_word_lit(cb, (uint64_t)off)};
    IrValue *raw = irb_inst(cb, IR_INDEX_RAW_POINTER_OP, ops, 2, NULL, NULL, 0)->results[0];
    return irb_inst(cb, IR_POINTER_TO_ADDRESS_OP, &raw, 1, &(IrAttrs){.ty = ty}, NULL, 0)->results[0];
}

static IrFunc *get_or_make_hasher_hash(IrModule *m) {
    IrFunc *fn = ir_find_func(m, k_sym_hasher_hash);
    if (fn && fn->sig && fn->sig->param_count == 2 && fn->sig->result_count == 1) {
        return fn;
    }
    const Ty *word_ty = ty_builtin(m->cx, "Word");
    IrSlotTy params[2] = {
        {.ty = word_ty, .conv = IR_IN_TRIVIAL},
        {.ty = word_ty, .conv = IR_IN_TRIVIAL},
    };
    IrSlotTy res = {.ty = word_ty, .conv = IR_OUT_TRIVIAL};
    IrSig s = {
        .rep = IR_REP_THIN,
        .params = params, .param_count = 2,
        .results = &res, .result_count = 1,
    };
    const IrSig *sig = ir_sig(m->cx, &s);
    if (!sig) return NULL;
    return ir_func(m, k_sym_hasher_hash, IR_EXTERNAL, sig, NULL);
}

/* Emits the inline __RawDictionaryStorage / __RawSetStorage open-addressing
 * probe loop using pure Word scalars so every loop variable stays in
 * callee-saved registers. Jumps to bb_found(bucket) or bb_miss(bucket). */
static IrFunc *get_or_make_hasher_exec_seed(IrModule *m) {
    IrFunc *fn = ir_find_func(m, k_sym_hasher_exec_seed);
    if (fn && fn->sig && fn->sig->param_count == 0 && fn->sig->result_count == 2) {
        return fn;
    }
    const Ty *word_ty = ty_builtin(m->cx, "Word");
    IrSlotTy results[2] = {
        {.ty = word_ty, .conv = IR_OUT_TRIVIAL},
        {.ty = word_ty, .conv = IR_OUT_TRIVIAL},
    };
    IrSig s = {
        .rep = IR_REP_THIN,
        .params = NULL, .param_count = 0,
        .results = results, .result_count = 2,
    };
    const IrSig *sig = ir_sig(m->cx, &s);
    if (!sig) return NULL;
    return ir_func(m, k_sym_hasher_exec_seed, IR_EXTERNAL, sig, NULL);
}

static IrValue *emit_rotl_word(IrB *cb, IrValue *x, uint64_t b) {
    const Ty *word_ty = ty_builtin(cb->m->cx, "Word");
    IrValue *lo = emit_word_bin(cb, "shl_Word", x, emit_word_lit(cb, b), word_ty);
    IrValue *hi = emit_word_bin(cb, "lshr_Word", x, emit_word_lit(cb, 64u - b), word_ty);
    return emit_word_bin(cb, "or_Word", lo, hi, word_ty);
}

static void emit_sip_round(IrB *cb, IrValue **v0, IrValue **v1, IrValue **v2, IrValue **v3) {
    const Ty *word_ty = ty_builtin(cb->m->cx, "Word");
    *v0 = emit_word_bin(cb, "add_Word", *v0, *v1, word_ty);
    *v1 = emit_word_bin(cb, "xor_Word", emit_rotl_word(cb, *v1, 13), *v0, word_ty);
    *v0 = emit_rotl_word(cb, *v0, 32);
    *v2 = emit_word_bin(cb, "add_Word", *v2, *v3, word_ty);
    *v3 = emit_word_bin(cb, "xor_Word", emit_rotl_word(cb, *v3, 16), *v2, word_ty);
    *v0 = emit_word_bin(cb, "add_Word", *v0, *v3, word_ty);
    *v3 = emit_word_bin(cb, "xor_Word", emit_rotl_word(cb, *v3, 21), *v0, word_ty);
    *v2 = emit_word_bin(cb, "add_Word", *v2, *v1, word_ty);
    *v1 = emit_word_bin(cb, "xor_Word", emit_rotl_word(cb, *v1, 17), *v2, word_ty);
    *v2 = emit_rotl_word(cb, *v2, 32);
}

static void emit_sip_init_state_xy(IrB *cb, IrValue *ex0, IrValue *ex1, IrValue *seed,
                                   IrValue **v0, IrValue **v1, IrValue **v2, IrValue **v3) {
    const Ty *word_ty = ty_builtin(cb->m->cx, "Word");
    IrValue *k0 = emit_word_bin(cb, "xor_Word", ex0, seed, word_ty);
    *v0 = emit_word_bin(cb, "xor_Word", emit_word_lit(cb, UINT64_C(0x736f6d6570736575)), k0, word_ty);
    *v1 = emit_word_bin(cb, "xor_Word", emit_word_lit(cb, UINT64_C(0x646f72616e646f6d)), ex1, word_ty);
    *v2 = emit_word_bin(cb, "xor_Word", emit_word_lit(cb, UINT64_C(0x6c7967656e657261)), k0, word_ty);
    *v3 = emit_word_bin(cb, "xor_Word", emit_word_lit(cb, UINT64_C(0x7465646279746573)), ex1, word_ty);
}

static void emit_sip_init_state(IrB *cb, IrFunc *exec_seed_fn, IrValue *seed,
                                IrValue **v0, IrValue **v1, IrValue **v2, IrValue **v3) {
    IrValue *fref = irb_func_ref(cb, exec_seed_fn);
    IrInst *call = irb_inst(cb, IR_APPLY_OP, &fref, 1, NULL, NULL, 0);
    emit_sip_init_state_xy(cb, call->results[0], call->results[1], seed, v0, v1, v2, v3);
}

static bool get_or_emit_exec_seed_in_entry(IrFunc *f, IrInst *site, IrFunc *es_fn,
                                           IrValue **ex0_out, IrValue **ex1_out) {
    if (!f || !es_fn || !f->blocks.count || !f->blocks.items[0]->last) return false;
    IrBlock *entry = f->blocks.items[0];
    /* Splitting at a call in the entry moves its suffix into the join.
     * Both a reused definition and a new one must dominate the fast path. */
    IrInst *anchor = site->block == entry ? site : entry->last;
    for (IrInst *i = entry->first; i && i != anchor; i = i->next) {
        if (i->op == IR_APPLY_OP && i->operand_count == 1 && i->result_count == 2 &&
            i->operands[0] && i->operands[0]->def &&
            i->operands[0]->def->op == IR_FUNCTION_REF_OP &&
            i->operands[0]->def->at.func == es_fn) {
            *ex0_out = i->results[0];
            *ex1_out = i->results[1];
            return true;
        }
    }
    IrInst *fref = ir_insert_before(anchor, IR_FUNCTION_REF_OP, NULL, 0,
                                    &(IrAttrs){.func = es_fn}, NULL, 0);
    if (!fref || fref->result_count != 1) return false;
    IrInst *call = ir_insert_before(anchor, IR_APPLY_OP, &fref->results[0], 1, NULL, NULL, 0);
    if (!call || call->result_count != 2) return false;
    *ex0_out = call->results[0];
    *ex1_out = call->results[1];
    return true;
}

/* Clone literal shift counts right before shl_Word / lshr_Word after ir_opt_func
 * so the backend fuses (shl|lshr) into immediate ror and avoids spilling constants. */
static void sink_shift_literals(IrFunc *f) {
    if (!f) return;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        for (IrInst *i = bb->first; i; i = i->next) {
            if (i->op != IR_BUILTIN_OP || i->operand_count != 2) continue;
            if (!sv_eq_cstr(i->at.text, "shl_Word") && !sv_eq_cstr(i->at.text, "lshr_Word"))
                continue;
            IrValue *sh = i->operands[1];
            if (!sh || !sh->def || sh->def->op != IR_INTEGER_LITERAL_OP) continue;
            if (sh->def->block == bb && sh->def->next == i) continue;
            IrInst *clone = ir_insert_before(i, IR_INTEGER_LITERAL_OP, NULL, 0,
                                             &(IrAttrs){.ty = sh->ty, .text = sh->def->at.text},
                                             NULL, 0);
            if (!clone || clone->result_count != 1) continue;
            sh->uses--;
            i->operands[1] = clone->results[0];
            clone->results[0]->uses++;
        }
    }
}

static IrValue *emit_sip_hash_u64(IrB *cb, IrValue *iv0, IrValue *iv1,
                                  IrValue *iv2, IrValue *iv3, IrValue *m) {
    const Ty *word_ty = ty_builtin(cb->m->cx, "Word");
    IrValue *v0 = iv0, *v1 = iv1, *v2 = iv2, *v3 = iv3;
    v3 = emit_word_bin(cb, "xor_Word", v3, m, word_ty);
    emit_sip_round(cb, &v0, &v1, &v2, &v3);
    v0 = emit_word_bin(cb, "xor_Word", v0, m, word_ty);
    IrValue *tail = emit_word_lit(cb, UINT64_C(0x0800000000000000));
    v3 = emit_word_bin(cb, "xor_Word", v3, tail, word_ty);
    emit_sip_round(cb, &v0, &v1, &v2, &v3);
    v0 = emit_word_bin(cb, "xor_Word", v0, tail, word_ty);
    v2 = emit_word_bin(cb, "xor_Word", v2, emit_word_lit(cb, 0xFF), word_ty);
    emit_sip_round(cb, &v0, &v1, &v2, &v3);
    emit_sip_round(cb, &v0, &v1, &v2, &v3);
    emit_sip_round(cb, &v0, &v1, &v2, &v3);
    IrValue *t0 = emit_word_bin(cb, "xor_Word", v0, v1, word_ty);
    IrValue *t1 = emit_word_bin(cb, "xor_Word", v2, v3, word_ty);
    return emit_word_bin(cb, "xor_Word", t0, t1, word_ty);
}

static IrValue *emit_sip_hash_int_key(IrB *cb, IrValue *iv0, IrValue *iv1,
                                      IrValue *iv2, IrValue *iv3,
                                      IrValue *m, uint32_t key_bytes) {
    if (key_bytes == 8) return emit_sip_hash_u64(cb, iv0, iv1, iv2, iv3, m);
    const Ty *word_ty = ty_builtin(cb->m->cx, "Word");
    IrValue *v0 = iv0, *v1 = iv1, *v2 = iv2, *v3 = iv3;
    IrValue *tail = emit_word_bin(cb, "or_Word", m,
                                  emit_word_lit(cb, ((uint64_t)key_bytes) << 56), word_ty);
    v3 = emit_word_bin(cb, "xor_Word", v3, tail, word_ty);
    emit_sip_round(cb, &v0, &v1, &v2, &v3);
    v0 = emit_word_bin(cb, "xor_Word", v0, tail, word_ty);
    v2 = emit_word_bin(cb, "xor_Word", v2, emit_word_lit(cb, 0xFF), word_ty);
    emit_sip_round(cb, &v0, &v1, &v2, &v3);
    emit_sip_round(cb, &v0, &v1, &v2, &v3);
    emit_sip_round(cb, &v0, &v1, &v2, &v3);
    IrValue *t0 = emit_word_bin(cb, "xor_Word", v0, v1, word_ty);
    IrValue *t1 = emit_word_bin(cb, "xor_Word", v2, v3, word_ty);
    return emit_word_bin(cb, "xor_Word", t0, t1, word_ty);
}

static IrValue *emit_sip_hash_small6(IrB *cb, IrValue *iv0, IrValue *iv1,
                                     IrValue *iv2, IrValue *iv3,
                                     IrValue *w0, IrValue *len) {
    const Ty *word_ty = ty_builtin(cb->m->cx, "Word");
    IrValue *sh = emit_word_bin(cb, "shl_Word", len, emit_word_lit(cb, 3), word_ty);
    IrValue *term = emit_word_bin(cb, "shl_Word", emit_word_lit(cb, 0xFF), sh, word_ty);
    IrValue *bytes = emit_word_bin(cb, "or_Word", w0, term, word_ty);
    IrValue *cnt = emit_word_bin(cb, "add_Word", len, emit_word_lit(cb, 1), word_ty);
    IrValue *tail = emit_word_bin(cb, "or_Word", bytes,
                                  emit_word_bin(cb, "shl_Word", cnt, emit_word_lit(cb, 56), word_ty),
                                  word_ty);
    IrValue *v0 = iv0, *v1 = iv1, *v2 = iv2, *v3 = iv3;
    v3 = emit_word_bin(cb, "xor_Word", v3, tail, word_ty);
    emit_sip_round(cb, &v0, &v1, &v2, &v3);
    v0 = emit_word_bin(cb, "xor_Word", v0, tail, word_ty);
    v2 = emit_word_bin(cb, "xor_Word", v2, emit_word_lit(cb, 0xFF), word_ty);
    emit_sip_round(cb, &v0, &v1, &v2, &v3);
    emit_sip_round(cb, &v0, &v1, &v2, &v3);
    emit_sip_round(cb, &v0, &v1, &v2, &v3);
    IrValue *t0 = emit_word_bin(cb, "xor_Word", v0, v1, word_ty);
    IrValue *t1 = emit_word_bin(cb, "xor_Word", v2, v3, word_ty);
    return emit_word_bin(cb, "xor_Word", t0, t1, word_ty);
}

static IrFunc *get_or_make_sip_u64_helper(IrModule *m) {
    static const char *const sym = "__rapidc_sip_u64";
    IrFunc *fn = ir_find_func(m, sym);
    if (fn) return fn->refused ? NULL : fn;
    const Ty *word_ty = ty_builtin(m->cx, "Word");
    IrSlotTy params[5] = {
        {.ty = word_ty, .conv = IR_IN_TRIVIAL},
        {.ty = word_ty, .conv = IR_IN_TRIVIAL},
        {.ty = word_ty, .conv = IR_IN_TRIVIAL},
        {.ty = word_ty, .conv = IR_IN_TRIVIAL},
        {.ty = word_ty, .conv = IR_IN_TRIVIAL},
    };
    IrSlotTy res = {.ty = word_ty, .conv = IR_OUT_TRIVIAL};
    IrSig s = {.rep = IR_REP_THIN, .params = params, .param_count = 5, .results = &res, .result_count = 1};
    const IrSig *sig = ir_sig(m->cx, &s);
    if (!sig) return NULL;
    fn = ir_func(m, sym, IR_PRIVATE, sig, NULL);
    if (!fn) return NULL;
    fn->stage = IR_CANONICAL;
    fn->is_declaration = false;
    IrB cb = {.m = m, .f = fn, .block = NULL};
    IrBlock *bb0 = irb_block(&cb);
    IrValue *iv0 = irb_param(&cb, bb0, word_ty, false, IR_NONE);
    IrValue *iv1 = irb_param(&cb, bb0, word_ty, false, IR_NONE);
    IrValue *iv2 = irb_param(&cb, bb0, word_ty, false, IR_NONE);
    IrValue *iv3 = irb_param(&cb, bb0, word_ty, false, IR_NONE);
    IrValue *key = irb_param(&cb, bb0, word_ty, false, IR_NONE);
    irb_at(&cb, bb0);
    irb_return(&cb, emit_sip_hash_u64(&cb, iv0, iv1, iv2, iv3, key));
    ir_preds(fn);
    sink_shift_literals(fn);
    if (!ir_verify_func(m, fn)) { fn->refused = true; return NULL; }
    return fn;
}

static IrValue *emit_sip_hash_u64_leaf(IrB *cb, IrValue *iv0, IrValue *iv1,
                                       IrValue *iv2, IrValue *iv3, IrValue *m) {
    IrFunc *sip_fn = get_or_make_sip_u64_helper(cb->m);
    if (sip_fn) {
        IrValue *fref = irb_func_ref(cb, sip_fn);
        return irb_inst(cb, IR_APPLY_OP, (IrValue *[]){fref, iv0, iv1, iv2, iv3, m}, 6,
                        NULL, NULL, 0)->results[0];
    }
    return emit_sip_hash_u64(cb, iv0, iv1, iv2, iv3, m);
}

static void emit_hash_table_probe_sip_preloaded_ex(IrB *cb,
                                                   IrValue *iv0, IrValue *iv1,
                                                   IrValue *iv2, IrValue *iv3,
                                                   IrValue *mask,
                                                   IrValue *bitmap_w, IrValue *keys_w,
                                                   IrValue *key_w,
                                                   IrBlock *bb_found, IrBlock *bb_miss,
                                                   IrValue **hash_out, bool use_leaf) {
    const Ty *word_ty = ty_builtin(cb->m->cx, "Word");
    const Ty *raw_ty = ty_builtin(cb->m->cx, "RawPointer");
    const Ty *i1_ty = ty_builtin(cb->m->cx, "Int1");

    IrValue *hash = use_leaf
        ? emit_sip_hash_u64_leaf(cb, iv0, iv1, iv2, iv3, key_w)
        : emit_sip_hash_u64(cb, iv0, iv1, iv2, iv3, key_w);
    if (hash_out) *hash_out = hash;
    IrValue *bucket0 = emit_word_bin(cb, "and_Word", hash, mask, word_ty);

    IrBlock *bb_probe = irb_block(cb);
    IrBlock *bb_chk = irb_block(cb);
    IrBlock *bb_step = irb_block(cb);
    IrBlock *bb_empty = irb_block(cb);
    IrBlock *bb_hit = irb_block(cb);
    IrValue *b_cur = irb_param(cb, bb_probe, word_ty, false, IR_NONE);
    irb_br(cb, bb_probe, &bucket0, 1);

    irb_at(cb, bb_probe);
    IrValue *w_off = emit_word_bin(cb, "shl_Word",
                                   emit_word_bin(cb, "lshr_Word", b_cur, emit_word_lit(cb, 6), word_ty),
                                   emit_word_lit(cb, 3), word_ty);
    IrValue *w_addr_w = emit_word_bin(cb, "add_Word", bitmap_w, w_off, word_ty);
    IrValue *w_rp = irb_inst(cb, IR_BUILTIN_OP, &w_addr_w, 1,
                             &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")}, &raw_ty, 1)->results[0];
    IrValue *w_addr = irb_inst(cb, IR_POINTER_TO_ADDRESS_OP, &w_rp, 1,
                               &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
    IrValue *word = irb_inst(cb, IR_LOAD_OP, &w_addr, 1,
                             &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *bit_idx = emit_word_bin(cb, "and_Word", b_cur, emit_word_lit(cb, 63), word_ty);
    IrValue *bit = emit_word_bin(cb, "and_Word",
                                 emit_word_bin(cb, "lshr_Word", word, bit_idx, word_ty),
                                 emit_word_lit(cb, 1), word_ty);
    IrValue *occ = emit_word_bin(cb, "cmp_ne_Word", bit, emit_word_lit(cb, 0), i1_ty);
    irb_cond_br(cb, occ, bb_chk, bb_empty);

    irb_at(cb, bb_empty);
    irb_br(cb, bb_miss, &b_cur, 1);

    irb_at(cb, bb_chk);
    IrValue *k_addr_w = emit_word_bin(cb, "add_Word", keys_w,
                                      emit_word_bin(cb, "shl_Word", b_cur, emit_word_lit(cb, 3), word_ty), word_ty);
    IrValue *k_rp = irb_inst(cb, IR_BUILTIN_OP, &k_addr_w, 1,
                             &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")}, &raw_ty, 1)->results[0];
    IrValue *k_addr = irb_inst(cb, IR_POINTER_TO_ADDRESS_OP, &k_rp, 1,
                               &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
    IrValue *k_cur = irb_inst(cb, IR_LOAD_OP, &k_addr, 1,
                              &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *eq = emit_word_bin(cb, "cmp_eq_Word", k_cur, key_w, i1_ty);
    irb_cond_br(cb, eq, bb_hit, bb_step);

    irb_at(cb, bb_hit);
    irb_br(cb, bb_found, &b_cur, 1);

    irb_at(cb, bb_step);
    IrValue *b_next = emit_word_bin(cb, "and_Word",
                                    emit_word_bin(cb, "add_Word", b_cur, emit_word_lit(cb, 1), word_ty),
                                    mask, word_ty);
    irb_br(cb, bb_probe, &b_next, 1);
}

static void emit_hash_table_probe_sip_preloaded(IrB *cb,
                                                IrValue *iv0, IrValue *iv1,
                                                IrValue *iv2, IrValue *iv3,
                                                IrValue *mask,
                                                IrValue *bitmap_w, IrValue *keys_w,
                                                IrValue *key_w,
                                                IrBlock *bb_found, IrBlock *bb_miss,
                                                IrValue **hash_out) {
    emit_hash_table_probe_sip_preloaded_ex(cb, iv0, iv1, iv2, iv3, mask, bitmap_w, keys_w,
                                           key_w, bb_found, bb_miss, hash_out, true);
}

static void emit_hash_table_probe_preloaded(IrB *cb, IrFunc *hash_fn,
                                            IrValue *seed, IrValue *mask,
                                            IrValue *bitmap_w, IrValue *keys_w,
                                            IrValue *key_w,
                                            IrBlock *bb_found, IrBlock *bb_miss,
                                            IrValue **hash_out) {
    (void)hash_fn;
    IrFunc *es_fn = get_or_make_hasher_exec_seed(cb->m);
    if (es_fn) {
        IrValue *iv0 = NULL, *iv1 = NULL, *iv2 = NULL, *iv3 = NULL;
        emit_sip_init_state(cb, es_fn, seed, &iv0, &iv1, &iv2, &iv3);
        emit_hash_table_probe_sip_preloaded(cb, iv0, iv1, iv2, iv3, mask, bitmap_w, keys_w,
                                            key_w, bb_found, bb_miss, hash_out);
        return;
    }
    const Ty *word_ty = ty_builtin(cb->m->cx, "Word");
    const Ty *raw_ty = ty_builtin(cb->m->cx, "RawPointer");
    const Ty *i1_ty = ty_builtin(cb->m->cx, "Int1");

    IrValue *fref = irb_func_ref(cb, hash_fn);
    IrValue *hops[3] = {fref, seed, key_w};
    IrValue *hash = irb_inst(cb, IR_APPLY_OP, hops, 3, NULL, NULL, 0)->results[0];
    if (hash_out) *hash_out = hash;
    IrValue *bucket0 = emit_word_bin(cb, "and_Word", hash, mask, word_ty);

    IrBlock *bb_probe = irb_block(cb);
    IrBlock *bb_chk = irb_block(cb);
    IrBlock *bb_step = irb_block(cb);
    IrBlock *bb_empty = irb_block(cb);
    IrBlock *bb_hit = irb_block(cb);
    IrValue *b_cur = irb_param(cb, bb_probe, word_ty, false, IR_NONE);
    irb_br(cb, bb_probe, &bucket0, 1);

    /* Materialize small constants inside bb_probe so they don't consume callee-saved regs. */
    irb_at(cb, bb_probe);
    IrValue *w_off = emit_word_bin(cb, "shl_Word",
                                   emit_word_bin(cb, "lshr_Word", b_cur, emit_word_lit(cb, 6), word_ty),
                                   emit_word_lit(cb, 3), word_ty);
    IrValue *w_addr_w = emit_word_bin(cb, "add_Word", bitmap_w, w_off, word_ty);
    IrValue *w_rp = irb_inst(cb, IR_BUILTIN_OP, &w_addr_w, 1,
                             &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")}, &raw_ty, 1)->results[0];
    IrValue *w_addr = irb_inst(cb, IR_POINTER_TO_ADDRESS_OP, &w_rp, 1,
                               &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
    IrValue *word = irb_inst(cb, IR_LOAD_OP, &w_addr, 1,
                             &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *bit_idx = emit_word_bin(cb, "and_Word", b_cur, emit_word_lit(cb, 63), word_ty);
    IrValue *bit = emit_word_bin(cb, "and_Word",
                                 emit_word_bin(cb, "lshr_Word", word, bit_idx, word_ty),
                                 emit_word_lit(cb, 1), word_ty);
    IrValue *occ = emit_word_bin(cb, "cmp_ne_Word", bit, emit_word_lit(cb, 0), i1_ty);
    irb_cond_br(cb, occ, bb_chk, bb_empty);

    irb_at(cb, bb_empty);
    irb_br(cb, bb_miss, &b_cur, 1);

    irb_at(cb, bb_chk);
    IrValue *k_addr_w = emit_word_bin(cb, "add_Word", keys_w,
                                      emit_word_bin(cb, "shl_Word", b_cur, emit_word_lit(cb, 3), word_ty), word_ty);
    IrValue *k_rp = irb_inst(cb, IR_BUILTIN_OP, &k_addr_w, 1,
                             &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")}, &raw_ty, 1)->results[0];
    IrValue *k_addr = irb_inst(cb, IR_POINTER_TO_ADDRESS_OP, &k_rp, 1,
                               &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
    IrValue *k_cur = irb_inst(cb, IR_LOAD_OP, &k_addr, 1,
                              &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *eq = emit_word_bin(cb, "cmp_eq_Word", k_cur, key_w, i1_ty);
    irb_cond_br(cb, eq, bb_hit, bb_step);

    irb_at(cb, bb_hit);
    irb_br(cb, bb_found, &b_cur, 1);

    irb_at(cb, bb_step);
    IrValue *b_next = emit_word_bin(cb, "and_Word",
                                    emit_word_bin(cb, "add_Word", b_cur, emit_word_lit(cb, 1), word_ty),
                                    mask, word_ty);
    irb_br(cb, bb_probe, &b_next, 1);
}

static void emit_hash_table_probe_w(IrB *cb, IrFunc *hash_fn, IrValue *base_w, IrValue *key_w,
                                    uint32_t key_bytes, int64_t bitmap_off,
                                    IrBlock *bb_found, IrBlock *bb_miss,
                                    IrValue **bitmap_w_out, IrValue **keys_w_out) {
    const Ty *word_ty = ty_builtin(cb->m->cx, "Word");
    const Ty *raw_ty = ty_builtin(cb->m->cx, "RawPointer");
    const Ty *i8_ty = ty_builtin(cb->m->cx, "Int8");
    const Ty *i1_ty = ty_builtin(cb->m->cx, "Int1");

    IrValue *seed_w = emit_word_bin(cb, "add_Word", base_w, emit_word_lit(cb, (uint64_t)SPEC_DICT_SEED_OFFSET), word_ty);
    IrValue *seed_rp = irb_inst(cb, IR_BUILTIN_OP, &seed_w, 1,
                                &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")}, &raw_ty, 1)->results[0];
    IrValue *seed_a = irb_inst(cb, IR_POINTER_TO_ADDRESS_OP, &seed_rp, 1,
                               &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
    IrValue *seed = irb_inst(cb, IR_LOAD_OP, &seed_a, 1,
                             &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *hash = NULL;
    IrFunc *es_fn = get_or_make_hasher_exec_seed(cb->m);
    if (es_fn) {
        IrValue *iv0 = NULL, *iv1 = NULL, *iv2 = NULL, *iv3 = NULL;
        emit_sip_init_state(cb, es_fn, seed, &iv0, &iv1, &iv2, &iv3);
        hash = emit_sip_hash_int_key(cb, iv0, iv1, iv2, iv3, key_w, key_bytes);
    } else {
        IrValue *fref = irb_func_ref(cb, hash_fn);
        IrValue *hops[3] = {fref, seed, key_w};
        hash = irb_inst(cb, IR_APPLY_OP, hops, 3, NULL, NULL, 0)->results[0];
    }

    IrValue *scale_w = emit_word_bin(cb, "add_Word", base_w, emit_word_lit(cb, (uint64_t)SPEC_DICT_SCALE_OFFSET), word_ty);
    IrValue *scale_rp = irb_inst(cb, IR_BUILTIN_OP, &scale_w, 1,
                                 &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")}, &raw_ty, 1)->results[0];
    IrValue *scale_a = irb_inst(cb, IR_POINTER_TO_ADDRESS_OP, &scale_rp, 1,
                                &(IrAttrs){.ty = i8_ty}, NULL, 0)->results[0];
    IrValue *scale8 = irb_inst(cb, IR_LOAD_OP, &scale_a, 1,
                               &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *scale = irb_inst(cb, IR_BUILTIN_OP, &scale8, 1,
                              &(IrAttrs){.text = sv_from_cstr("zext_Int8_Word")},
                              &word_ty, 1)->results[0];
    IrValue *neg1 = emit_word_lit(cb, UINT64_MAX);
    IrValue *nmask = emit_word_bin(cb, "shl_Word", neg1, scale, word_ty);
    IrValue *mask = emit_word_bin(cb, "xor_Word", nmask, neg1, word_ty);
    IrValue *bucket0 = emit_word_bin(cb, "and_Word", hash, mask, word_ty);

    IrValue *bitmap_w = emit_word_bin(cb, "add_Word", base_w, emit_word_lit(cb, (uint64_t)bitmap_off), word_ty);
    IrValue *keys_fld_w = emit_word_bin(cb, "add_Word", base_w, emit_word_lit(cb, (uint64_t)SPEC_DICT_KEYS_OFFSET), word_ty);
    IrValue *keys_fld_rp = irb_inst(cb, IR_BUILTIN_OP, &keys_fld_w, 1,
                                    &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")}, &raw_ty, 1)->results[0];
    IrValue *keys_fld_a = irb_inst(cb, IR_POINTER_TO_ADDRESS_OP, &keys_fld_rp, 1,
                                   &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
    IrValue *keys_w = irb_inst(cb, IR_LOAD_OP, &keys_fld_a, 1,
                               &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    if (bitmap_w_out) *bitmap_w_out = bitmap_w;
    if (keys_w_out) *keys_w_out = keys_w;

    IrBlock *bb_probe = irb_block(cb);
    IrBlock *bb_chk = irb_block(cb);
    IrBlock *bb_step = irb_block(cb);
    IrBlock *bb_empty = irb_block(cb);
    IrBlock *bb_hit = irb_block(cb);
    IrValue *b_cur = irb_param(cb, bb_probe, word_ty, false, IR_NONE);
    irb_br(cb, bb_probe, &bucket0, 1);

    irb_at(cb, bb_probe);
    IrValue *w_off = emit_word_bin(cb, "shl_Word",
                                   emit_word_bin(cb, "lshr_Word", b_cur, emit_word_lit(cb, 6), word_ty),
                                   emit_word_lit(cb, 3), word_ty);
    IrValue *w_addr_w = emit_word_bin(cb, "add_Word", bitmap_w, w_off, word_ty);
    IrValue *w_rp = irb_inst(cb, IR_BUILTIN_OP, &w_addr_w, 1,
                             &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")}, &raw_ty, 1)->results[0];
    IrValue *w_addr = irb_inst(cb, IR_POINTER_TO_ADDRESS_OP, &w_rp, 1,
                               &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
    IrValue *word = irb_inst(cb, IR_LOAD_OP, &w_addr, 1,
                             &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *bit_idx = emit_word_bin(cb, "and_Word", b_cur, emit_word_lit(cb, 63), word_ty);
    IrValue *bit = emit_word_bin(cb, "and_Word",
                                 emit_word_bin(cb, "lshr_Word", word, bit_idx, word_ty),
                                 emit_word_lit(cb, 1), word_ty);
    IrValue *occ = emit_word_bin(cb, "cmp_ne_Word", bit, emit_word_lit(cb, 0), i1_ty);
    irb_cond_br(cb, occ, bb_chk, bb_empty);

    irb_at(cb, bb_empty);
    irb_br(cb, bb_miss, &b_cur, 1);

    irb_at(cb, bb_chk);
    IrValue *k_cur = emit_dict_load_key_w(cb, keys_w, b_cur, key_bytes);
    IrValue *eq = emit_word_bin(cb, "cmp_eq_Word", k_cur, key_w, i1_ty);
    irb_cond_br(cb, eq, bb_hit, bb_step);

    irb_at(cb, bb_hit);
    irb_br(cb, bb_found, &b_cur, 1);

    irb_at(cb, bb_step);
    IrValue *b_next = emit_word_bin(cb, "and_Word",
                                    emit_word_bin(cb, "add_Word", b_cur, emit_word_lit(cb, 1), word_ty),
                                    mask, word_ty);
    irb_br(cb, bb_probe, &b_next, 1);
}

static void emit_dict_probe_w(IrB *cb, IrFunc *hash_fn, IrValue *base_w, IrValue *key_w,
                              uint32_t key_bytes, IrBlock *bb_found, IrBlock *bb_miss,
                              IrValue **bitmap_w_out, IrValue **keys_w_out) {
    emit_hash_table_probe_w(cb, hash_fn, base_w, key_w, key_bytes, SPEC_DICT_BITMAP_OFFSET,
                            bb_found, bb_miss, bitmap_w_out, keys_w_out);
}

static IrFunc *get_or_make_is_unique_native(IrModule *m) {
    static const char *const sym = "swift_isUniquelyReferenced_nonNull_native";
    IrFunc *fn = ir_find_func(m, sym);
    if (fn && fn->sig && fn->sig->param_count == 1 && fn->sig->result_count == 1) return fn;
    const Ty *raw_ty = ty_builtin(m->cx, "RawPointer");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    IrSlotTy p = {.ty = raw_ty, .conv = IR_IN_TRIVIAL};
    IrSlotTy r = {.ty = i1_ty, .conv = IR_OUT_TRIVIAL};
    IrSig s = {.rep = IR_REP_THIN, .params = &p, .param_count = 1, .results = &r, .result_count = 1};
    const IrSig *sig = ir_sig(m->cx, &s);
    return sig ? ir_func(m, sym, IR_EXTERNAL, sig, NULL) : NULL;
}

/* Returns Word status: 0 = non-native (slow path), 1 = native miss,
 * (bucket << 2) | 2 = native hit (value stored directly to out_val_rp). */
static IrFunc *get_or_make_dict_get_helper(IrModule *m, const Ty *val_ty, IrFunc *hash_fn,
                                           uint32_t key_bytes, bool is_class_val) {
    const Ty *word_ty = ty_builtin(m->cx, "Word");
    const Ty *raw_ty = ty_builtin(m->cx, "RawPointer");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");

    uint64_t h = hash_ty(hash_cstr(UINT64_C(0xcbf29ce484222325), "dict_get_p"), val_ty);
    h = (h * UINT64_C(1099511628211)) ^ ((uint64_t)key_bytes | ((uint64_t)is_class_val << 8));
    char *sym = one_printf(m->cx->arena, "__rapidc_dict_try_get_%016llx", (unsigned long long)h);
    IrFunc *fn = ir_find_func(m, sym);
    if (fn) return fn->refused ? NULL : fn;
    IrFunc *retain_fn = is_class_val ? get_or_make_rc_fn(m, "swift_retain", true) : NULL;
    if (is_class_val && !retain_fn) return NULL;

    IrSlotTy params[3] = {
        {.ty = word_ty, .conv = IR_IN_TRIVIAL},
        {.ty = word_ty, .conv = IR_IN_TRIVIAL},
        {.ty = raw_ty, .conv = IR_IN_TRIVIAL},
    };
    IrSlotTy res = {.ty = word_ty, .conv = IR_OUT_TRIVIAL};
    IrSig s = {
        .rep = IR_REP_THIN,
        .params = params, .param_count = 3,
        .results = &res, .result_count = 1,
    };
    const IrSig *sig = ir_sig(m->cx, &s);
    if (!sig) return NULL;
    fn = ir_func(m, sym, IR_PRIVATE, sig, NULL);
    if (!fn) return NULL;
    fn->stage = IR_CANONICAL;
    fn->is_declaration = false;

    IrB cb = {.m = m, .f = fn, .block = NULL};
    IrBlock *bb0 = irb_block(&cb);
    IrBlock *bb_slow = irb_block(&cb);
    IrBlock *bb_nat = irb_block(&cb);
    IrBlock *bb_do_probe = irb_block(&cb);
    IrBlock *bb_found = irb_block(&cb);
    IrBlock *bb_miss = irb_block(&cb);
    IrBlock *bb_empty_miss = irb_block(&cb);

    IrValue *bits = irb_param(&cb, bb0, word_ty, false, IR_NONE);
    IrValue *key_w = irb_param(&cb, bb0, word_ty, false, IR_NONE);
    IrValue *out_val_rp = irb_param(&cb, bb0, raw_ty, false, IR_NONE);
    IrValue *found_b = irb_param(&cb, bb_found, word_ty, false, IR_NONE);
    IrValue *miss_b = irb_param(&cb, bb_miss, word_ty, false, IR_NONE);
    (void)miss_b;

    irb_at(&cb, bb0);
    IrValue *is_bad = emit_dict_nonnative_check(&cb, bits);
    irb_cond_br(&cb, is_bad, bb_slow, bb_nat);

    irb_at(&cb, bb_slow);
    irb_return(&cb, emit_word_lit(&cb, 0));

    irb_at(&cb, bb_nat);
    IrValue *base_w = emit_word_bin(&cb, "and_Word", bits,
                                    emit_word_lit(&cb, SPEC_BRIDGE_ADDR_MASK), word_ty);
    IrValue *base_ptr = irb_inst(&cb, IR_BUILTIN_OP, &base_w, 1,
                                 &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")},
                                 &raw_ty, 1)->results[0];
    IrValue *cnt_a = emit_dict_field_addr(&cb, base_ptr, SPEC_DICT_COUNT_OFFSET, word_ty);
    IrValue *cnt = irb_inst(&cb, IR_LOAD_OP, &cnt_a, 1,
                            &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *zero = emit_word_lit(&cb, 0);
    IrValue *is_empty = emit_word_bin(&cb, "cmp_eq_Word", cnt, zero, i1_ty);
    irb_cond_br(&cb, is_empty, bb_empty_miss, bb_do_probe);

    irb_at(&cb, bb_empty_miss);
    irb_br(&cb, bb_miss, &zero, 1);

    irb_at(&cb, bb_do_probe);
    emit_dict_probe_w(&cb, hash_fn, base_w, key_w, key_bytes, bb_found, bb_miss, NULL, NULL);

    irb_at(&cb, bb_found);
    IrValue *vals_rp_a = emit_dict_field_addr(&cb, base_ptr, SPEC_DICT_VALUES_OFFSET, raw_ty);
    IrValue *vals_rp = irb_inst(&cb, IR_LOAD_OP, &vals_rp_a, 1,
                                &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    const Ty *slot_ty = is_class_val ? word_ty : val_ty;
    IrValue *vals_addr = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &vals_rp, 1,
                                  &(IrAttrs){.ty = slot_ty}, NULL, 0)->results[0];
    IrValue *v_ops[2] = {vals_addr, found_b};
    IrValue *v_slot = irb_inst(&cb, IR_INDEX_ADDR_OP, v_ops, 2, NULL, NULL, 0)->results[0];
    IrValue *val = irb_inst(&cb, IR_LOAD_OP, &v_slot, 1,
                            &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    if (is_class_val) {
        IrValue *obj_rp = irb_inst(&cb, IR_BUILTIN_OP, &val, 1,
                                   &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")}, &raw_ty, 1)->results[0];
        IrValue *rfref = irb_func_ref(&cb, retain_fn);
        IrValue *rops[2] = {rfref, obj_rp};
        (void)irb_inst(&cb, IR_APPLY_OP, rops, 2, NULL, NULL, 0);
    }
    IrValue *out_val_addr = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &out_val_rp, 1,
                                     &(IrAttrs){.ty = slot_ty}, NULL, 0)->results[0];
    IrValue *sops[2] = {val, out_val_addr};
    (void)irb_inst(&cb, IR_STORE_OP, sops, 2, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
    IrValue *packed = emit_word_bin(&cb, "or_Word",
                                    emit_word_bin(&cb, "shl_Word", found_b, emit_word_lit(&cb, 2), word_ty),
                                    emit_word_lit(&cb, 2), word_ty);
    irb_return(&cb, packed);

    irb_at(&cb, bb_miss);
    irb_return(&cb, emit_word_lit(&cb, 1));

    ir_preds(fn);
    sink_shift_literals(fn);
    if (!ir_verify_func(m, fn)) { fn->refused = true; return NULL; }
    return fn;
}

static IrFunc *get_or_make_dict_update_at_helper(IrModule *m, const Ty *val_ty, IrFunc *uniq_fn,
                                                 bool is_class_val) {
    const Ty *word_ty = ty_builtin(m->cx, "Word");
    const Ty *raw_ty = ty_builtin(m->cx, "RawPointer");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");

    uint64_t h = hash_ty(hash_cstr(UINT64_C(0xcbf29ce484222325), "dict_upd_at"), val_ty);
    if (is_class_val) h ^= UINT64_C(0x9e3779b97f4a7c15);
    char *sym = one_printf(m->cx->arena, "__rapidc_dict_try_update_at_%016llx", (unsigned long long)h);
    IrFunc *fn = ir_find_func(m, sym);
    if (fn) return fn->refused ? NULL : fn;
    IrFunc *release_fn = is_class_val ? get_or_make_rc_fn(m, "swift_release", false) : NULL;
    if (is_class_val && !release_fn) return NULL;

    const Ty *param_val_ty = is_class_val ? word_ty : val_ty;
    IrSlotTy params[3] = {
        {.ty = word_ty, .conv = IR_IN_TRIVIAL},
        {.ty = word_ty, .conv = IR_IN_TRIVIAL},
        {.ty = param_val_ty, .conv = IR_IN_TRIVIAL},
    };
    IrSlotTy res = {.ty = i1_ty, .conv = IR_OUT_TRIVIAL};
    IrSig s = {
        .rep = IR_REP_THIN,
        .params = params, .param_count = 3,
        .results = &res, .result_count = 1,
    };
    const IrSig *sig = ir_sig(m->cx, &s);
    if (!sig) return NULL;
    fn = ir_func(m, sym, IR_PRIVATE, sig, NULL);
    if (!fn) return NULL;
    fn->stage = IR_CANONICAL;
    fn->is_declaration = false;

    IrB cb = {.m = m, .f = fn, .block = NULL};
    IrBlock *bb0 = irb_block(&cb);
    IrBlock *bb_slow = irb_block(&cb);
    IrBlock *bb_uniq = irb_block(&cb);
    IrBlock *bb_store = irb_block(&cb);

    IrValue *bits = irb_param(&cb, bb0, word_ty, false, IR_NONE);
    IrValue *bucket = irb_param(&cb, bb0, word_ty, false, IR_NONE);
    IrValue *val = irb_param(&cb, bb0, param_val_ty, false, IR_NONE);

    irb_at(&cb, bb0);
    IrValue *is_bad = emit_dict_nonnative_check(&cb, bits);
    irb_cond_br(&cb, is_bad, bb_slow, bb_uniq);

    irb_at(&cb, bb_slow);
    IrValue *f0 = irb_inst(&cb, IR_INTEGER_LITERAL_OP, NULL, 0,
                           &(IrAttrs){.ty = i1_ty, .text = sv_from_cstr("0")}, NULL, 0)->results[0];
    irb_return(&cb, f0);

    irb_at(&cb, bb_uniq);
    IrValue *base_w = emit_word_bin(&cb, "and_Word", bits,
                                    emit_word_lit(&cb, SPEC_BRIDGE_ADDR_MASK), word_ty);
    IrValue *base_ptr = irb_inst(&cb, IR_BUILTIN_OP, &base_w, 1,
                                 &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")},
                                 &raw_ty, 1)->results[0];
    IrValue *ufref = irb_func_ref(&cb, uniq_fn);
    IrValue *uops[2] = {ufref, base_ptr};
    IrValue *is_u = irb_inst(&cb, IR_APPLY_OP, uops, 2, NULL, NULL, 0)->results[0];
    irb_cond_br(&cb, is_u, bb_store, bb_slow);

    irb_at(&cb, bb_store);
    IrValue *vals_rp_a = emit_dict_field_addr(&cb, base_ptr, SPEC_DICT_VALUES_OFFSET, raw_ty);
    IrValue *vals_rp = irb_inst(&cb, IR_LOAD_OP, &vals_rp_a, 1,
                                &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *vals_addr = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &vals_rp, 1,
                                  &(IrAttrs){.ty = param_val_ty}, NULL, 0)->results[0];
    IrValue *v_ops[2] = {vals_addr, bucket};
    IrValue *v_slot = irb_inst(&cb, IR_INDEX_ADDR_OP, v_ops, 2, NULL, NULL, 0)->results[0];
    IrValue *old_w = is_class_val
        ? irb_inst(&cb, IR_LOAD_OP, &v_slot, 1,
                   &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0]
        : NULL;
    IrValue *vs_ops[2] = {val, v_slot};
    (void)irb_inst(&cb, IR_STORE_OP, vs_ops, 2, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
    if (is_class_val && old_w) {
        IrValue *old_rp = irb_inst(&cb, IR_BUILTIN_OP, &old_w, 1,
                                   &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")}, &raw_ty, 1)->results[0];
        IrValue *rfref = irb_func_ref(&cb, release_fn);
        IrValue *rops[2] = {rfref, old_rp};
        (void)irb_inst(&cb, IR_APPLY_OP, rops, 2, NULL, NULL, 0);
    }
    IrValue *t1 = irb_inst(&cb, IR_INTEGER_LITERAL_OP, NULL, 0,
                           &(IrAttrs){.ty = i1_ty, .text = sv_from_cstr("1")}, NULL, 0)->results[0];
    irb_return(&cb, t1);

    ir_preds(fn);
    sink_shift_literals(fn);
    if (!ir_verify_func(m, fn)) { fn->refused = true; return NULL; }
    return fn;
}

static IrFunc *get_or_make_dict_set_helper(IrModule *m, const Ty *val_ty, IrFunc *hash_fn,
                                           uint32_t key_bytes, bool is_class_val) {
    const Ty *word_ty = ty_builtin(m->cx, "Word");
    const Ty *raw_ty = ty_builtin(m->cx, "RawPointer");
    const Ty *bridge_ty = ty_builtin(m->cx, "BridgeObject");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");

    uint64_t h = hash_ty(hash_cstr(UINT64_C(0xcbf29ce484222325), "dict_set"), val_ty);
    h = (h * UINT64_C(1099511628211)) ^ ((uint64_t)key_bytes | ((uint64_t)is_class_val << 8));
    char *sym = one_printf(m->cx->arena, "__rapidc_dict_try_set_%016llx", (unsigned long long)h);
    IrFunc *fn = ir_find_func(m, sym);
    if (fn) return fn->refused ? NULL : fn;
    IrFunc *release_fn = is_class_val ? get_or_make_rc_fn(m, "swift_release", false) : NULL;
    if (is_class_val && !release_fn) return NULL;

    const Ty *param_val_ty = is_class_val ? word_ty : val_ty;
    IrSlotTy params[3] = {
        {.ty = raw_ty, .conv = IR_IN_TRIVIAL},
        {.ty = word_ty, .conv = IR_IN_TRIVIAL},
        {.ty = param_val_ty, .conv = IR_IN_TRIVIAL},
    };
    IrSlotTy res = {.ty = i1_ty, .conv = IR_OUT_TRIVIAL};
    IrSig s = {
        .rep = IR_REP_THIN,
        .params = params, .param_count = 3,
        .results = &res, .result_count = 1,
    };
    const IrSig *sig = ir_sig(m->cx, &s);
    if (!sig) return NULL;
    fn = ir_func(m, sym, IR_PRIVATE, sig, NULL);
    if (!fn) return NULL;
    fn->stage = IR_CANONICAL;
    fn->is_declaration = false;

    IrB cb = {.m = m, .f = fn, .block = NULL};
    IrBlock *bb0 = irb_block(&cb);
    IrBlock *bb_slow = irb_block(&cb);
    IrBlock *bb_chk_uniq = irb_block(&cb);
    IrBlock *bb_nat = irb_block(&cb);
    IrBlock *bb_found = irb_block(&cb);
    IrBlock *bb_miss = irb_block(&cb);
    IrBlock *bb_insert = irb_block(&cb);

    IrValue *raw_rp = irb_param(&cb, bb0, raw_ty, false, IR_NONE);
    IrValue *key_w = irb_param(&cb, bb0, word_ty, false, IR_NONE);
    IrValue *val = irb_param(&cb, bb0, param_val_ty, false, IR_NONE);
    IrValue *found_b = irb_param(&cb, bb_found, word_ty, false, IR_NONE);
    IrValue *miss_b = irb_param(&cb, bb_miss, word_ty, false, IR_NONE);

    irb_at(&cb, bb0);
    IrValue *raw_addr = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &raw_rp, 1,
                                 &(IrAttrs){.ty = bridge_ty}, NULL, 0)->results[0];
    IrValue *bits = emit_load_bridge_bits_from_addr(&cb, raw_addr);
    IrValue *is_bad = emit_dict_nonnative_check(&cb, bits);
    irb_cond_br(&cb, is_bad, bb_slow, bb_chk_uniq);

    irb_at(&cb, bb_slow);
    IrValue *f0 = irb_inst(&cb, IR_INTEGER_LITERAL_OP, NULL, 0,
                           &(IrAttrs){.ty = i1_ty, .text = sv_from_cstr("0")}, NULL, 0)->results[0];
    irb_return(&cb, f0);

    irb_at(&cb, bb_chk_uniq);
    IrValue *base_w = emit_word_bin(&cb, "and_Word", bits,
                                    emit_word_lit(&cb, SPEC_BRIDGE_ADDR_MASK), word_ty);
    IrValue *base_ptr = irb_inst(&cb, IR_BUILTIN_OP, &base_w, 1,
                                 &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")},
                                 &raw_ty, 1)->results[0];
    IrFunc *uniq_fn = get_or_make_is_unique_native(m);
    IrValue *is_u = NULL;
    if (uniq_fn) {
        IrValue *ufref = irb_func_ref(&cb, uniq_fn);
        IrValue *uops[2] = {ufref, base_ptr};
        is_u = irb_inst(&cb, IR_APPLY_OP, uops, 2, NULL, NULL, 0)->results[0];
    } else {
        is_u = irb_inst(&cb, IR_IS_UNIQUE_OP, &raw_addr, 1, NULL, NULL, 0)->results[0];
    }
    irb_cond_br(&cb, is_u, bb_nat, bb_slow);

    irb_at(&cb, bb_nat);
    IrValue *bitmap_w = NULL, *keys_w = NULL;
    emit_dict_probe_w(&cb, hash_fn, base_w, key_w, key_bytes, bb_found, bb_miss, &bitmap_w, &keys_w);

    irb_at(&cb, bb_found);
    IrValue *vals_rp_a = emit_dict_field_addr(&cb, base_ptr, SPEC_DICT_VALUES_OFFSET, raw_ty);
    IrValue *vals_rp = irb_inst(&cb, IR_LOAD_OP, &vals_rp_a, 1,
                                &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *vals_addr = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &vals_rp, 1,
                                  &(IrAttrs){.ty = param_val_ty}, NULL, 0)->results[0];
    IrValue *v_ops[2] = {vals_addr, found_b};
    IrValue *v_slot = irb_inst(&cb, IR_INDEX_ADDR_OP, v_ops, 2, NULL, NULL, 0)->results[0];
    IrValue *old_w = is_class_val
        ? irb_inst(&cb, IR_LOAD_OP, &v_slot, 1,
                   &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0]
        : NULL;
    IrValue *vs_ops[2] = {val, v_slot};
    (void)irb_inst(&cb, IR_STORE_OP, vs_ops, 2, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
    if (is_class_val && old_w) {
        IrValue *old_rp = irb_inst(&cb, IR_BUILTIN_OP, &old_w, 1,
                                   &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")}, &raw_ty, 1)->results[0];
        IrValue *rfref = irb_func_ref(&cb, release_fn);
        IrValue *rops[2] = {rfref, old_rp};
        (void)irb_inst(&cb, IR_APPLY_OP, rops, 2, NULL, NULL, 0);
    }
    IrValue *t1 = irb_inst(&cb, IR_INTEGER_LITERAL_OP, NULL, 0,
                           &(IrAttrs){.ty = i1_ty, .text = sv_from_cstr("1")}, NULL, 0)->results[0];
    irb_return(&cb, t1);

    irb_at(&cb, bb_miss);
    IrValue *cnt_a = emit_dict_field_addr(&cb, base_ptr, SPEC_DICT_COUNT_OFFSET, word_ty);
    IrValue *cnt = irb_inst(&cb, IR_LOAD_OP, &cnt_a, 1,
                            &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *cap_a = emit_dict_field_addr(&cb, base_ptr, SPEC_DICT_CAP_OFFSET, word_ty);
    IrValue *cap = irb_inst(&cb, IR_LOAD_OP, &cap_a, 1,
                            &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *has_cap = emit_word_bin(&cb, "cmp_slt_Word", cnt, cap, i1_ty);
    irb_cond_br(&cb, has_cap, bb_insert, bb_slow);

    irb_at(&cb, bb_insert);
    IrValue *one = emit_word_lit(&cb, 1);
    IrValue *w_off = emit_word_bin(&cb, "shl_Word",
                                   emit_word_bin(&cb, "lshr_Word", miss_b, emit_word_lit(&cb, 6), word_ty),
                                   emit_word_lit(&cb, 3), word_ty);
    IrValue *w_addr_w = emit_word_bin(&cb, "add_Word", bitmap_w, w_off, word_ty);
    IrValue *w_rp = irb_inst(&cb, IR_BUILTIN_OP, &w_addr_w, 1,
                             &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")}, &raw_ty, 1)->results[0];
    IrValue *w_addr = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &w_rp, 1,
                               &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
    IrValue *word = irb_inst(&cb, IR_LOAD_OP, &w_addr, 1,
                             &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *b_idx = emit_word_bin(&cb, "and_Word", miss_b, emit_word_lit(&cb, 63), word_ty);
    IrValue *nword = emit_word_bin(&cb, "or_Word", word,
                                   emit_word_bin(&cb, "shl_Word", one, b_idx, word_ty), word_ty);
    IrValue *ws_ops[2] = {nword, w_addr};
    (void)irb_inst(&cb, IR_STORE_OP, ws_ops, 2, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);

    emit_dict_store_key_w(&cb, keys_w, miss_b, key_w, key_bytes);

    IrValue *iv_rp_a = emit_dict_field_addr(&cb, base_ptr, SPEC_DICT_VALUES_OFFSET, raw_ty);
    IrValue *iv_rp = irb_inst(&cb, IR_LOAD_OP, &iv_rp_a, 1,
                              &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *iv_addr = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &iv_rp, 1,
                                  &(IrAttrs){.ty = param_val_ty}, NULL, 0)->results[0];
    IrValue *iv_ops[2] = {iv_addr, miss_b};
    IrValue *iv_slot = irb_inst(&cb, IR_INDEX_ADDR_OP, iv_ops, 2, NULL, NULL, 0)->results[0];
    IrValue *ivs_ops[2] = {val, iv_slot};
    (void)irb_inst(&cb, IR_STORE_OP, ivs_ops, 2, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);

    IrValue *ncnt = emit_word_bin(&cb, "add_Word", cnt, one, word_ty);
    IrValue *cs_ops[2] = {ncnt, cnt_a};
    (void)irb_inst(&cb, IR_STORE_OP, cs_ops, 2, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
    IrValue *t2 = irb_inst(&cb, IR_INTEGER_LITERAL_OP, NULL, 0,
                           &(IrAttrs){.ty = i1_ty, .text = sv_from_cstr("1")}, NULL, 0)->results[0];
    irb_return(&cb, t2);

    ir_preds(fn);
    sink_shift_literals(fn);
    if (!ir_verify_func(m, fn)) { fn->refused = true; return NULL; }
    return fn;
}

static bool try_specialize_dict_get(IrModule *m, IrFunc *f, IrInst *call, Arena *arena,
                                    IrInst **slow_call_out) {
    if (call->at.flags & IR_F_IMPLICIT) return false;
    bool is_ind = (call->result_count == 0 && call->operand_count == 4);
    bool is_dir = (call->result_count == 1 && call->operand_count == 3);
    if (!is_ind && !is_dir) return false;
    const Substs *subs = call->at.subs;
    if (!subs || !subs->sig || subs->sig->param_count != 2) return false;
    const Ty *key_ty = subs->types[0];
    const Ty *val_ty = subs->types[1];
    const Dcl *key_field = NULL;
    uint32_t key_bytes = 0;
    if (!is_hasher_int_key(m, key_ty, &key_field, &key_bytes)) return false;
    bool is_triv_val = is_trivial_fixed_ty(m, val_ty, f->generics);
    bool is_class_val = !is_triv_val && is_native_class_ref_ty(m, val_ty, f->generics);
    if (!is_triv_val && !is_class_val) return false;

    IrValue *out_opt_addr = is_ind ? call->operands[1] : NULL;
    IrValue *key_arg = call->operands[is_ind ? 2 : 1];
    IrValue *self_dict = call->operands[is_ind ? 3 : 2];
    const Ty *opt_ty = is_ind ? out_opt_addr->ty : call->results[0]->ty;
    const Ty *wrapped_ty = NULL;
    if (!is_swift_optional(opt_ty, &wrapped_ty) || wrapped_ty != val_ty) return false;
    if (is_ind && !out_opt_addr->is_addr) return false;
    if (is_class_val && is_dir && call->results[0]->own != IR_OWNED) return false;
    if (!is_swift_dict(self_dict->ty, NULL, NULL)) return false;
    if (!self_dict->is_addr && self_dict->own == IR_OWNED) return false;
    if (!can_extract_array_raw_bits(m, self_dict->ty)) return false;
    if (is_dir && is_value_scope_pinned(m, f, call->results[0])) return false;

    const Dcl *some_decl = NULL, *none_decl = NULL;
    if (!get_optional_cases(m, &some_decl, &none_decl)) return false;
    IrFunc *hash_fn = get_or_make_hasher_hash(m);
    if (!hash_fn) return false;
    IrFunc *helper = get_or_make_dict_get_helper(m, val_ty, hash_fn, key_bytes, is_class_val);
    if (!helper) return false;

    const Ty *word_ty = ty_builtin(m->cx, "Word");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");

    IrBlock *entry_bb = call->block;
    IrB cb = {.m = m, .f = f, .block = entry_bb, .loc = call->loc, .scope = call->scope};
    IrBlock *bb_slow = irb_block(&cb);
    IrBlock *bb_nat = irb_block(&cb);
    IrBlock *bb_hit = irb_block(&cb);
    IrBlock *bb_miss = irb_block(&cb);
    IrBlock *bb_join = irb_block(&cb);
    IrOwn res_own = is_dir ? call->results[0]->own : IR_NONE;
    IrValue *join_res = is_dir ? irb_param(&cb, bb_join, opt_ty, false, res_own) : NULL;

    if (is_dir) replace_value_and_scopes(f, arena, call->results[0], join_res);
    split_block_after(f, call, bb_join);

    irb_at(&cb, entry_bb);
    IrValue *bits = NULL;
    if (self_dict->is_addr) {
        IrValue *raw_addr = emit_bridge_raw_addr(&cb, self_dict);
        if (!raw_addr) { f->refused = true; return false; }
        bits = emit_load_bridge_bits_from_addr(&cb, raw_addr);
    } else {
        bits = emit_array_raw_bits(&cb, self_dict);
    }
    if (!bits) { f->refused = true; return false; }
    IrValue *key_val = key_arg->is_addr
        ? irb_inst(&cb, IR_LOAD_OP, &key_arg, 1,
                   &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0]
        : key_arg;
    IrValue *key_w = emit_extract_key_word_b(&cb, key_val, key_field, key_bytes);
    IrValue *tmp_val = irb_inst(&cb, IR_ALLOC_STACK_OP, NULL, 0,
                                &(IrAttrs){.ty = val_ty}, NULL, 0)->results[0];
    IrValue *tmp_val_rp = irb_inst(&cb, IR_ADDRESS_TO_POINTER_OP, &tmp_val, 1, NULL, NULL, 0)->results[0];
    IrValue *fref = irb_func_ref(&cb, helper);
    IrValue *hops[4] = {fref, bits, key_w, tmp_val_rp};
    IrValue *packed = irb_inst(&cb, IR_APPLY_OP, hops, 4, NULL, NULL, 0)->results[0];
    IrValue *is_slow = emit_word_bin(&cb, "cmp_eq_Word", packed, emit_word_lit(&cb, 0), i1_ty);
    irb_cond_br(&cb, is_slow, bb_slow, bb_nat);

    irb_at(&cb, bb_nat);
    IrValue *is_hit = emit_word_bin(&cb, "cmp_ne_Word", packed, emit_word_lit(&cb, 1), i1_ty);
    irb_cond_br(&cb, is_hit, bb_hit, bb_miss);

    irb_at(&cb, bb_hit);
    uint32_t ld_flags = is_class_val ? IR_F_TAKE : IR_F_TRIVIAL;
    uint32_t st_flags = is_class_val ? IR_F_INIT : IR_F_TRIVIAL;
    IrValue *val = irb_inst(&cb, IR_LOAD_OP, &tmp_val, 1,
                            &(IrAttrs){.flags = ld_flags}, NULL, 0)->results[0];
    (void)irb_inst(&cb, IR_DEALLOC_STACK_OP, &tmp_val, 1, NULL, NULL, 0);
    IrValue *some_v = irb_inst(&cb, IR_ENUM_OP, &val, 1,
                               &(IrAttrs){.ty = opt_ty, .decl = some_decl}, NULL, 0)->results[0];
    if (is_dir) {
        irb_br(&cb, bb_join, &some_v, 1);
    } else {
        IrValue *sops[2] = {some_v, out_opt_addr};
        (void)irb_inst(&cb, IR_STORE_OP, sops, 2, &(IrAttrs){.flags = st_flags}, NULL, 0);
        irb_br(&cb, bb_join, NULL, 0);
    }

    irb_at(&cb, bb_miss);
    (void)irb_inst(&cb, IR_DEALLOC_STACK_OP, &tmp_val, 1, NULL, NULL, 0);
    IrValue *none_v = irb_inst(&cb, IR_ENUM_OP, NULL, 0,
                               &(IrAttrs){.ty = opt_ty, .decl = none_decl}, NULL, 0)->results[0];
    if (is_dir) {
        irb_br(&cb, bb_join, &none_v, 1);
    } else {
        IrValue *nops[2] = {none_v, out_opt_addr};
        (void)irb_inst(&cb, IR_STORE_OP, nops, 2, &(IrAttrs){.flags = st_flags}, NULL, 0);
        irb_br(&cb, bb_join, NULL, 0);
    }

    irb_at(&cb, bb_slow);
    (void)irb_inst(&cb, IR_DEALLOC_STACK_OP, &tmp_val, 1, NULL, NULL, 0);
    IrInst *sc = NULL;
    if (!clone_call_into_block(&cb, call, &sc)) { f->refused = true; return false; }
    sc->at.flags |= IR_F_IMPLICIT;
    if (slow_call_out) *slow_call_out = sc;
    if (is_dir) irb_br(&cb, bb_join, &sc->results[0], 1);
    else irb_br(&cb, bb_join, NULL, 0);

    (void)word_ty;
    for (uint32_t n = 0; n < call->operand_count; n++) call->operands[n]->uses--;
    ir_preds(f);
    return true;
}

static const IrValue *peel_dict_addr(const IrValue *v) {
    for (int d = 0; d < 4 && v && v->def; d++) {
        if (v->def->op == IR_BEGIN_ACCESS_OP || v->def->op == IR_END_ACCESS_OP ||
            v->def->op == IR_COPY_VALUE_OP || v->def->op == IR_MOVE_VALUE_OP) {
            v = v->def->operands[0];
            continue;
        }
        break;
    }
    return v;
}

static const IrValue *peel_dict_key_src(const IrFunc *f, const IrValue *v) {
    /* Only peel lossless identity wrappers (never arbitrary builtins or
     * multi-field struct extracts, which change the key value). */
    for (int d = 0; d < 8 && v && v->def; d++) {
        if (v->def->op == IR_COPY_VALUE_OP || v->def->op == IR_MOVE_VALUE_OP ||
            v->def->op == IR_BEGIN_ACCESS_OP) {
            v = v->def->operands[0];
            continue;
        }
        if (v->def->op == IR_STRUCT_EXTRACT_OP && v->def->operand_count == 1 &&
            is_swift_nominal(v->def->operands[0]->ty, "Int")) {
            v = v->def->operands[0];
            continue;
        }
        if (f && v->is_addr && v->def->op == IR_ALLOC_STACK_OP && v->def->block) {
            const IrInst *found_st = NULL;
            uint32_t st_count = 0;
            bool escaped = false;
            for (uint32_t b = 0; b < f->blocks.count && !escaped; b++) {
                for (const IrInst *si = f->blocks.items[b]->first; si; si = si->next) {
                    if (si->op == IR_STORE_OP && si->operand_count == 2 &&
                        peel_dict_addr(si->operands[1]) == v) {
                        found_st = si;
                        st_count++;
                    } else {
                        for (uint32_t k = 0; k < si->operand_count; k++) {
                            if (peel_dict_addr(si->operands[k]) != v) continue;
                            bool ok = (si->op == IR_LOAD_OP && k == 0) ||
                                      (si->op == IR_BEGIN_ACCESS_OP && k == 0) ||
                                      (si->op == IR_END_ACCESS_OP && k == 0) ||
                                      (si->op == IR_DEALLOC_STACK_OP && k == 0) ||
                                      (si->op == IR_APPLY_OP && k >= 1);
                            if (!ok) { escaped = true; break; }
                        }
                    }
                }
            }
            if (!escaped && st_count == 1 && found_st && found_st->block == v->def->block) {
                v = found_st->operands[0];
                continue;
            }
        }
        break;
    }
    return v;
}

static bool is_dict_get_diamond_branch_clean(const IrBlock *pr, const IrValue *want_dict) {
    for (const IrInst *i = pr->first; i; i = i->next) {
        if (i->op == IR_APPLY_OP) {
            const IrValue *cv = i->operand_count ? i->operands[0] : NULL;
            if (!cv || !cv->def || cv->def->op != IR_FUNCTION_REF_OP || !cv->def->at.func ||
                !cv->def->at.func->symbol || strcmp(cv->def->at.func->symbol, k_sym_dict_get) != 0) {
                return false;
            }
        } else if (i->op == IR_COPY_ADDR_OP) {
            return false;
        } else if (i->op == IR_STORE_OP && i->operand_count == 2 &&
                   peel_dict_addr(i->operands[1]) == want_dict) {
            return false;
        }
    }
    return true;
}

static const IrBlock *step_past_dict_get_diamond(const IrBlock *join_bb, const IrValue *want_dict) {
    /* Try walking up through a diamond {bb_hit, bb_miss, bb_slow} created by
     * try_specialize_dict_get to locate its single entry block. */
    if (!join_bb || join_bb->preds.count < 2 || join_bb->preds.count > 3) return NULL;
    const IrBlock *entry = NULL;
    for (uint32_t p = 0; p < join_bb->preds.count; p++) {
        const IrBlock *pr = join_bb->preds.items[p];
        if (!pr || pr->preds.count != 1) return NULL;
        if (!is_dict_get_diamond_branch_clean(pr, want_dict)) return NULL;
        const IrBlock *gp = pr->preds.items[0];
        if (!gp) return NULL;
        /* bb_hit / bb_miss have parent bb_nat whose parent is bb_entry; bb_slow has parent bb_entry. */
        const IrBlock *cand = NULL;
        if (gp->last && gp->last->op == IR_COND_BR_OP && gp->last->operand_count == 1 &&
            gp->last->operands[0]->def && gp->last->operands[0]->def->op == IR_BUILTIN_OP &&
            sv_eq_cstr(gp->last->operands[0]->def->at.text, "cmp_ne_Word")) {
            cand = (gp->preds.count == 1) ? gp->preds.items[0] : NULL;
        } else {
            cand = gp;
        }
        if (!cand) return NULL;
        if (!entry) entry = cand;
        else if (entry != cand) return NULL;
    }
    return entry;
}

static bool is_pure_value_call(const IrInst *i, const IrValue *want_dict) {
    if (i->op != IR_APPLY_OP || !i->operand_count) return false;
    const IrValue *cv = i->operands[0];
    if (!cv || !cv->def || cv->def->op != IR_FUNCTION_REF_OP || !cv->def->at.func ||
        !cv->def->at.func->symbol) {
        return false;
    }
    for (uint32_t k = 1; k < i->operand_count; k++) {
        if (peel_dict_addr(i->operands[k]) == want_dict) return false;
    }
    const char *sym = cv->def->at.func->symbol;
    if (is_known_pure_stdlib_sym(sym)) return true;
    static const char *const k_pure_syms[] = {
        "$sSi22_builtinIntegerLiteralSiBI_tcfC",
        "$ss17FixedWidthIntegerPsE2apoiyxx_xtFZ",
        "$ss17FixedWidthIntegerPsE2asoiyxx_xtFZ",
        "$ss17FixedWidthIntegerPsE2amoiyxx_xtFZ",
        "$ss17FixedWidthIntegerPsE3apoiyxx_xtFZ",
        "$ss17FixedWidthIntegerPsE3asoiyxx_xtFZ",
        "$ss17FixedWidthIntegerPsE3amoiyxx_xtFZ",
        "$sSi1aoiyS2i_SitFZ", "$sSi1ooiyS2i_SitFZ", "$sSi1xoiyS2i_SitFZ",
        "$sSi1poiyS2i_SitFZ", "$sSi1soiyS2i_SitFZ", "$sSi1moiyS2i_SitFZ",
        "$sSi2eeoiySbSi_SitFZ", "$sSi2neoiySbSi_SitFZ",
        "$sSi1loiySbSi_SitFZ", "$sSi2leoiySbSi_SitFZ",
        "$sSi1goiySbSi_SitFZ", "$sSi2geoiySbSi_SitFZ",
        "$sSi3aggoiyS2i_SitFZ", "$sSi3alloiyS2i_SitFZ",
    };
    for (size_t p = 0; p < sizeof(k_pure_syms) / sizeof(k_pure_syms[0]); p++) {
        if (strcmp(sym, k_pure_syms[p]) == 0) return true;
    }
    return false;
}

/* Finds a dominating `__rapidc_dict_try_get_*` hit call in an ancestor block
 * with the same key and dict address and zero intervening mutations/calls
 * that could invalidate the bucket index. */
static bool find_prior_dict_hit(const IrFunc *f, const IrBlock *start_bb, const IrInst *start_before,
                                const IrValue *dict_addr, const IrValue *key_w,
                                IrValue **bucket_out) {
    const IrValue *want_dict = peel_dict_addr(dict_addr);
    const IrValue *want_key = peel_dict_key_src(f, key_w);
    const IrBlock *cur = start_bb;
    const IrInst *stop = start_before;
    for (int depth = 0; depth < 12 && cur; depth++) {
        for (const IrInst *i = stop ? stop->prev : cur->last; i; i = i->prev) {
            if (i->op == IR_APPLY_OP && i->operand_count == 4 && i->result_count == 1 &&
                i->operands[0]->def && i->operands[0]->def->op == IR_FUNCTION_REF_OP &&
                i->operands[0]->def->at.func && i->operands[0]->def->at.func->symbol &&
                strncmp(i->operands[0]->def->at.func->symbol, "__rapidc_dict_try_get_", 22) == 0) {
                const IrValue *got_key = peel_dict_key_src(f, i->operands[2]);
                if (i->operands[2] == key_w || (want_key && got_key == want_key)) {
                    const IrValue *pb = i->operands[1];
                    bool same_dict = false;
                    for (int bd = 0; bd < 10 && pb && pb->def; bd++) {
                        if (pb->def->op == IR_STRUCT_EXTRACT_OP || pb->def->op == IR_BUILTIN_OP ||
                            pb->def->op == IR_BEGIN_ACCESS_OP || pb->def->op == IR_STRUCT_ELEMENT_ADDR_OP ||
                            pb->def->op == IR_ADDRESS_TO_POINTER_OP || pb->def->op == IR_POINTER_TO_ADDRESS_OP ||
                            pb->def->op == IR_COPY_VALUE_OP || pb->def->op == IR_MOVE_VALUE_OP) {
                            pb = pb->def->operands[0];
                            continue;
                        }
                        if (pb->def->op == IR_LOAD_OP || pb->def->op == IR_LOAD_BORROW_OP) {
                            if (peel_dict_addr(pb->def->operands[0]) == want_dict) {
                                same_dict = true;
                                break;
                            }
                            pb = pb->def->operands[0];
                            continue;
                        }
                        break;
                    }
                    if (same_dict) {
                        *bucket_out = i->results[0];
                        return true;
                    }
                }
            }
            /* Any non-pure call, indirect/coro call, or store that could mutate
             * dict storage or key slot invalidates the cached bucket index. */
            if ((i->op == IR_APPLY_OP && !is_pure_value_call(i, want_dict)) ||
                i->op == IR_TRY_APPLY_OP || i->op == IR_BEGIN_APPLY_OP ||
                i->op == IR_COPY_ADDR_OP || i->op == IR_DESTROY_ADDR_OP ||
                i->op == IR_STORE_BORROW_OP ||
                (i->op == IR_STORE_OP && i->operand_count == 2 &&
                 (peel_dict_addr(i->operands[1]) == want_dict ||
                  (want_key && want_key->is_addr && peel_dict_addr(i->operands[1]) == want_key)))) {
                return false;
            }
        }
        if (cur->preds.count == 1) {
            cur = cur->preds.items[0];
        } else {
            cur = step_past_dict_get_diamond(cur, want_dict);
        }
        stop = NULL;
    }
    return false;
}

static bool try_specialize_dict_set(IrModule *m, IrFunc *f, IrInst *call, Arena *arena,
                                    IrInst **slow_call_out) {
    (void)arena;
    if (call->at.flags & IR_F_IMPLICIT) return false;
    if (call->result_count != 0 || call->operand_count != 4) return false;
    const Substs *subs = call->at.subs;
    if (!subs || !subs->sig || subs->sig->param_count != 2) return false;
    const Ty *key_ty = subs->types[0];
    const Ty *val_ty = subs->types[1];
    const Dcl *key_field = NULL;
    uint32_t key_bytes = 0;
    if (!is_hasher_int_key(m, key_ty, &key_field, &key_bytes)) return false;
    bool is_triv_val = is_trivial_fixed_ty(m, val_ty, f->generics);
    bool is_class_val = !is_triv_val && is_native_class_ref_ty(m, val_ty, f->generics);
    if (!is_triv_val && !is_class_val) return false;

    IrValue *new_opt_arg = call->operands[1];
    IrValue *key_arg = call->operands[2];
    IrValue *self_dict_addr = call->operands[3];
    const Ty *wrapped_ty = NULL;
    if (!is_swift_optional(new_opt_arg->ty, &wrapped_ty) || wrapped_ty != val_ty) return false;
    if (!self_dict_addr->is_addr || !is_swift_dict(self_dict_addr->ty, NULL, NULL)) return false;
    if (!can_extract_array_raw_bits(m, self_dict_addr->ty)) return false;
    if (is_class_val) {
        if (!new_opt_arg->is_addr) return false;
        const TlInfo *oi = tl_info(m->cx, new_opt_arg->ty, f->generics);
        if (!oi || !oi->fixed || oi->size != 8) return false;
    } else if (!new_opt_arg->is_addr && new_opt_arg->own != IR_NONE) {
        return false;
    }

    const Dcl *some_decl = NULL, *none_decl = NULL;
    if (!get_optional_cases(m, &some_decl, &none_decl)) return false;
    IrFunc *hash_fn = get_or_make_hasher_hash(m);
    if (!hash_fn) return false;
    IrFunc *helper = get_or_make_dict_set_helper(m, val_ty, hash_fn, key_bytes, is_class_val);
    if (!helper) return false;

    const Ty *word_ty = ty_builtin(m->cx, "Word");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    IrBlock *entry_bb = call->block;
    IrValue *prior_packed = NULL;
    IrFunc *uniq_fn = get_or_make_is_unique_native(m);
    if (uniq_fn) {
        (void)find_prior_dict_hit(f, entry_bb, call, self_dict_addr, key_arg, &prior_packed);
    }

    IrB cb = {.m = m, .f = f, .block = entry_bb, .loc = call->loc, .scope = call->scope};
    IrBlock *bb_slow = irb_block(&cb);
    IrBlock *bb_has_val = irb_block(&cb);
    IrBlock *bb_join = irb_block(&cb);
    const Ty *val_param_ty = is_class_val ? word_ty : val_ty;
    IrValue *val = irb_param(&cb, bb_has_val, val_param_ty, false, IR_NONE);

    split_block_after(f, call, bb_join);

    irb_at(&cb, entry_bb);
    if (is_class_val) {
        IrValue *opt_rp = irb_inst(&cb, IR_ADDRESS_TO_POINTER_OP, &new_opt_arg, 1, NULL, NULL, 0)->results[0];
        IrValue *opt_wa = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &opt_rp, 1,
                                   &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
        IrValue *opt_w = irb_inst(&cb, IR_LOAD_OP, &opt_wa, 1,
                                  &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
        IrBlock *bb_nz = irb_block(&cb);
        IrValue *is_some = emit_word_bin(&cb, "cmp_ne_Word", opt_w, emit_word_lit(&cb, 0), i1_ty);
        irb_cond_br(&cb, is_some, bb_nz, bb_slow);
        irb_at(&cb, bb_nz);
        irb_br(&cb, bb_has_val, &opt_w, 1);
    } else {
        IrValue *opt_val = new_opt_arg->is_addr
            ? irb_inst(&cb, IR_LOAD_OP, &new_opt_arg, 1,
                       &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0]
            : new_opt_arg;
        IrCase cases[2] = {{.decl = some_decl}, {.decl = none_decl}};
        IrBlock *targets[2] = {bb_has_val, bb_slow};
        irb_switch_enum(&cb, opt_val, cases, targets, 2);
    }

    irb_at(&cb, bb_has_val);
    IrValue *raw_addr = emit_bridge_raw_addr(&cb, self_dict_addr);
    if (!raw_addr) { f->refused = true; return false; }
    IrValue *key_val = key_arg->is_addr
        ? irb_inst(&cb, IR_LOAD_OP, &key_arg, 1,
                   &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0]
        : key_arg;
    IrValue *key_w = emit_extract_key_word_b(&cb, key_val, key_field, key_bytes);
    if (uniq_fn && prior_packed) {
        IrFunc *upd_fn = get_or_make_dict_update_at_helper(m, val_ty, uniq_fn, is_class_val);
        if (upd_fn) {
            IrBlock *bb_upd = irb_block(&cb);
            IrBlock *bb_full = irb_block(&cb);
            IrValue *is_hit = emit_word_bin(&cb, "cmp_ugt_Word", prior_packed, emit_word_lit(&cb, 1), i1_ty);
            irb_cond_br(&cb, is_hit, bb_upd, bb_full);

            irb_at(&cb, bb_upd);
            IrValue *bits = emit_load_bridge_bits_from_addr(&cb, raw_addr);
            IrValue *bkt = emit_word_bin(&cb, "lshr_Word", prior_packed, emit_word_lit(&cb, 2), word_ty);
            IrValue *ufref = irb_func_ref(&cb, upd_fn);
            IrValue *uops[4] = {ufref, bits, bkt, val};
            IrValue *ok = irb_inst(&cb, IR_APPLY_OP, uops, 4, NULL, NULL, 0)->results[0];
            irb_cond_br(&cb, ok, bb_join, bb_slow);

            irb_at(&cb, bb_full);
            IrValue *raw_rp = irb_inst(&cb, IR_ADDRESS_TO_POINTER_OP, &raw_addr, 1, NULL, NULL, 0)->results[0];
            IrValue *fref = irb_func_ref(&cb, helper);
            IrValue *hops[4] = {fref, raw_rp, key_w, val};
            IrValue *handled = irb_inst(&cb, IR_APPLY_OP, hops, 4, NULL, NULL, 0)->results[0];
            irb_cond_br(&cb, handled, bb_join, bb_slow);

            irb_at(&cb, bb_slow);
            IrInst *sc = NULL;
            if (!clone_call_into_block(&cb, call, &sc)) { f->refused = true; return false; }
            sc->at.flags |= IR_F_IMPLICIT;
            if (slow_call_out) *slow_call_out = sc;
            irb_br(&cb, bb_join, NULL, 0);

            for (uint32_t n = 0; n < call->operand_count; n++) call->operands[n]->uses--;
            ir_preds(f);
            return true;
        }
    }
    IrValue *raw_rp = irb_inst(&cb, IR_ADDRESS_TO_POINTER_OP, &raw_addr, 1, NULL, NULL, 0)->results[0];
    IrValue *fref = irb_func_ref(&cb, helper);
    IrValue *hops[4] = {fref, raw_rp, key_w, val};
    IrValue *handled = irb_inst(&cb, IR_APPLY_OP, hops, 4, NULL, NULL, 0)->results[0];
    irb_cond_br(&cb, handled, bb_join, bb_slow);

    irb_at(&cb, bb_slow);
    IrInst *sc = NULL;
    if (!clone_call_into_block(&cb, call, &sc)) { f->refused = true; return false; }
    sc->at.flags |= IR_F_IMPLICIT;
    if (slow_call_out) *slow_call_out = sc;
    irb_br(&cb, bb_join, NULL, 0);

    for (uint32_t n = 0; n < call->operand_count; n++) call->operands[n]->uses--;
    ir_preds(f);
    return true;
}

static bool is_swift_string_16(IrModule *m, const Ty *t);
static void emit_load_str_pair_at(IrB *cb, IrValue *elems_w, IrValue *bucket,
                                  IrValue **w0_out, IrValue **w1_out);
static void emit_store_str_pair_at(IrB *cb, IrValue *elems_w, IrValue *bucket,
                                   IrValue *w0, IrValue *w1);

static IrValue *emit_dict_str_is_ascii6_no_cr(IrB *cb, IrValue *w0, IrValue *w1,
                                              IrValue **len_out) {
    const Ty *word_ty = ty_builtin(cb->m->cx, "Word");
    const Ty *i1_ty = ty_builtin(cb->m->cx, "Int1");
    IrValue *top = emit_word_bin(cb, "and_Word", w1,
                                 emit_word_lit(cb, UINT64_C(0xF000000000000000)), word_ty);
    IrValue *is_sa = emit_word_bin(cb, "cmp_eq_Word", top,
                                   emit_word_lit(cb, UINT64_C(0xE000000000000000)), i1_ty);
    IrValue *len = emit_word_bin(cb, "and_Word",
                                 emit_word_bin(cb, "lshr_Word", w1, emit_word_lit(cb, 56), word_ty),
                                 emit_word_lit(cb, 0xF), word_ty);
    if (len_out) *len_out = len;
    IrValue *le6 = emit_word_bin(cb, "cmp_ule_Word", len, emit_word_lit(cb, 6), i1_ty);
    IrValue *ascii = emit_word_bin(cb, "cmp_eq_Word",
                                   emit_word_bin(cb, "and_Word", w0,
                                                 emit_word_lit(cb, UINT64_C(0x8080808080808080)), word_ty),
                                   emit_word_lit(cb, 0), i1_ty);
    IrValue *t = emit_word_bin(cb, "xor_Word", w0,
                               emit_word_lit(cb, UINT64_C(0x0D0D0D0D0D0D0D0D)), word_ty);
    IrValue *sub = emit_word_bin(cb, "sub_Word", t,
                                 emit_word_lit(cb, UINT64_C(0x0101010101010101)), word_ty);
    IrValue *not_t = emit_word_bin(cb, "xor_Word", t, emit_word_lit(cb, UINT64_MAX), word_ty);
    IrValue *cr_bits = emit_word_bin(cb, "and_Word",
                                     emit_word_bin(cb, "and_Word", sub, not_t, word_ty),
                                     emit_word_lit(cb, UINT64_C(0x8080808080808080)), word_ty);
    IrValue *no_cr = emit_word_bin(cb, "cmp_eq_Word", cr_bits, emit_word_lit(cb, 0), i1_ty);
    IrValue *ok1 = emit_word_bin(cb, "and_Int1", is_sa, le6, i1_ty);
    IrValue *ok2 = emit_word_bin(cb, "and_Int1", ok1, ascii, i1_ty);
    return emit_word_bin(cb, "and_Int1", ok2, no_cr, i1_ty);
}

static void emit_dict_str_probe(IrB *cb, IrValue *iv0, IrValue *iv1,
                                IrValue *iv2, IrValue *iv3,
                                IrValue *mask, IrValue *bitmap_w, IrValue *keys_w,
                                IrValue *kw0, IrValue *kw1, IrValue *klen,
                                IrBlock *bb_found, IrBlock *bb_miss, IrBlock *bb_bail) {
    const Ty *word_ty = ty_builtin(cb->m->cx, "Word");
    const Ty *raw_ty = ty_builtin(cb->m->cx, "RawPointer");
    const Ty *i1_ty = ty_builtin(cb->m->cx, "Int1");

    IrValue *hash = emit_sip_hash_small6(cb, iv0, iv1, iv2, iv3, kw0, klen);
    IrValue *b0 = emit_word_bin(cb, "and_Word", hash, mask, word_ty);

    IrBlock *bb_probe = irb_block(cb);
    IrBlock *bb_chk = irb_block(cb);
    IrBlock *bb_chk_safe = irb_block(cb);
    IrBlock *bb_step = irb_block(cb);
    IrBlock *bb_empty = irb_block(cb);
    IrBlock *bb_hit = irb_block(cb);
    IrValue *b_cur = irb_param(cb, bb_probe, word_ty, false, IR_NONE);
    irb_br(cb, bb_probe, &b0, 1);

    irb_at(cb, bb_probe);
    IrValue *w_off = emit_word_bin(cb, "shl_Word",
                                   emit_word_bin(cb, "lshr_Word", b_cur, emit_word_lit(cb, 6), word_ty),
                                   emit_word_lit(cb, 3), word_ty);
    IrValue *w_addr_w = emit_word_bin(cb, "add_Word", bitmap_w, w_off, word_ty);
    IrValue *w_rp = irb_inst(cb, IR_BUILTIN_OP, &w_addr_w, 1,
                             &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")}, &raw_ty, 1)->results[0];
    IrValue *w_addr = irb_inst(cb, IR_POINTER_TO_ADDRESS_OP, &w_rp, 1,
                               &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
    IrValue *word = irb_inst(cb, IR_LOAD_OP, &w_addr, 1,
                             &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *bit_idx = emit_word_bin(cb, "and_Word", b_cur, emit_word_lit(cb, 63), word_ty);
    IrValue *bit = emit_word_bin(cb, "and_Word",
                                 emit_word_bin(cb, "lshr_Word", word, bit_idx, word_ty),
                                 emit_word_lit(cb, 1), word_ty);
    IrValue *occ = emit_word_bin(cb, "cmp_ne_Word", bit, emit_word_lit(cb, 0), i1_ty);
    irb_cond_br(cb, occ, bb_chk, bb_empty);

    irb_at(cb, bb_empty);
    irb_br(cb, bb_miss, &b_cur, 1);

    irb_at(cb, bb_chk);
    IrValue *cw0 = NULL, *cw1 = NULL;
    emit_load_str_pair_at(cb, keys_w, b_cur, &cw0, &cw1);
    IrValue *eq0 = emit_word_bin(cb, "cmp_eq_Word", cw0, kw0, i1_ty);
    IrValue *eq1 = emit_word_bin(cb, "cmp_eq_Word", cw1, kw1, i1_ty);
    IrValue *eq = emit_word_bin(cb, "and_Int1", eq0, eq1, i1_ty);
    irb_cond_br(cb, eq, bb_hit, bb_chk_safe);

    irb_at(cb, bb_chk_safe);
    IrValue *top = emit_word_bin(cb, "and_Word", cw1,
                                 emit_word_lit(cb, UINT64_C(0xF000000000000000)), word_ty);
    IrValue *is_sa = emit_word_bin(cb, "cmp_eq_Word", top,
                                   emit_word_lit(cb, UINT64_C(0xE000000000000000)), i1_ty);
    IrValue *cw1_bytes = emit_word_bin(cb, "and_Word", cw1,
                                       emit_word_lit(cb, UINT64_C(0x00FFFFFFFFFFFFFF)), word_ty);
    IrValue *non_ascii = emit_word_bin(cb, "and_Word",
                                       emit_word_bin(cb, "or_Word", cw0, cw1_bytes, word_ty),
                                       emit_word_lit(cb, UINT64_C(0x8080808080808080)), word_ty);
    IrValue *is_ascii = emit_word_bin(cb, "cmp_eq_Word", non_ascii, emit_word_lit(cb, 0), i1_ty);
    IrValue *t0 = emit_word_bin(cb, "xor_Word", cw0,
                                emit_word_lit(cb, UINT64_C(0x0D0D0D0D0D0D0D0D)), word_ty);
    IrValue *s0 = emit_word_bin(cb, "sub_Word", t0,
                                emit_word_lit(cb, UINT64_C(0x0101010101010101)), word_ty);
    IrValue *n0 = emit_word_bin(cb, "xor_Word", t0, emit_word_lit(cb, UINT64_MAX), word_ty);
    IrValue *c0 = emit_word_bin(cb, "and_Word", emit_word_bin(cb, "and_Word", s0, n0, word_ty),
                                emit_word_lit(cb, UINT64_C(0x8080808080808080)), word_ty);
    IrValue *t1 = emit_word_bin(cb, "xor_Word", cw1_bytes,
                                emit_word_lit(cb, UINT64_C(0x0D0D0D0D0D0D0D0D)), word_ty);
    IrValue *s1 = emit_word_bin(cb, "sub_Word", t1,
                                emit_word_lit(cb, UINT64_C(0x0101010101010101)), word_ty);
    IrValue *n1 = emit_word_bin(cb, "xor_Word", t1, emit_word_lit(cb, UINT64_MAX), word_ty);
    IrValue *c1 = emit_word_bin(cb, "and_Word", emit_word_bin(cb, "and_Word", s1, n1, word_ty),
                                emit_word_lit(cb, UINT64_C(0x8080808080808080)), word_ty);
    IrValue *no_cr = emit_word_bin(cb, "cmp_eq_Word",
                                   emit_word_bin(cb, "or_Word", c0, c1, word_ty),
                                   emit_word_lit(cb, 0), i1_ty);
    IrValue *safe1 = emit_word_bin(cb, "and_Int1", is_sa, is_ascii, i1_ty);
    IrValue *safe_ne = emit_word_bin(cb, "and_Int1", safe1, no_cr, i1_ty);
    irb_cond_br(cb, safe_ne, bb_step, bb_bail);

    irb_at(cb, bb_hit);
    irb_br(cb, bb_found, &b_cur, 1);

    irb_at(cb, bb_step);
    IrValue *b_next = emit_word_bin(cb, "and_Word",
                                    emit_word_bin(cb, "add_Word", b_cur, emit_word_lit(cb, 1), word_ty),
                                    mask, word_ty);
    irb_br(cb, bb_probe, &b_next, 1);
}

static IrFunc *get_or_make_dict_str_get_helper(IrModule *m, const Ty *val_ty, IrFunc *es_fn) {
    const Ty *word_ty = ty_builtin(m->cx, "Word");
    const Ty *raw_ty = ty_builtin(m->cx, "RawPointer");
    const Ty *i8_ty = ty_builtin(m->cx, "Int8");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");

    uint64_t h = hash_ty(hash_cstr(UINT64_C(0xcbf29ce484222325), "dict_str_get"), val_ty);
    char *sym = one_printf(m->cx->arena, "__rapidc_dict_str_try_get_%016llx", (unsigned long long)h);
    IrFunc *fn = ir_find_func(m, sym);
    if (fn) return fn->refused ? NULL : fn;

    IrSlotTy params[4] = {
        {.ty = word_ty, .conv = IR_IN_TRIVIAL},
        {.ty = word_ty, .conv = IR_IN_TRIVIAL},
        {.ty = word_ty, .conv = IR_IN_TRIVIAL},
        {.ty = raw_ty, .conv = IR_IN_TRIVIAL},
    };
    IrSlotTy res = {.ty = word_ty, .conv = IR_OUT_TRIVIAL};
    IrSig s = {.rep = IR_REP_THIN, .params = params, .param_count = 4, .results = &res, .result_count = 1};
    const IrSig *sig = ir_sig(m->cx, &s);
    if (!sig) return NULL;
    fn = ir_func(m, sym, IR_PRIVATE, sig, NULL);
    if (!fn) return NULL;
    fn->stage = IR_CANONICAL;
    fn->is_declaration = false;

    IrB cb = {.m = m, .f = fn, .block = NULL};
    IrBlock *bb0 = irb_block(&cb);
    IrBlock *bb_chk_key = irb_block(&cb);
    IrBlock *bb_slow = irb_block(&cb);
    IrBlock *bb_nat = irb_block(&cb);
    IrBlock *bb_do_probe = irb_block(&cb);
    IrBlock *bb_found = irb_block(&cb);
    IrBlock *bb_miss = irb_block(&cb);
    IrBlock *bb_empty_miss = irb_block(&cb);

    IrValue *bits = irb_param(&cb, bb0, word_ty, false, IR_NONE);
    IrValue *kw0 = irb_param(&cb, bb0, word_ty, false, IR_NONE);
    IrValue *kw1 = irb_param(&cb, bb0, word_ty, false, IR_NONE);
    IrValue *out_val_rp = irb_param(&cb, bb0, raw_ty, false, IR_NONE);
    IrValue *found_b = irb_param(&cb, bb_found, word_ty, false, IR_NONE);
    (void)irb_param(&cb, bb_miss, word_ty, false, IR_NONE);

    irb_at(&cb, bb0);
    IrValue *is_bad = emit_dict_nonnative_check(&cb, bits);
    irb_cond_br(&cb, is_bad, bb_slow, bb_chk_key);

    irb_at(&cb, bb_chk_key);
    IrValue *klen = NULL;
    IrValue *k_ok = emit_dict_str_is_ascii6_no_cr(&cb, kw0, kw1, &klen);
    irb_cond_br(&cb, k_ok, bb_nat, bb_slow);

    irb_at(&cb, bb_slow);
    irb_return(&cb, emit_word_lit(&cb, 0));

    irb_at(&cb, bb_nat);
    IrValue *base_w = emit_word_bin(&cb, "and_Word", bits,
                                    emit_word_lit(&cb, SPEC_BRIDGE_ADDR_MASK), word_ty);
    IrValue *base_ptr = irb_inst(&cb, IR_BUILTIN_OP, &base_w, 1,
                                 &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")},
                                 &raw_ty, 1)->results[0];
    IrValue *cnt_a = emit_dict_field_addr(&cb, base_ptr, SPEC_DICT_COUNT_OFFSET, word_ty);
    IrValue *cnt = irb_inst(&cb, IR_LOAD_OP, &cnt_a, 1,
                            &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *zero = emit_word_lit(&cb, 0);
    IrValue *is_empty = emit_word_bin(&cb, "cmp_eq_Word", cnt, zero, i1_ty);
    irb_cond_br(&cb, is_empty, bb_empty_miss, bb_do_probe);

    irb_at(&cb, bb_empty_miss);
    irb_br(&cb, bb_miss, &zero, 1);

    irb_at(&cb, bb_do_probe);
    IrValue *seed_a = emit_dict_field_addr(&cb, base_ptr, SPEC_DICT_SEED_OFFSET, word_ty);
    IrValue *seed = irb_inst(&cb, IR_LOAD_OP, &seed_a, 1,
                             &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *scale_a = emit_dict_field_addr(&cb, base_ptr, SPEC_DICT_SCALE_OFFSET, i8_ty);
    IrValue *scale8 = irb_inst(&cb, IR_LOAD_OP, &scale_a, 1,
                               &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *scale = irb_inst(&cb, IR_BUILTIN_OP, &scale8, 1,
                              &(IrAttrs){.text = sv_from_cstr("zext_Int8_Word")},
                              &word_ty, 1)->results[0];
    IrValue *neg1 = emit_word_lit(&cb, UINT64_MAX);
    IrValue *mask = emit_word_bin(&cb, "xor_Word",
                                  emit_word_bin(&cb, "shl_Word", neg1, scale, word_ty),
                                  neg1, word_ty);
    IrValue *keys_a = emit_dict_field_addr(&cb, base_ptr, SPEC_DICT_KEYS_OFFSET, word_ty);
    IrValue *keys_w = irb_inst(&cb, IR_LOAD_OP, &keys_a, 1,
                               &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *bitmap_w = emit_word_bin(&cb, "add_Word", base_w,
                                      emit_word_lit(&cb, (uint64_t)SPEC_DICT_BITMAP_OFFSET), word_ty);
    IrValue *iv0 = NULL, *iv1 = NULL, *iv2 = NULL, *iv3 = NULL;
    emit_sip_init_state(&cb, es_fn, seed, &iv0, &iv1, &iv2, &iv3);
    emit_dict_str_probe(&cb, iv0, iv1, iv2, iv3, mask, bitmap_w, keys_w,
                        kw0, kw1, klen, bb_found, bb_miss, bb_slow);

    irb_at(&cb, bb_found);
    IrValue *vals_rp_a = emit_dict_field_addr(&cb, base_ptr, SPEC_DICT_VALUES_OFFSET, raw_ty);
    IrValue *vals_rp = irb_inst(&cb, IR_LOAD_OP, &vals_rp_a, 1,
                                &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *vals_addr = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &vals_rp, 1,
                                  &(IrAttrs){.ty = val_ty}, NULL, 0)->results[0];
    IrValue *v_ops[2] = {vals_addr, found_b};
    IrValue *v_slot = irb_inst(&cb, IR_INDEX_ADDR_OP, v_ops, 2, NULL, NULL, 0)->results[0];
    IrValue *val = irb_inst(&cb, IR_LOAD_OP, &v_slot, 1,
                            &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *out_val_addr = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &out_val_rp, 1,
                                     &(IrAttrs){.ty = val_ty}, NULL, 0)->results[0];
    (void)irb_inst(&cb, IR_STORE_OP, (IrValue *[]){val, out_val_addr}, 2,
                   &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
    IrValue *packed = emit_word_bin(&cb, "or_Word",
                                    emit_word_bin(&cb, "shl_Word", found_b, emit_word_lit(&cb, 2), word_ty),
                                    emit_word_lit(&cb, 2), word_ty);
    irb_return(&cb, packed);

    irb_at(&cb, bb_miss);
    irb_return(&cb, emit_word_lit(&cb, 1));

    ir_preds(fn);
    sink_shift_literals(fn);
    if (!ir_verify_func(m, fn)) { fn->refused = true; return NULL; }
    return fn;
}

static IrFunc *get_or_make_dict_str_set_helper(IrModule *m, const Ty *val_ty, IrFunc *es_fn) {
    const Ty *word_ty = ty_builtin(m->cx, "Word");
    const Ty *raw_ty = ty_builtin(m->cx, "RawPointer");
    const Ty *bridge_ty = ty_builtin(m->cx, "BridgeObject");
    const Ty *i8_ty = ty_builtin(m->cx, "Int8");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");

    uint64_t h = hash_ty(hash_cstr(UINT64_C(0xcbf29ce484222325), "dict_str_set"), val_ty);
    char *sym = one_printf(m->cx->arena, "__rapidc_dict_str_try_set_%016llx", (unsigned long long)h);
    IrFunc *fn = ir_find_func(m, sym);
    if (fn) return fn->refused ? NULL : fn;

    IrSlotTy params[4] = {
        {.ty = raw_ty, .conv = IR_IN_TRIVIAL},
        {.ty = word_ty, .conv = IR_IN_TRIVIAL},
        {.ty = word_ty, .conv = IR_IN_TRIVIAL},
        {.ty = val_ty, .conv = IR_IN_TRIVIAL},
    };
    IrSlotTy res = {.ty = i1_ty, .conv = IR_OUT_TRIVIAL};
    IrSig s = {.rep = IR_REP_THIN, .params = params, .param_count = 4, .results = &res, .result_count = 1};
    const IrSig *sig = ir_sig(m->cx, &s);
    if (!sig) return NULL;
    fn = ir_func(m, sym, IR_PRIVATE, sig, NULL);
    if (!fn) return NULL;
    fn->stage = IR_CANONICAL;
    fn->is_declaration = false;

    IrB cb = {.m = m, .f = fn, .block = NULL};
    IrBlock *bb0 = irb_block(&cb);
    IrBlock *bb_chk_key = irb_block(&cb);
    IrBlock *bb_chk_uniq = irb_block(&cb);
    IrBlock *bb_nat = irb_block(&cb);
    IrBlock *bb_found = irb_block(&cb);
    IrBlock *bb_miss = irb_block(&cb);
    IrBlock *bb_insert = irb_block(&cb);
    IrBlock *bb_slow = irb_block(&cb);

    IrValue *raw_rp = irb_param(&cb, bb0, raw_ty, false, IR_NONE);
    IrValue *kw0 = irb_param(&cb, bb0, word_ty, false, IR_NONE);
    IrValue *kw1 = irb_param(&cb, bb0, word_ty, false, IR_NONE);
    IrValue *val = irb_param(&cb, bb0, val_ty, false, IR_NONE);
    IrValue *found_b = irb_param(&cb, bb_found, word_ty, false, IR_NONE);
    IrValue *miss_b = irb_param(&cb, bb_miss, word_ty, false, IR_NONE);

    irb_at(&cb, bb0);
    IrValue *raw_addr = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &raw_rp, 1,
                                 &(IrAttrs){.ty = bridge_ty}, NULL, 0)->results[0];
    IrValue *bits = emit_load_bridge_bits_from_addr(&cb, raw_addr);
    IrValue *is_bad = emit_dict_nonnative_check(&cb, bits);
    irb_cond_br(&cb, is_bad, bb_slow, bb_chk_key);

    irb_at(&cb, bb_chk_key);
    IrValue *klen = NULL;
    IrValue *k_ok = emit_dict_str_is_ascii6_no_cr(&cb, kw0, kw1, &klen);
    irb_cond_br(&cb, k_ok, bb_chk_uniq, bb_slow);

    irb_at(&cb, bb_slow);
    IrValue *f0 = irb_inst(&cb, IR_INTEGER_LITERAL_OP, NULL, 0,
                           &(IrAttrs){.ty = i1_ty, .text = sv_from_cstr("0")}, NULL, 0)->results[0];
    irb_return(&cb, f0);

    irb_at(&cb, bb_chk_uniq);
    IrValue *base_w = emit_word_bin(&cb, "and_Word", bits,
                                    emit_word_lit(&cb, SPEC_BRIDGE_ADDR_MASK), word_ty);
    IrValue *base_ptr = irb_inst(&cb, IR_BUILTIN_OP, &base_w, 1,
                                 &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")},
                                 &raw_ty, 1)->results[0];
    IrFunc *uniq_fn = get_or_make_is_unique_native(m);
    IrValue *is_u = NULL;
    if (uniq_fn) {
        IrValue *ufref = irb_func_ref(&cb, uniq_fn);
        is_u = irb_inst(&cb, IR_APPLY_OP, (IrValue *[]){ufref, base_ptr}, 2, NULL, NULL, 0)->results[0];
    } else {
        is_u = irb_inst(&cb, IR_IS_UNIQUE_OP, &raw_addr, 1, NULL, NULL, 0)->results[0];
    }
    irb_cond_br(&cb, is_u, bb_nat, bb_slow);

    irb_at(&cb, bb_nat);
    IrValue *seed_a = emit_dict_field_addr(&cb, base_ptr, SPEC_DICT_SEED_OFFSET, word_ty);
    IrValue *seed = irb_inst(&cb, IR_LOAD_OP, &seed_a, 1,
                             &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *scale_a = emit_dict_field_addr(&cb, base_ptr, SPEC_DICT_SCALE_OFFSET, i8_ty);
    IrValue *scale8 = irb_inst(&cb, IR_LOAD_OP, &scale_a, 1,
                               &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *scale = irb_inst(&cb, IR_BUILTIN_OP, &scale8, 1,
                              &(IrAttrs){.text = sv_from_cstr("zext_Int8_Word")},
                              &word_ty, 1)->results[0];
    IrValue *neg1 = emit_word_lit(&cb, UINT64_MAX);
    IrValue *mask = emit_word_bin(&cb, "xor_Word",
                                  emit_word_bin(&cb, "shl_Word", neg1, scale, word_ty),
                                  neg1, word_ty);
    IrValue *keys_a = emit_dict_field_addr(&cb, base_ptr, SPEC_DICT_KEYS_OFFSET, word_ty);
    IrValue *keys_w = irb_inst(&cb, IR_LOAD_OP, &keys_a, 1,
                               &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *bitmap_w = emit_word_bin(&cb, "add_Word", base_w,
                                      emit_word_lit(&cb, (uint64_t)SPEC_DICT_BITMAP_OFFSET), word_ty);
    IrValue *iv0 = NULL, *iv1 = NULL, *iv2 = NULL, *iv3 = NULL;
    emit_sip_init_state(&cb, es_fn, seed, &iv0, &iv1, &iv2, &iv3);
    emit_dict_str_probe(&cb, iv0, iv1, iv2, iv3, mask, bitmap_w, keys_w,
                        kw0, kw1, klen, bb_found, bb_miss, bb_slow);

    irb_at(&cb, bb_found);
    IrValue *vals_rp_a = emit_dict_field_addr(&cb, base_ptr, SPEC_DICT_VALUES_OFFSET, raw_ty);
    IrValue *vals_rp = irb_inst(&cb, IR_LOAD_OP, &vals_rp_a, 1,
                                &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *vals_addr = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &vals_rp, 1,
                                  &(IrAttrs){.ty = val_ty}, NULL, 0)->results[0];
    IrValue *v_ops[2] = {vals_addr, found_b};
    IrValue *v_slot = irb_inst(&cb, IR_INDEX_ADDR_OP, v_ops, 2, NULL, NULL, 0)->results[0];
    (void)irb_inst(&cb, IR_STORE_OP, (IrValue *[]){val, v_slot}, 2,
                   &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
    IrValue *t1 = irb_inst(&cb, IR_INTEGER_LITERAL_OP, NULL, 0,
                           &(IrAttrs){.ty = i1_ty, .text = sv_from_cstr("1")}, NULL, 0)->results[0];
    irb_return(&cb, t1);

    irb_at(&cb, bb_miss);
    IrValue *cnt_a = emit_dict_field_addr(&cb, base_ptr, SPEC_DICT_COUNT_OFFSET, word_ty);
    IrValue *cnt = irb_inst(&cb, IR_LOAD_OP, &cnt_a, 1,
                            &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *cap_a = emit_dict_field_addr(&cb, base_ptr, SPEC_DICT_CAP_OFFSET, word_ty);
    IrValue *cap = irb_inst(&cb, IR_LOAD_OP, &cap_a, 1,
                            &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *has_cap = emit_word_bin(&cb, "cmp_slt_Word", cnt, cap, i1_ty);
    irb_cond_br(&cb, has_cap, bb_insert, bb_slow);

    irb_at(&cb, bb_insert);
    IrValue *one = emit_word_lit(&cb, 1);
    IrValue *w_off = emit_word_bin(&cb, "shl_Word",
                                   emit_word_bin(&cb, "lshr_Word", miss_b, emit_word_lit(&cb, 6), word_ty),
                                   emit_word_lit(&cb, 3), word_ty);
    IrValue *w_addr_w = emit_word_bin(&cb, "add_Word", bitmap_w, w_off, word_ty);
    IrValue *w_rp = irb_inst(&cb, IR_BUILTIN_OP, &w_addr_w, 1,
                             &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")}, &raw_ty, 1)->results[0];
    IrValue *w_addr = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &w_rp, 1,
                               &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
    IrValue *word = irb_inst(&cb, IR_LOAD_OP, &w_addr, 1,
                             &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *b_idx = emit_word_bin(&cb, "and_Word", miss_b, emit_word_lit(&cb, 63), word_ty);
    IrValue *nword = emit_word_bin(&cb, "or_Word", word,
                                   emit_word_bin(&cb, "shl_Word", one, b_idx, word_ty), word_ty);
    (void)irb_inst(&cb, IR_STORE_OP, (IrValue *[]){nword, w_addr}, 2,
                   &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);

    emit_store_str_pair_at(&cb, keys_w, miss_b, kw0, kw1);

    IrValue *iv_rp_a = emit_dict_field_addr(&cb, base_ptr, SPEC_DICT_VALUES_OFFSET, raw_ty);
    IrValue *iv_rp = irb_inst(&cb, IR_LOAD_OP, &iv_rp_a, 1,
                              &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *iv_addr = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &iv_rp, 1,
                                  &(IrAttrs){.ty = val_ty}, NULL, 0)->results[0];
    IrValue *iv_ops[2] = {iv_addr, miss_b};
    IrValue *iv_slot = irb_inst(&cb, IR_INDEX_ADDR_OP, iv_ops, 2, NULL, NULL, 0)->results[0];
    (void)irb_inst(&cb, IR_STORE_OP, (IrValue *[]){val, iv_slot}, 2,
                   &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);

    IrValue *ncnt = emit_word_bin(&cb, "add_Word", cnt, one, word_ty);
    (void)irb_inst(&cb, IR_STORE_OP, (IrValue *[]){ncnt, cnt_a}, 2,
                   &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
    IrValue *t2 = irb_inst(&cb, IR_INTEGER_LITERAL_OP, NULL, 0,
                           &(IrAttrs){.ty = i1_ty, .text = sv_from_cstr("1")}, NULL, 0)->results[0];
    irb_return(&cb, t2);

    ir_preds(fn);
    sink_shift_literals(fn);
    if (!ir_verify_func(m, fn)) { fn->refused = true; return NULL; }
    return fn;
}

static IrFunc *get_or_make_dict_default_slot_helper(IrModule *m, const Ty *val_ty,
                                                    IrFunc *hash_fn, uint32_t key_bytes) {
    const Ty *word_ty = ty_builtin(m->cx, "Word");
    const Ty *raw_ty = ty_builtin(m->cx, "RawPointer");
    const Ty *bridge_ty = ty_builtin(m->cx, "BridgeObject");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");

    uint64_t h = hash_ty(hash_cstr(UINT64_C(0xcbf29ce484222325), "dict_def_slot"), val_ty);
    h = (h * UINT64_C(1099511628211)) ^ key_bytes;
    char *sym = one_printf(m->cx->arena, "__rapidc_dict_try_def_slot_%016llx", (unsigned long long)h);
    IrFunc *fn = ir_find_func(m, sym);
    if (fn) return fn->refused ? NULL : fn;
    IrFunc *uniq_fn = get_or_make_is_unique_native(m);
    if (!uniq_fn) return NULL;

    IrSlotTy params[4] = {
        {.ty = raw_ty, .conv = IR_IN_TRIVIAL},
        {.ty = word_ty, .conv = IR_IN_TRIVIAL},
        {.ty = val_ty, .conv = IR_IN_TRIVIAL},
        {.ty = raw_ty, .conv = IR_IN_TRIVIAL},
    };
    IrSlotTy res = {.ty = i1_ty, .conv = IR_OUT_TRIVIAL};
    IrSig s = {.rep = IR_REP_THIN, .params = params, .param_count = 4, .results = &res, .result_count = 1};
    const IrSig *sig = ir_sig(m->cx, &s);
    if (!sig) return NULL;
    fn = ir_func(m, sym, IR_PRIVATE, sig, NULL);
    if (!fn) return NULL;
    fn->stage = IR_CANONICAL;
    fn->is_declaration = false;

    IrB cb = {.m = m, .f = fn, .block = NULL};
    IrBlock *bb0 = irb_block(&cb);
    IrBlock *bb_slow = irb_block(&cb);
    IrBlock *bb_chk_uniq = irb_block(&cb);
    IrBlock *bb_nat = irb_block(&cb);
    IrBlock *bb_found = irb_block(&cb);
    IrBlock *bb_miss = irb_block(&cb);
    IrBlock *bb_insert = irb_block(&cb);

    IrValue *raw_rp = irb_param(&cb, bb0, raw_ty, false, IR_NONE);
    IrValue *key_w = irb_param(&cb, bb0, word_ty, false, IR_NONE);
    IrValue *def_val = irb_param(&cb, bb0, val_ty, false, IR_NONE);
    IrValue *out_slot_rp = irb_param(&cb, bb0, raw_ty, false, IR_NONE);
    IrValue *found_b = irb_param(&cb, bb_found, word_ty, false, IR_NONE);
    IrValue *miss_b = irb_param(&cb, bb_miss, word_ty, false, IR_NONE);

    irb_at(&cb, bb0);
    IrValue *raw_addr = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &raw_rp, 1,
                                 &(IrAttrs){.ty = bridge_ty}, NULL, 0)->results[0];
    IrValue *bits = emit_load_bridge_bits_from_addr(&cb, raw_addr);
    IrValue *is_bad = emit_dict_nonnative_check(&cb, bits);
    irb_cond_br(&cb, is_bad, bb_slow, bb_chk_uniq);

    irb_at(&cb, bb_slow);
    IrValue *f0 = irb_inst(&cb, IR_INTEGER_LITERAL_OP, NULL, 0,
                           &(IrAttrs){.ty = i1_ty, .text = sv_from_cstr("0")}, NULL, 0)->results[0];
    irb_return(&cb, f0);

    irb_at(&cb, bb_chk_uniq);
    IrValue *base_w = emit_word_bin(&cb, "and_Word", bits,
                                    emit_word_lit(&cb, SPEC_BRIDGE_ADDR_MASK), word_ty);
    IrValue *base_ptr = irb_inst(&cb, IR_BUILTIN_OP, &base_w, 1,
                                 &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")},
                                 &raw_ty, 1)->results[0];
    IrValue *ufref = irb_func_ref(&cb, uniq_fn);
    IrValue *is_u = irb_inst(&cb, IR_APPLY_OP, (IrValue *[]){ufref, base_ptr}, 2, NULL, NULL, 0)->results[0];
    irb_cond_br(&cb, is_u, bb_nat, bb_slow);

    irb_at(&cb, bb_nat);
    IrValue *bitmap_w = NULL, *keys_w = NULL;
    emit_dict_probe_w(&cb, hash_fn, base_w, key_w, key_bytes, bb_found, bb_miss, &bitmap_w, &keys_w);

    irb_at(&cb, bb_found);
    IrValue *vals_rp_a = emit_dict_field_addr(&cb, base_ptr, SPEC_DICT_VALUES_OFFSET, raw_ty);
    IrValue *vals_rp = irb_inst(&cb, IR_LOAD_OP, &vals_rp_a, 1,
                                &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *vals_addr = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &vals_rp, 1,
                                  &(IrAttrs){.ty = val_ty}, NULL, 0)->results[0];
    IrValue *v_slot = irb_inst(&cb, IR_INDEX_ADDR_OP, (IrValue *[]){vals_addr, found_b}, 2,
                               NULL, NULL, 0)->results[0];
    IrValue *slot_rp = irb_inst(&cb, IR_ADDRESS_TO_POINTER_OP, &v_slot, 1, NULL, NULL, 0)->results[0];
    IrValue *out_addr = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &out_slot_rp, 1,
                                 &(IrAttrs){.ty = raw_ty}, NULL, 0)->results[0];
    (void)irb_inst(&cb, IR_STORE_OP, (IrValue *[]){slot_rp, out_addr}, 2,
                   &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
    IrValue *t1 = irb_inst(&cb, IR_INTEGER_LITERAL_OP, NULL, 0,
                           &(IrAttrs){.ty = i1_ty, .text = sv_from_cstr("1")}, NULL, 0)->results[0];
    irb_return(&cb, t1);

    irb_at(&cb, bb_miss);
    IrValue *cnt_a = emit_dict_field_addr(&cb, base_ptr, SPEC_DICT_COUNT_OFFSET, word_ty);
    IrValue *cnt = irb_inst(&cb, IR_LOAD_OP, &cnt_a, 1,
                            &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *cap_a = emit_dict_field_addr(&cb, base_ptr, SPEC_DICT_CAP_OFFSET, word_ty);
    IrValue *cap = irb_inst(&cb, IR_LOAD_OP, &cap_a, 1,
                            &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *has_cap = emit_word_bin(&cb, "cmp_slt_Word", cnt, cap, i1_ty);
    irb_cond_br(&cb, has_cap, bb_insert, bb_slow);

    irb_at(&cb, bb_insert);
    IrValue *one = emit_word_lit(&cb, 1);
    IrValue *w_off = emit_word_bin(&cb, "shl_Word",
                                   emit_word_bin(&cb, "lshr_Word", miss_b, emit_word_lit(&cb, 6), word_ty),
                                   emit_word_lit(&cb, 3), word_ty);
    IrValue *w_addr_w = emit_word_bin(&cb, "add_Word", bitmap_w, w_off, word_ty);
    IrValue *w_rp = irb_inst(&cb, IR_BUILTIN_OP, &w_addr_w, 1,
                             &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")}, &raw_ty, 1)->results[0];
    IrValue *w_addr = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &w_rp, 1,
                               &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
    IrValue *word = irb_inst(&cb, IR_LOAD_OP, &w_addr, 1,
                             &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *b_idx = emit_word_bin(&cb, "and_Word", miss_b, emit_word_lit(&cb, 63), word_ty);
    IrValue *nword = emit_word_bin(&cb, "or_Word", word,
                                   emit_word_bin(&cb, "shl_Word", one, b_idx, word_ty), word_ty);
    (void)irb_inst(&cb, IR_STORE_OP, (IrValue *[]){nword, w_addr}, 2,
                   &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);

    emit_dict_store_key_w(&cb, keys_w, miss_b, key_w, key_bytes);

    IrValue *iv_rp_a = emit_dict_field_addr(&cb, base_ptr, SPEC_DICT_VALUES_OFFSET, raw_ty);
    IrValue *iv_rp = irb_inst(&cb, IR_LOAD_OP, &iv_rp_a, 1,
                              &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *iv_addr = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &iv_rp, 1,
                                  &(IrAttrs){.ty = val_ty}, NULL, 0)->results[0];
    IrValue *iv_slot = irb_inst(&cb, IR_INDEX_ADDR_OP, (IrValue *[]){iv_addr, miss_b}, 2,
                                NULL, NULL, 0)->results[0];
    (void)irb_inst(&cb, IR_STORE_OP, (IrValue *[]){def_val, iv_slot}, 2,
                   &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
    IrValue *ncnt = emit_word_bin(&cb, "add_Word", cnt, one, word_ty);
    (void)irb_inst(&cb, IR_STORE_OP, (IrValue *[]){ncnt, cnt_a}, 2,
                   &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);

    IrValue *is_rp = irb_inst(&cb, IR_ADDRESS_TO_POINTER_OP, &iv_slot, 1, NULL, NULL, 0)->results[0];
    IrValue *io_addr = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &out_slot_rp, 1,
                                &(IrAttrs){.ty = raw_ty}, NULL, 0)->results[0];
    (void)irb_inst(&cb, IR_STORE_OP, (IrValue *[]){is_rp, io_addr}, 2,
                   &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
    IrValue *t2 = irb_inst(&cb, IR_INTEGER_LITERAL_OP, NULL, 0,
                           &(IrAttrs){.ty = i1_ty, .text = sv_from_cstr("1")}, NULL, 0)->results[0];
    irb_return(&cb, t2);

    ir_preds(fn);
    sink_shift_literals(fn);
    if (!ir_verify_func(m, fn)) { fn->refused = true; return NULL; }
    return fn;
}

static bool try_specialize_dict_str_get(IrModule *m, IrFunc *f, IrInst *call, Arena *arena,
                                        IrInst **slow_call_out) {
    if (call->at.flags & IR_F_IMPLICIT) return false;
    bool is_ind = (call->result_count == 0 && call->operand_count == 4);
    bool is_dir = (call->result_count == 1 && call->operand_count == 3);
    if (!is_ind && !is_dir) return false;
    const Substs *subs = call->at.subs;
    if (!subs || !subs->sig || subs->sig->param_count != 2) return false;
    const Ty *val_ty = subs->types[1];
    if (!is_trivial_fixed_ty(m, val_ty, f->generics)) return false;

    IrValue *out_opt_addr = is_ind ? call->operands[1] : NULL;
    IrValue *key_arg = call->operands[is_ind ? 2 : 1];
    IrValue *self_dict = call->operands[is_ind ? 3 : 2];
    const Ty *opt_ty = is_ind ? out_opt_addr->ty : call->results[0]->ty;
    const Ty *wrapped_ty = NULL;
    if (!is_swift_optional(opt_ty, &wrapped_ty) || wrapped_ty != val_ty) return false;
    if (!key_arg->is_addr || (is_ind && !out_opt_addr->is_addr)) return false;
    if (!is_swift_dict(self_dict->ty, NULL, NULL)) return false;
    if (!self_dict->is_addr && self_dict->own == IR_OWNED) return false;
    if (!can_extract_array_raw_bits(m, self_dict->ty)) return false;
    if (is_dir && is_value_scope_pinned(m, f, call->results[0])) return false;

    const Dcl *some_decl = NULL, *none_decl = NULL;
    if (!get_optional_cases(m, &some_decl, &none_decl)) return false;
    IrFunc *es_fn = get_or_make_hasher_exec_seed(m);
    if (!es_fn) return false;
    IrFunc *helper = get_or_make_dict_str_get_helper(m, val_ty, es_fn);
    if (!helper) return false;

    const Ty *word_ty = ty_builtin(m->cx, "Word");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    IrBlock *entry_bb = call->block;
    IrB cb = {.m = m, .f = f, .block = entry_bb, .loc = call->loc, .scope = call->scope};
    IrBlock *bb_slow = irb_block(&cb);
    IrBlock *bb_nat = irb_block(&cb);
    IrBlock *bb_hit = irb_block(&cb);
    IrBlock *bb_miss = irb_block(&cb);
    IrBlock *bb_join = irb_block(&cb);
    IrValue *join_res = is_dir ? irb_param(&cb, bb_join, opt_ty, false, IR_NONE) : NULL;

    if (is_dir) replace_value_and_scopes(f, arena, call->results[0], join_res);
    split_block_after(f, call, bb_join);

    irb_at(&cb, entry_bb);
    IrValue *bits = NULL;
    if (self_dict->is_addr) {
        IrValue *raw_addr = emit_bridge_raw_addr(&cb, self_dict);
        if (!raw_addr) { f->refused = true; return false; }
        bits = emit_load_bridge_bits_from_addr(&cb, raw_addr);
    } else {
        bits = emit_array_raw_bits(&cb, self_dict);
    }
    if (!bits) { f->refused = true; return false; }
    IrValue *kw0 = emit_load_word_at_off(&cb, key_arg, 0);
    IrValue *kw1 = emit_load_word_at_off(&cb, key_arg, 8);
    IrValue *tmp_val = irb_inst(&cb, IR_ALLOC_STACK_OP, NULL, 0,
                                &(IrAttrs){.ty = val_ty}, NULL, 0)->results[0];
    IrValue *tmp_val_rp = irb_inst(&cb, IR_ADDRESS_TO_POINTER_OP, &tmp_val, 1, NULL, NULL, 0)->results[0];
    IrValue *fref = irb_func_ref(&cb, helper);
    IrValue *packed = irb_inst(&cb, IR_APPLY_OP, (IrValue *[]){fref, bits, kw0, kw1, tmp_val_rp},
                               5, NULL, NULL, 0)->results[0];
    IrValue *is_slow = emit_word_bin(&cb, "cmp_eq_Word", packed, emit_word_lit(&cb, 0), i1_ty);
    irb_cond_br(&cb, is_slow, bb_slow, bb_nat);

    irb_at(&cb, bb_nat);
    IrValue *is_hit = emit_word_bin(&cb, "cmp_ne_Word", packed, emit_word_lit(&cb, 1), i1_ty);
    irb_cond_br(&cb, is_hit, bb_hit, bb_miss);

    irb_at(&cb, bb_hit);
    IrValue *val = irb_inst(&cb, IR_LOAD_OP, &tmp_val, 1,
                            &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    (void)irb_inst(&cb, IR_DEALLOC_STACK_OP, &tmp_val, 1, NULL, NULL, 0);
    IrValue *some_v = irb_inst(&cb, IR_ENUM_OP, &val, 1,
                               &(IrAttrs){.ty = opt_ty, .decl = some_decl}, NULL, 0)->results[0];
    if (is_dir) {
        irb_br(&cb, bb_join, &some_v, 1);
    } else {
        (void)irb_inst(&cb, IR_STORE_OP, (IrValue *[]){some_v, out_opt_addr}, 2,
                       &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
        irb_br(&cb, bb_join, NULL, 0);
    }

    irb_at(&cb, bb_miss);
    (void)irb_inst(&cb, IR_DEALLOC_STACK_OP, &tmp_val, 1, NULL, NULL, 0);
    IrValue *none_v = irb_inst(&cb, IR_ENUM_OP, NULL, 0,
                               &(IrAttrs){.ty = opt_ty, .decl = none_decl}, NULL, 0)->results[0];
    if (is_dir) {
        irb_br(&cb, bb_join, &none_v, 1);
    } else {
        (void)irb_inst(&cb, IR_STORE_OP, (IrValue *[]){none_v, out_opt_addr}, 2,
                       &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
        irb_br(&cb, bb_join, NULL, 0);
    }

    irb_at(&cb, bb_slow);
    (void)irb_inst(&cb, IR_DEALLOC_STACK_OP, &tmp_val, 1, NULL, NULL, 0);
    IrInst *sc = NULL;
    if (!clone_call_into_block(&cb, call, &sc)) { f->refused = true; return false; }
    sc->at.flags |= IR_F_IMPLICIT;
    if (slow_call_out) *slow_call_out = sc;
    if (is_dir) irb_br(&cb, bb_join, &sc->results[0], 1);
    else irb_br(&cb, bb_join, NULL, 0);

    (void)word_ty;
    for (uint32_t n = 0; n < call->operand_count; n++) call->operands[n]->uses--;
    ir_preds(f);
    return true;
}

static bool try_specialize_dict_str_set(IrModule *m, IrFunc *f, IrInst *call, Arena *arena,
                                        IrInst **slow_call_out) {
    (void)arena;
    if (call->at.flags & IR_F_IMPLICIT) return false;
    if (call->result_count != 0 || call->operand_count != 4) return false;
    const Substs *subs = call->at.subs;
    if (!subs || !subs->sig || subs->sig->param_count != 2) return false;
    const Ty *val_ty = subs->types[1];
    if (!is_trivial_fixed_ty(m, val_ty, f->generics)) return false;

    IrValue *new_opt_arg = call->operands[1];
    IrValue *key_arg = call->operands[2];
    IrValue *self_dict_addr = call->operands[3];
    const Ty *wrapped_ty = NULL;
    if (!is_swift_optional(new_opt_arg->ty, &wrapped_ty) || wrapped_ty != val_ty) return false;
    if (!key_arg->is_addr || !self_dict_addr->is_addr ||
        !is_swift_dict(self_dict_addr->ty, NULL, NULL))
        return false;
    if (!can_extract_array_raw_bits(m, self_dict_addr->ty)) return false;
    if (!new_opt_arg->is_addr && new_opt_arg->own != IR_NONE) return false;

    const Dcl *some_decl = NULL, *none_decl = NULL;
    if (!get_optional_cases(m, &some_decl, &none_decl)) return false;
    IrFunc *es_fn = get_or_make_hasher_exec_seed(m);
    if (!es_fn) return false;
    IrFunc *helper = get_or_make_dict_str_set_helper(m, val_ty, es_fn);
    if (!helper) return false;

    IrBlock *entry_bb = call->block;
    IrB cb = {.m = m, .f = f, .block = entry_bb, .loc = call->loc, .scope = call->scope};
    IrBlock *bb_slow = irb_block(&cb);
    IrBlock *bb_has_val = irb_block(&cb);
    IrBlock *bb_join = irb_block(&cb);
    IrValue *val = irb_param(&cb, bb_has_val, val_ty, false, IR_NONE);

    split_block_after(f, call, bb_join);

    irb_at(&cb, entry_bb);
    IrValue *opt_val = new_opt_arg->is_addr
        ? irb_inst(&cb, IR_LOAD_OP, &new_opt_arg, 1,
                   &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0]
        : new_opt_arg;
    IrCase cases[2] = {{.decl = some_decl}, {.decl = none_decl}};
    IrBlock *targets[2] = {bb_has_val, bb_slow};
    irb_switch_enum(&cb, opt_val, cases, targets, 2);

    irb_at(&cb, bb_has_val);
    IrValue *raw_addr = emit_bridge_raw_addr(&cb, self_dict_addr);
    if (!raw_addr) { f->refused = true; return false; }
    IrValue *kw0 = emit_load_word_at_off(&cb, key_arg, 0);
    IrValue *kw1 = emit_load_word_at_off(&cb, key_arg, 8);
    IrValue *raw_rp = irb_inst(&cb, IR_ADDRESS_TO_POINTER_OP, &raw_addr, 1, NULL, NULL, 0)->results[0];
    IrValue *fref = irb_func_ref(&cb, helper);
    IrValue *handled = irb_inst(&cb, IR_APPLY_OP, (IrValue *[]){fref, raw_rp, kw0, kw1, val},
                                5, NULL, NULL, 0)->results[0];
    irb_cond_br(&cb, handled, bb_join, bb_slow);

    irb_at(&cb, bb_slow);
    IrInst *sc = NULL;
    if (!clone_call_into_block(&cb, call, &sc)) { f->refused = true; return false; }
    sc->at.flags |= IR_F_IMPLICIT;
    if (slow_call_out) *slow_call_out = sc;
    irb_br(&cb, bb_join, NULL, 0);

    for (uint32_t n = 0; n < call->operand_count; n++) call->operands[n]->uses--;
    ir_preds(f);
    return true;
}

static bool is_pure_dict_coro_rmw_inst(const IrInst *it) {
    switch (it->op) {
    case IR_LOAD_OP: return (it->at.flags & IR_F_TRIVIAL) != 0;
    case IR_STORE_OP: return (it->at.flags & IR_F_TRIVIAL) != 0;
    case IR_STRUCT_OP:
    case IR_STRUCT_EXTRACT_OP:
    case IR_TUPLE_OP:
    case IR_TUPLE_EXTRACT_OP:
    case IR_DESTRUCTURE_TUPLE_OP:
    case IR_INTEGER_LITERAL_OP:
    case IR_BUILTIN_OP:
    case IR_COND_FAIL_OP:
        return true;
    default:
        return false;
    }
}

static IrValue *resolve_const_default_val(IrB *cb, IrValue *cl, const Ty *val_ty, bool emit) {
    IrValue *cur = cl;
    for (int d = 0; d < 6 && cur && cur->def; d++) {
        IrOp op = cur->def->op;
        if (op == IR_COPY_VALUE_OP || op == IR_MOVE_VALUE_OP ||
            op == IR_BEGIN_BORROW_OP || op == IR_CONVERT_FUNCTION_OP) {
            cur = cur->def->operand_count ? cur->def->operands[0] : NULL;
            continue;
        }
        break;
    }
    if (!cur || !cur->def) return NULL;
    if ((cur->def->op != IR_THIN_TO_THICK_OP &&
         cur->def->op != IR_PARTIAL_APPLY_OP) ||
        cur->def->operand_count != 1)
        return NULL;
    IrValue *fval = cur->def->operands[0];
    if (!fval || !fval->def || fval->def->op != IR_FUNCTION_REF_OP || !fval->def->at.func)
        return NULL;
    IrFunc *fn = fval->def->at.func;
    if (fn->is_declaration || fn->blocks.count != 1 || !fn->sig ||
        fn->sig->param_count != 0 || fn->sig->result_count != 1 ||
        fn->sig->results[0].ty != val_ty)
        return NULL;
    IrConv rconv = fn->sig->results[0].conv;
    if (rconv != IR_OUT_TRIVIAL && rconv != IR_INDIRECT_OUT) return NULL;
    IrBlock *bb = fn->blocks.items[0];
    if (!bb || !bb->last || bb->last->op != IR_RETURN_OP) return NULL;
    IrValue *ind_out = NULL;
    if (rconv == IR_INDIRECT_OUT) {
        if (bb->params.count != 1 || !bb->params.items[0] || !bb->params.items[0]->is_addr)
            return NULL;
        ind_out = bb->params.items[0];
    } else if (bb->last->operand_count != 1) {
        return NULL;
    }
    IrInst *src_ins[12];
    IrValue *orig_v[12];
    IrValue *new_v[12];
    uint32_t n = 0;
    IrValue *ret_src = (rconv == IR_OUT_TRIVIAL) ? bb->last->operands[0] : NULL;
    for (IrInst *it = bb->first; it && it != bb->last; it = it->next) {
        if (rconv == IR_INDIRECT_OUT && it->op == IR_STORE_OP &&
            it->operand_count == 2 && it->operands[1] == ind_out &&
            (it->at.flags & (IR_F_TRIVIAL | IR_F_INIT)) && !ret_src) {
            ret_src = it->operands[0];
            continue;
        }
        if (n >= 12u || it->result_count != 1 || it->operand_count > 4) return NULL;
        if (it->op != IR_INTEGER_LITERAL_OP && it->op != IR_FLOAT_LITERAL_OP &&
            it->op != IR_STRUCT_OP && it->op != IR_TUPLE_OP && it->op != IR_BUILTIN_OP)
            return NULL;
        for (uint32_t k = 0; k < it->operand_count; k++) {
            bool found = false;
            for (uint32_t j = 0; j < n; j++) {
                if (orig_v[j] == it->operands[k]) { found = true; break; }
            }
            if (!found) return NULL;
        }
        src_ins[n] = it;
        orig_v[n] = it->results[0];
        new_v[n] = NULL;
        n++;
    }
    if (!ret_src) return NULL;
    int32_t ret_idx = -1;
    for (uint32_t j = 0; j < n; j++) {
        if (orig_v[j] == ret_src) { ret_idx = (int32_t)j; break; }
    }
    if (ret_idx < 0) return NULL;
    if (!emit) return ret_src;
    for (uint32_t j = 0; j < n; j++) {
        IrInst *it = src_ins[j];
        IrValue *ops[4] = {NULL, NULL, NULL, NULL};
        for (uint32_t k = 0; k < it->operand_count; k++) {
            for (uint32_t p = 0; p < j; p++) {
                if (orig_v[p] == it->operands[k]) { ops[k] = new_v[p]; break; }
            }
        }
        const Ty *rtys[1] = {it->results[0]->ty};
        bool pass_rt = (it->op == IR_BUILTIN_OP);
        IrInst *ci = irb_inst(cb, it->op, ops, it->operand_count, &it->at,
                              pass_rt ? rtys : NULL, pass_rt ? 1 : 0);
        if (!ci || ci->result_count != 1) return NULL;
        new_v[j] = ci->results[0];
    }
    return new_v[ret_idx];
}

static bool try_specialize_dict_default_modify(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m->cx || !m->cx->options || m->cx->options->optimize != ONE_LEVEL_SPEED) return false;
    if (f->blocks.count + 16u > 512u) return false;
    const Ty *raw_ty = ty_builtin(m->cx, "RawPointer");
    if (!raw_ty) return false;

    bool changed = false;
    uint32_t skip_cap = f->block_count + 128u;
    bool *skip_bb = ONE_NEW_N(arena, bool, skip_cap);
    uint32_t rewrites = 0;

    for (uint32_t bi = 0; bi < f->blocks.count && rewrites < 8u; bi++) {
        IrBlock *bb = f->blocks.items[bi];
        if (!bb || (bb->id < skip_cap && skip_bb[bb->id])) continue;
        if (f->blocks.count + 16u > 512u) break;

        for (IrInst *ba = bb->first; ba && rewrites < 8u; ba = ba->next) {
            if ((ba->at.flags & IR_F_IMPLICIT) || ba->op != IR_BEGIN_APPLY_OP ||
                ba->operand_count != 4 || ba->result_count != 2 || !ba->at.subs)
                continue;
            const IrValue *cv = ba->operands[0];
            if (!cv || !cv->def || cv->def->op != IR_FUNCTION_REF_OP ||
                !cv->def->at.func || !cv->def->at.func->symbol ||
                strcmp(cv->def->at.func->symbol, k_sym_dict_default_mod) != 0)
                continue;
            IrValue *key_ad = ba->operands[1];
            IrValue *def_cl = ba->operands[2];
            IrValue *dict_ad = ba->operands[3];
            IrValue *val_ad = ba->results[0];
            IrValue *tok = ba->results[1];
            if (!key_ad || !key_ad->is_addr || !dict_ad || !dict_ad->is_addr ||
                !val_ad || !val_ad->is_addr || !tok || tok->uses != 1u)
                continue;
            const Dcl *key_field = NULL;
            uint32_t key_bytes = 0;
            if (!is_hasher_int_key(m, key_ad->ty, &key_field, &key_bytes)) continue;
            if (!is_trivial_fixed_ty(m, val_ad->ty, f->generics)) continue;
            if (!is_swift_dict(dict_ad->ty, NULL, NULL)) continue;
            if (!can_extract_array_raw_bits(m, dict_ad->ty)) continue;

            IrInst *ea = NULL;
            IrInst *body_insts[16];
            uint32_t body_n = 0;
            bool body_ok = true;
            for (IrInst *it = ba->next; it; it = it->next) {
                if (it->op == IR_END_APPLY_OP && it->operand_count == 1 && it->operands[0] == tok) {
                    ea = it;
                    break;
                }
                if (body_n >= 16u || !is_pure_dict_coro_rmw_inst(it) ||
                    it->operand_count > 8u || it->result_count > 2u) {
                    body_ok = false;
                    break;
                }
                body_insts[body_n++] = it;
            }
            if (!body_ok || !ea || !ea->next || body_n == 0) continue;

            /* Verify no value defined inside body escapes outside ba..ea. */
            bool leak = false;
            for (uint32_t k = 0; k < body_n && !leak; k++) {
                for (uint32_t r = 0; r < body_insts[k]->result_count && !leak; r++) {
                    IrValue *rv = body_insts[k]->results[r];
                    for (uint32_t b2 = 0; b2 < f->blocks.count && !leak; b2++) {
                        for (const IrInst *u = f->blocks.items[b2]->first; u && !leak; u = u->next) {
                            bool in_b = false;
                            if (u->block == bb) {
                                for (uint32_t t = 0; t < body_n; t++) {
                                    if (body_insts[t] == u) { in_b = true; break; }
                                }
                            }
                            if (in_b) continue;
                            for (uint32_t opi = 0; opi < u->operand_count; opi++) {
                                if (u->operands[opi] == rv) { leak = true; break; }
                            }
                        }
                    }
                }
            }
            if (leak) continue;

            /* Dry-run check before mutating CFG. */
            if (!resolve_const_default_val(NULL, def_cl, val_ad->ty, false)) continue;
            IrFunc *hash_fn = get_or_make_hasher_hash(m);
            if (!hash_fn) continue;
            IrFunc *helper = get_or_make_dict_default_slot_helper(m, val_ad->ty, hash_fn, key_bytes);
            if (!helper) continue;

            IrBlock *entry_bb = bb;
            IrB cb = {.m = m, .f = f, .block = entry_bb, .loc = ba->loc, .scope = ba->scope};
            IrBlock *bb_fast = irb_block(&cb);
            IrBlock *bb_slow = irb_block(&cb);
            IrBlock *bb_join = irb_block(&cb);
            if (bb_slow->id < skip_cap) skip_bb[bb_slow->id] = true;

            split_block_after(f, ea, bb_join);

            irb_at(&cb, entry_bb);
            IrValue *def_v = resolve_const_default_val(&cb, def_cl, val_ad->ty, true);
            if (!def_v) { f->refused = true; return changed; }
            IrValue *raw_addr = emit_bridge_raw_addr(&cb, dict_ad);
            if (!raw_addr) { f->refused = true; return changed; }
            IrValue *key_val = irb_inst(&cb, IR_LOAD_OP, &key_ad, 1,
                                        &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
            IrValue *key_w = emit_extract_key_word_b(&cb, key_val, key_field, key_bytes);
            IrValue *tmp_slot = irb_inst(&cb, IR_ALLOC_STACK_OP, NULL, 0,
                                         &(IrAttrs){.ty = raw_ty}, NULL, 0)->results[0];
            IrValue *tmp_slot_rp = irb_inst(&cb, IR_ADDRESS_TO_POINTER_OP, &tmp_slot, 1,
                                            NULL, NULL, 0)->results[0];
            IrValue *raw_rp = irb_inst(&cb, IR_ADDRESS_TO_POINTER_OP, &raw_addr, 1,
                                       NULL, NULL, 0)->results[0];
            IrValue *fref = irb_func_ref(&cb, helper);
            IrValue *ok = irb_inst(&cb, IR_APPLY_OP,
                                   (IrValue *[]){fref, raw_rp, key_w, def_v, tmp_slot_rp},
                                   5, NULL, NULL, 0)->results[0];
            irb_cond_br(&cb, ok, bb_fast, bb_slow);

            irb_at(&cb, bb_fast);
            IrValue *slot_rp = irb_inst(&cb, IR_LOAD_OP, &tmp_slot, 1,
                                        &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
            (void)irb_inst(&cb, IR_DEALLOC_STACK_OP, &tmp_slot, 1, NULL, NULL, 0);
            IrValue *slot_ad = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &slot_rp, 1,
                                        &(IrAttrs){.ty = val_ad->ty}, NULL, 0)->results[0];
            IrValue *f_orig[32], *f_new[32];
            uint32_t fmap = 0;
            f_orig[fmap] = val_ad; f_new[fmap] = slot_ad; fmap++;
            for (uint32_t k = 0; k < body_n; k++) {
                IrInst *src_i = body_insts[k];
                IrValue *ops[8];
                for (uint32_t oi = 0; oi < src_i->operand_count; oi++) {
                    IrValue *ov = src_i->operands[oi];
                    for (uint32_t mj = 0; mj < fmap; mj++) {
                        if (f_orig[mj] == ov) { ov = f_new[mj]; break; }
                    }
                    ops[oi] = ov;
                }
                const Ty *rtys[2] = {NULL, NULL};
                for (uint32_t ri = 0; ri < src_i->result_count; ri++)
                    rtys[ri] = src_i->results[ri]->ty;
                bool pass_rt = (src_i->op == IR_BUILTIN_OP);
                IrInst *ci = irb_inst(&cb, src_i->op, ops, src_i->operand_count,
                                      &src_i->at, pass_rt ? rtys : NULL,
                                      pass_rt ? src_i->result_count : 0);
                if (!ci || ci->result_count != src_i->result_count) { f->refused = true; return changed; }
                for (uint32_t ri = 0; ri < src_i->result_count && fmap < 32u; ri++) {
                    f_orig[fmap] = src_i->results[ri];
                    f_new[fmap] = ci->results[ri];
                    fmap++;
                }
            }
            irb_br(&cb, bb_join, NULL, 0);

            irb_at(&cb, bb_slow);
            (void)irb_inst(&cb, IR_DEALLOC_STACK_OP, &tmp_slot, 1, NULL, NULL, 0);
            IrInst *sba = irb_inst(&cb, IR_BEGIN_APPLY_OP, ba->operands, ba->operand_count,
                                   &ba->at, NULL, 0);
            if (!sba || sba->result_count != 2) { f->refused = true; return changed; }
            sba->at.flags |= IR_F_IMPLICIT;
            IrValue *s_orig[32], *s_new[32];
            uint32_t smap = 0;
            s_orig[smap] = val_ad; s_new[smap] = sba->results[0]; smap++;
            s_orig[smap] = tok;    s_new[smap] = sba->results[1]; smap++;
            for (uint32_t k = 0; k < body_n; k++) {
                IrInst *src_i = body_insts[k];
                IrValue *ops[8];
                for (uint32_t oi = 0; oi < src_i->operand_count; oi++) {
                    IrValue *ov = src_i->operands[oi];
                    for (uint32_t mj = 0; mj < smap; mj++) {
                        if (s_orig[mj] == ov) { ov = s_new[mj]; break; }
                    }
                    ops[oi] = ov;
                }
                const Ty *rtys[2] = {NULL, NULL};
                for (uint32_t ri = 0; ri < src_i->result_count; ri++)
                    rtys[ri] = src_i->results[ri]->ty;
                bool pass_rt = (src_i->op == IR_BUILTIN_OP);
                IrInst *ci = irb_inst(&cb, src_i->op, ops, src_i->operand_count,
                                      &src_i->at, pass_rt ? rtys : NULL,
                                      pass_rt ? src_i->result_count : 0);
                if (!ci || ci->result_count != src_i->result_count) { f->refused = true; return changed; }
                for (uint32_t ri = 0; ri < src_i->result_count && smap < 32u; ri++) {
                    s_orig[smap] = src_i->results[ri];
                    s_new[smap] = ci->results[ri];
                    smap++;
                }
            }
            (void)irb_inst(&cb, IR_END_APPLY_OP, &sba->results[1], 1, NULL, NULL, 0);
            irb_br(&cb, bb_join, NULL, 0);

            /* split_block_after already unlinked ea; drop its operand uses, then remove body and ba. */
            for (uint32_t oi = 0; oi < ea->operand_count; oi++) ea->operands[oi]->uses--;
            for (uint32_t k = body_n; k > 0; k--)
                ir_remove(body_insts[k - 1]);
            ir_remove(ba);

            ir_preds(f);
            changed = true;
            rewrites++;
            break;
        }
    }
    return changed;
}

static bool try_specialize_dict_subscript(IrModule *m, IrFunc *f, IrInst *call, Arena *arena,
                                          IrInst **slow_call_out) {
    if (!call || call->op != IR_APPLY_OP || !call->at.subs) return false;
    const IrValue *cv = call->operands[0];
    if (!cv || !cv->def || cv->def->op != IR_FUNCTION_REF_OP || !cv->def->at.func ||
        !cv->def->at.func->symbol)
        return false;
    const char *sym = cv->def->at.func->symbol;
    if (strcmp(sym, k_sym_dict_get) == 0) {
        if (call->at.subs->sig && call->at.subs->sig->param_count == 2 &&
            is_swift_string_16(m, call->at.subs->types[0]))
            return try_specialize_dict_str_get(m, f, call, arena, slow_call_out);
        return try_specialize_dict_get(m, f, call, arena, slow_call_out);
    }
    if (strcmp(sym, k_sym_dict_set) == 0) {
        if (call->at.subs->sig && call->at.subs->sig->param_count == 2 &&
            is_swift_string_16(m, call->at.subs->types[0]))
            return try_specialize_dict_str_set(m, f, call, arena, slow_call_out);
        return try_specialize_dict_set(m, f, call, arena, slow_call_out);
    }
    return false;
}

/* ---- Part E2: Concrete Set<T> count / contains / insert fast paths ---- */

static IrValue *emit_load_word_at(IrB *cb, IrValue *base_w, int64_t off);
static IrValue *emit_load_set_mask(IrB *cb, IrValue *base_w);
static IrValue *emit_load_set_bm_mask(IrB *cb, IrValue *base_w);

/* Returns Word status: 0 = non-native (slow path), 1 = miss, 2 = hit. */
static IrFunc *get_or_make_set_contains_helper(IrModule *m, IrFunc *es_fn) {
    static const char *const sym = "__rapidc_set_try_contains_w";
    IrFunc *fn = ir_find_func(m, sym);
    if (fn) return fn->refused ? NULL : fn;
    (void)es_fn;

    const Ty *word_ty = ty_builtin(m->cx, "Word");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");

    IrSlotTy params[4] = {
        {.ty = word_ty, .conv = IR_IN_TRIVIAL},
        {.ty = word_ty, .conv = IR_IN_TRIVIAL},
        {.ty = word_ty, .conv = IR_IN_TRIVIAL},
        {.ty = word_ty, .conv = IR_IN_TRIVIAL},
    };
    IrSlotTy res = {.ty = word_ty, .conv = IR_OUT_TRIVIAL};
    IrSig s = {
        .rep = IR_REP_THIN,
        .params = params, .param_count = 4,
        .results = &res, .result_count = 1,
    };
    const IrSig *sig = ir_sig(m->cx, &s);
    if (!sig) return NULL;
    fn = ir_func(m, sym, IR_PRIVATE, sig, NULL);
    if (!fn) return NULL;
    fn->stage = IR_CANONICAL;
    fn->is_declaration = false;

    IrB cb = {.m = m, .f = fn, .block = NULL};
    IrBlock *bb0 = irb_block(&cb);
    IrBlock *bb_slow = irb_block(&cb);
    IrBlock *bb_nat = irb_block(&cb);
    IrBlock *bb_do_probe = irb_block(&cb);
    IrBlock *bb_found = irb_block(&cb);
    IrBlock *bb_miss = irb_block(&cb);
    IrBlock *bb_empty_miss = irb_block(&cb);

    IrValue *bits = irb_param(&cb, bb0, word_ty, false, IR_NONE);
    IrValue *key_w = irb_param(&cb, bb0, word_ty, false, IR_NONE);
    IrValue *ex0 = irb_param(&cb, bb0, word_ty, false, IR_NONE);
    IrValue *ex1 = irb_param(&cb, bb0, word_ty, false, IR_NONE);
    (void)irb_param(&cb, bb_found, word_ty, false, IR_NONE);
    (void)irb_param(&cb, bb_miss, word_ty, false, IR_NONE);

    irb_at(&cb, bb0);
    IrValue *is_bad = emit_dict_nonnative_check(&cb, bits);
    irb_cond_br(&cb, is_bad, bb_slow, bb_nat);

    irb_at(&cb, bb_slow);
    irb_return(&cb, emit_word_lit(&cb, 0));

    irb_at(&cb, bb_nat);
    IrValue *base_w = emit_word_bin(&cb, "and_Word", bits,
                                    emit_word_lit(&cb, SPEC_BRIDGE_ADDR_MASK), word_ty);
    IrValue *cnt = emit_load_word_at(&cb, base_w, SPEC_SET_COUNT_OFFSET);
    IrValue *zero = emit_word_lit(&cb, 0);
    IrValue *is_empty = emit_word_bin(&cb, "cmp_eq_Word", cnt, zero, i1_ty);
    irb_cond_br(&cb, is_empty, bb_empty_miss, bb_do_probe);

    irb_at(&cb, bb_empty_miss);
    irb_br(&cb, bb_miss, &zero, 1);

    irb_at(&cb, bb_do_probe);
    IrValue *seed = emit_load_word_at(&cb, base_w, SPEC_SET_SEED_OFFSET);
    IrValue *mask = emit_load_set_mask(&cb, base_w);
    IrValue *elems_w = emit_load_word_at(&cb, base_w, SPEC_SET_ELEMS_OFFSET);
    IrValue *bitmap_w = emit_word_bin(&cb, "add_Word", base_w,
                                      emit_word_lit(&cb, (uint64_t)SPEC_SET_BITMAP_OFFSET), word_ty);
    IrValue *iv0 = NULL, *iv1 = NULL, *iv2 = NULL, *iv3 = NULL;
    emit_sip_init_state_xy(&cb, ex0, ex1, seed, &iv0, &iv1, &iv2, &iv3);
    emit_hash_table_probe_sip_preloaded_ex(&cb, iv0, iv1, iv2, iv3, mask, bitmap_w, elems_w,
                                           key_w, bb_found, bb_miss, NULL, false);

    irb_at(&cb, bb_found);
    irb_return(&cb, emit_word_lit(&cb, 2));

    irb_at(&cb, bb_miss);
    irb_return(&cb, emit_word_lit(&cb, 1));

    ir_preds(fn);
    sink_shift_literals(fn);
    if (!ir_verify_func(m, fn)) { fn->refused = true; return NULL; }
    return fn;
}

/* Returns Word status: 0 = slow path (non-native/shared/full),
 * 1 = already present (inserted=false), 2 = inserted (inserted=true). */
static IrFunc *get_or_make_set_insert_helper(IrModule *m, IrFunc *hash_fn) {
    static const char *const sym = "__rapidc_set_try_insert_w";
    IrFunc *fn = ir_find_func(m, sym);
    if (fn) return fn->refused ? NULL : fn;

    const Ty *word_ty = ty_builtin(m->cx, "Word");
    const Ty *raw_ty = ty_builtin(m->cx, "RawPointer");
    const Ty *bridge_ty = ty_builtin(m->cx, "BridgeObject");
    const Ty *i32_ty = ty_builtin(m->cx, "Int32");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");

    IrSlotTy params[4] = {
        {.ty = raw_ty, .conv = IR_IN_TRIVIAL},
        {.ty = word_ty, .conv = IR_IN_TRIVIAL},
        {.ty = word_ty, .conv = IR_IN_TRIVIAL},
        {.ty = word_ty, .conv = IR_IN_TRIVIAL},
    };
    IrSlotTy res = {.ty = word_ty, .conv = IR_OUT_TRIVIAL};
    IrSig s = {
        .rep = IR_REP_THIN,
        .params = params, .param_count = 4,
        .results = &res, .result_count = 1,
    };
    const IrSig *sig = ir_sig(m->cx, &s);
    if (!sig) return NULL;
    fn = ir_func(m, sym, IR_PRIVATE, sig, NULL);
    if (!fn) return NULL;
    fn->stage = IR_CANONICAL;
    fn->is_declaration = false;

    IrB cb = {.m = m, .f = fn, .block = NULL};
    IrBlock *bb0 = irb_block(&cb);
    IrBlock *bb_slow = irb_block(&cb);
    IrBlock *bb_chk_uniq = irb_block(&cb);
    IrBlock *bb_nat = irb_block(&cb);
    IrBlock *bb_found = irb_block(&cb);
    IrBlock *bb_miss = irb_block(&cb);
    IrBlock *bb_insert = irb_block(&cb);

    IrValue *raw_rp = irb_param(&cb, bb0, raw_ty, false, IR_NONE);
    IrValue *key_w = irb_param(&cb, bb0, word_ty, false, IR_NONE);
    IrValue *ex0 = irb_param(&cb, bb0, word_ty, false, IR_NONE);
    IrValue *ex1 = irb_param(&cb, bb0, word_ty, false, IR_NONE);
    (void)irb_param(&cb, bb_found, word_ty, false, IR_NONE);
    IrValue *miss_b = irb_param(&cb, bb_miss, word_ty, false, IR_NONE);

    irb_at(&cb, bb0);
    IrValue *raw_addr = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &raw_rp, 1,
                                 &(IrAttrs){.ty = bridge_ty}, NULL, 0)->results[0];
    IrValue *bits = emit_load_bridge_bits_from_addr(&cb, raw_addr);
    IrValue *is_bad = emit_dict_nonnative_check(&cb, bits);
    irb_cond_br(&cb, is_bad, bb_slow, bb_chk_uniq);

    irb_at(&cb, bb_slow);
    irb_return(&cb, emit_word_lit(&cb, 0));

    irb_at(&cb, bb_chk_uniq);
    IrValue *base_w = emit_word_bin(&cb, "and_Word", bits,
                                    emit_word_lit(&cb, SPEC_BRIDGE_ADDR_MASK), word_ty);
    IrValue *base_ptr = irb_inst(&cb, IR_BUILTIN_OP, &base_w, 1,
                                 &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")},
                                 &raw_ty, 1)->results[0];
    IrFunc *uniq_fn = get_or_make_is_unique_native(m);
    IrValue *is_u = NULL;
    if (uniq_fn) {
        IrValue *ufref = irb_func_ref(&cb, uniq_fn);
        IrValue *uops[2] = {ufref, base_ptr};
        is_u = irb_inst(&cb, IR_APPLY_OP, uops, 2, NULL, NULL, 0)->results[0];
    } else {
        is_u = irb_inst(&cb, IR_IS_UNIQUE_OP, &raw_addr, 1, NULL, NULL, 0)->results[0];
    }
    irb_cond_br(&cb, is_u, bb_nat, bb_slow);

    irb_at(&cb, bb_nat);
    (void)hash_fn;
    IrValue *seed = emit_load_word_at(&cb, base_w, SPEC_SET_SEED_OFFSET);
    IrValue *mask = emit_load_set_mask(&cb, base_w);
    IrValue *elems_w = emit_load_word_at(&cb, base_w, SPEC_SET_ELEMS_OFFSET);
    IrValue *bitmap_w = emit_word_bin(&cb, "add_Word", base_w,
                                      emit_word_lit(&cb, (uint64_t)SPEC_SET_BITMAP_OFFSET), word_ty);
    IrValue *iv0 = NULL, *iv1 = NULL, *iv2 = NULL, *iv3 = NULL;
    emit_sip_init_state_xy(&cb, ex0, ex1, seed, &iv0, &iv1, &iv2, &iv3);
    emit_hash_table_probe_sip_preloaded_ex(&cb, iv0, iv1, iv2, iv3, mask, bitmap_w, elems_w,
                                           key_w, bb_found, bb_miss, NULL, false);

    irb_at(&cb, bb_found);
    irb_return(&cb, emit_word_lit(&cb, 1));

    irb_at(&cb, bb_miss);
    IrValue *cnt_a = emit_dict_field_addr(&cb, base_ptr, SPEC_SET_COUNT_OFFSET, word_ty);
    IrValue *cnt = irb_inst(&cb, IR_LOAD_OP, &cnt_a, 1,
                            &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *cap_a = emit_dict_field_addr(&cb, base_ptr, SPEC_SET_CAP_OFFSET, word_ty);
    IrValue *cap = irb_inst(&cb, IR_LOAD_OP, &cap_a, 1,
                            &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *has_cap = emit_word_bin(&cb, "cmp_slt_Word", cnt, cap, i1_ty);
    IrBlock *bb_full = irb_block(&cb);
    irb_cond_br(&cb, has_cap, bb_insert, bb_full);

    irb_at(&cb, bb_full);
    /* Native, unique, key absent, count >= cap: signal fast resize path. */
    irb_return(&cb, emit_word_lit(&cb, 3));

    irb_at(&cb, bb_insert);
    IrValue *one = emit_word_lit(&cb, 1);
    IrValue *w_off = emit_word_bin(&cb, "shl_Word",
                                   emit_word_bin(&cb, "lshr_Word", miss_b, emit_word_lit(&cb, 6), word_ty),
                                   emit_word_lit(&cb, 3), word_ty);
    IrValue *w_addr_w = emit_word_bin(&cb, "add_Word", bitmap_w, w_off, word_ty);
    IrValue *w_rp = irb_inst(&cb, IR_BUILTIN_OP, &w_addr_w, 1,
                             &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")}, &raw_ty, 1)->results[0];
    IrValue *w_addr = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &w_rp, 1,
                               &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
    IrValue *word = irb_inst(&cb, IR_LOAD_OP, &w_addr, 1,
                             &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *b_idx = emit_word_bin(&cb, "and_Word", miss_b, emit_word_lit(&cb, 63), word_ty);
    IrValue *nword = emit_word_bin(&cb, "or_Word", word,
                                   emit_word_bin(&cb, "shl_Word", one, b_idx, word_ty), word_ty);
    IrValue *ws_ops[2] = {nword, w_addr};
    (void)irb_inst(&cb, IR_STORE_OP, ws_ops, 2, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);

    IrValue *e_addr_w = emit_word_bin(&cb, "add_Word", elems_w,
                                      emit_word_bin(&cb, "shl_Word", miss_b, emit_word_lit(&cb, 3), word_ty), word_ty);
    IrValue *e_rp = irb_inst(&cb, IR_BUILTIN_OP, &e_addr_w, 1,
                             &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")}, &raw_ty, 1)->results[0];
    IrValue *e_slot = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &e_rp, 1,
                               &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
    IrValue *es_ops[2] = {key_w, e_slot};
    (void)irb_inst(&cb, IR_STORE_OP, es_ops, 2, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);

    IrValue *ncnt = emit_word_bin(&cb, "add_Word", cnt, one, word_ty);
    IrValue *cs_ops[2] = {ncnt, cnt_a};
    (void)irb_inst(&cb, IR_STORE_OP, cs_ops, 2, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);

    /* Bump _age (Int32 at +36) to preserve mutation invalidation semantics. */
    IrValue *age_a = emit_dict_field_addr(&cb, base_ptr, SPEC_SET_AGE_OFFSET, i32_ty);
    IrValue *age = irb_inst(&cb, IR_LOAD_OP, &age_a, 1,
                            &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *one32 = irb_inst(&cb, IR_INTEGER_LITERAL_OP, NULL, 0,
                              &(IrAttrs){.ty = i32_ty, .text = sv_from_cstr("1")},
                              NULL, 0)->results[0];
    IrValue *aops[2] = {age, one32};
    IrValue *nage = irb_inst(&cb, IR_BUILTIN_OP, aops, 2,
                             &(IrAttrs){.text = sv_from_cstr("add_Int32")},
                             &i32_ty, 1)->results[0];
    IrValue *as_ops[2] = {nage, age_a};
    (void)irb_inst(&cb, IR_STORE_OP, as_ops, 2, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);

    irb_return(&cb, emit_word_lit(&cb, 2));

    ir_preds(fn);
    sink_shift_literals(fn);
    if (!ir_verify_func(m, fn)) { fn->refused = true; return NULL; }
    return fn;
}

static bool try_specialize_set_count(IrModule *m, IrFunc *f, IrInst *call, Arena *arena,
                                     IrInst **slow_call_out) {
    if (call->result_count != 1 || call->operand_count != 2) return false;
    IrValue *self_set = call->operands[1];
    if (!is_swift_set(self_set->ty, NULL)) return false;
    if (!can_extract_array_raw_bits(m, self_set->ty)) return false;
    bool consumes_self = false;
    if (!self_set->is_addr && self_set->own == IR_OWNED) {
        const IrFunc *cf = call->operands[0]->def->at.func;
        if (!cf || !cf->sig || !cf->sig->param_count) return false;
        IrConv sc = cf->sig->params[cf->sig->param_count - 1u].conv;
        if (sc == IR_IN_OWNED) consumes_self = true;
        else if (sc != IR_IN_GUARANTEED) return false;
    }
    const Ty *int_ty = call->results[0]->ty;
    if (!is_swift_nominal(int_ty, "Int") || is_value_scope_pinned(m, f, call->results[0]))
        return false;
    const Dcl *int_decl = ty_decl(int_ty);
    DclList ifields;
    if (!int_decl || !dcl_fields(m->cx, int_decl, &ifields) || ifields.count != 1) return false;
    const Ty *i64_ty = ty_of_member(m->cx, int_ty, ifields.items[0], NULL);
    if (!i64_ty || i64_ty->kind != TY_BUILTIN || !sv_eq_cstr(i64_ty->as.builtin, "Int64"))
        return false;

    const Ty *word_ty = ty_builtin(m->cx, "Word");
    const Ty *raw_ty = ty_builtin(m->cx, "RawPointer");

    IrBlock *entry_bb = call->block;
    IrB cb = {.m = m, .f = f, .block = entry_bb, .loc = call->loc, .scope = call->scope};
    IrBlock *bb_slow = irb_block(&cb);
    IrBlock *bb_nat = irb_block(&cb);
    IrBlock *bb_join = irb_block(&cb);
    IrValue *join_res = irb_param(&cb, bb_join, int_ty, false, IR_NONE);

    replace_value_and_scopes(f, arena, call->results[0], join_res);
    split_block_after(f, call, bb_join);

    irb_at(&cb, entry_bb);
    IrValue *bits = NULL;
    if (self_set->is_addr) {
        IrValue *raw_addr = emit_bridge_raw_addr(&cb, self_set);
        if (!raw_addr) { f->refused = true; return false; }
        bits = emit_load_bridge_bits_from_addr(&cb, raw_addr);
    } else {
        bits = emit_array_raw_bits(&cb, self_set);
    }
    if (!bits) { f->refused = true; return false; }
    IrValue *is_bad = emit_dict_nonnative_check(&cb, bits);
    irb_cond_br(&cb, is_bad, bb_slow, bb_nat);

    irb_at(&cb, bb_nat);
    IrValue *base_w = emit_word_bin(&cb, "and_Word", bits,
                                    emit_word_lit(&cb, SPEC_BRIDGE_ADDR_MASK), word_ty);
    IrValue *base_ptr = irb_inst(&cb, IR_BUILTIN_OP, &base_w, 1,
                                 &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")},
                                 &raw_ty, 1)->results[0];
    IrValue *cnt_a = emit_dict_field_addr(&cb, base_ptr, SPEC_SET_COUNT_OFFSET, word_ty);
    IrValue *cnt_w = irb_inst(&cb, IR_LOAD_OP, &cnt_a, 1,
                              &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *cnt_64 = irb_inst(&cb, IR_BUILTIN_OP, &cnt_w, 1,
                               &(IrAttrs){.text = sv_from_cstr("zextOrBitCast_Word_Int64")},
                               &i64_ty, 1)->results[0];
    IrValue *cnt_i = irb_inst(&cb, IR_STRUCT_OP, &cnt_64, 1,
                              &(IrAttrs){.ty = int_ty}, NULL, 0)->results[0];
    if (consumes_self) irb_destroy(&cb, self_set);
    irb_br(&cb, bb_join, &cnt_i, 1);

    irb_at(&cb, bb_slow);
    IrInst *sc = NULL;
    if (!clone_call_into_block(&cb, call, &sc)) { f->refused = true; return false; }
    if (slow_call_out) *slow_call_out = sc;
    irb_br(&cb, bb_join, &sc->results[0], 1);

    for (uint32_t n = 0; n < call->operand_count; n++) call->operands[n]->uses--;
    ir_preds(f);
    return true;
}

static bool try_specialize_set_contains(IrModule *m, IrFunc *f, IrInst *call, Arena *arena,
                                        IrInst **slow_call_out) {
    if (call->result_count != 1 || call->operand_count != 3) return false;
    const Substs *subs = call->at.subs;
    if (!subs || !subs->sig || subs->sig->param_count != 1) return false;
    const Ty *elem_ty = subs->types[0];
    const Dcl *key_field = NULL;
    if (!is_hasher_word_key(m, elem_ty, &key_field)) return false;

    IrValue *key_arg = call->operands[1];
    IrValue *self_set = call->operands[2];
    const Ty *set_el = NULL;
    if (!is_swift_set(self_set->ty, &set_el) || set_el != elem_ty) return false;
    if (!can_extract_array_raw_bits(m, self_set->ty)) return false;
    bool consumes_self = false;
    if (!self_set->is_addr && self_set->own == IR_OWNED) {
        const IrFunc *cf = call->operands[0]->def->at.func;
        if (!cf || !cf->sig || !cf->sig->param_count) return false;
        IrConv sc = cf->sig->params[cf->sig->param_count - 1u].conv;
        if (sc == IR_IN_OWNED) consumes_self = true;
        else if (sc != IR_IN_GUARANTEED) return false;
    }
    const Ty *bool_ty = call->results[0]->ty;
    if (!is_swift_bool(bool_ty) || is_value_scope_pinned(m, f, call->results[0])) return false;

    IrFunc *es_fn = get_or_make_hasher_exec_seed(m);
    if (!es_fn) return false;
    IrFunc *helper = get_or_make_set_contains_helper(m, es_fn);
    if (!helper) return false;
    IrValue *ex0 = NULL, *ex1 = NULL;
    if (!get_or_emit_exec_seed_in_entry(f, call, es_fn, &ex0, &ex1)) return false;

    const Ty *i1_ty = ty_builtin(m->cx, "Int1");

    IrBlock *entry_bb = call->block;
    IrB cb = {.m = m, .f = f, .block = entry_bb, .loc = call->loc, .scope = call->scope};
    IrBlock *bb_slow = irb_block(&cb);
    IrBlock *bb_nat = irb_block(&cb);
    IrBlock *bb_join = irb_block(&cb);
    IrValue *join_res = irb_param(&cb, bb_join, bool_ty, false, IR_NONE);

    replace_value_and_scopes(f, arena, call->results[0], join_res);
    split_block_after(f, call, bb_join);

    irb_at(&cb, entry_bb);
    IrValue *bits = NULL;
    if (self_set->is_addr) {
        IrValue *raw_addr = emit_bridge_raw_addr(&cb, self_set);
        if (!raw_addr) { f->refused = true; return false; }
        bits = emit_load_bridge_bits_from_addr(&cb, raw_addr);
    } else {
        bits = emit_array_raw_bits(&cb, self_set);
    }
    if (!bits) { f->refused = true; return false; }
    IrValue *key_val = key_arg->is_addr
        ? irb_inst(&cb, IR_LOAD_OP, &key_arg, 1,
                   &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0]
        : key_arg;
    IrValue *key_w = emit_extract_key_word(&cb, key_val, key_field);
    IrValue *fref = irb_func_ref(&cb, helper);
    IrValue *hops[5] = {fref, bits, key_w, ex0, ex1};
    IrValue *st = irb_inst(&cb, IR_APPLY_OP, hops, 5, NULL, NULL, 0)->results[0];
    IrValue *is_slow = emit_word_bin(&cb, "cmp_eq_Word", st, emit_word_lit(&cb, 0), i1_ty);
    irb_cond_br(&cb, is_slow, bb_slow, bb_nat);

    irb_at(&cb, bb_nat);
    IrValue *hit_b = emit_word_bin(&cb, "cmp_eq_Word", st, emit_word_lit(&cb, 2), i1_ty);
    IrValue *res_bool = irb_inst(&cb, IR_STRUCT_OP, &hit_b, 1,
                                 &(IrAttrs){.ty = bool_ty}, NULL, 0)->results[0];
    if (consumes_self) irb_destroy(&cb, self_set);
    irb_br(&cb, bb_join, &res_bool, 1);

    irb_at(&cb, bb_slow);
    IrInst *sc = NULL;
    if (!clone_call_into_block(&cb, call, &sc)) { f->refused = true; return false; }
    if (slow_call_out) *slow_call_out = sc;
    irb_br(&cb, bb_join, &sc->results[0], 1);

    for (uint32_t n = 0; n < call->operand_count; n++) call->operands[n]->uses--;
    ir_preds(f);
    return true;
}

static IrFunc *get_or_make_set_init_min_cap(IrModule *m, const Ty *set_ty,
                                            const Ty *int_ty, const GenSig *hash_gsig);
static IrFunc *get_or_make_set_rehash_insert_helper(IrModule *m);

/* The capacity initializer is a method with a thin metatype. Keep that
 * argument in IR even though it occupies no physical parameter slot. */
static const Ty *set_metatype(OneCx *cx, const Ty *set) {
    return ty_metatype_as(cx, ty_metatype(cx, set), TY_META_THIN);
}

static IrValue *emit_set_init(IrB *b, IrFunc *init, const Substs *subs,
                              const Ty *set_ty, IrValue *capacity) {
    IrValue *args[] = {capacity, irb_metatype(b, set_metatype(b->m->cx, set_ty))};
    return irb_apply(b, irb_func_ref(b, init), subs, args, 2, 0);
}

static bool try_specialize_set_insert(IrModule *m, IrFunc *f, IrInst *call, Arena *arena,
                                      IrInst **slow_call_out) {
    /* Swift lowers Set<Int>.insert(_:) to (inserted: Bool, memberAfterInsert: @out Element):
     *   res=1 (Bool), ops=4 (fref, @out member_addr, @in new_member_addr, @inout self_addr).
     * Also support fully-indirect (res=0, ops=4) and fully-direct (res=1, ops=3). */
    bool is_mixed = (call->result_count == 1 && call->operand_count == 4);
    bool is_ind = (call->result_count == 0 && call->operand_count == 4);
    bool is_dir = (call->result_count == 1 && call->operand_count == 3);
    if (!is_mixed && !is_ind && !is_dir) return false;
    const Substs *subs = call->at.subs;
    if (!subs || !subs->sig || subs->sig->param_count != 1) return false;
    const Ty *elem_ty = subs->types[0];
    const Dcl *key_field = NULL;
    if (!is_hasher_word_key(m, elem_ty, &key_field)) return false;

    IrValue *out_arg = (is_mixed || is_ind) ? call->operands[1] : NULL;
    IrValue *key_arg = call->operands[(is_mixed || is_ind) ? 2 : 1];
    IrValue *self_addr = call->operands[(is_mixed || is_ind) ? 3 : 2];
    const Ty *bool_ty = NULL;
    const Ty *tup_ty = NULL;
    if (is_mixed) {
        bool_ty = call->results[0]->ty;
        if (!is_swift_bool(bool_ty) || !out_arg->is_addr || out_arg->ty != elem_ty) return false;
    } else {
        tup_ty = is_ind ? out_arg->ty : call->results[0]->ty;
        if (!tup_ty || tup_ty->kind != TY_TUPLE || tup_ty->as.tuple.count != 2) return false;
        bool_ty = tup_ty->as.tuple.elems[0].type;
        if (!is_swift_bool(bool_ty) || tup_ty->as.tuple.elems[1].type != elem_ty) return false;
        if (is_ind && !out_arg->is_addr) return false;
    }
    const Ty *set_el = NULL;
    if (!self_addr->is_addr || !is_swift_set(self_addr->ty, &set_el) || set_el != elem_ty)
        return false;
    if (!can_extract_array_raw_bits(m, self_addr->ty)) return false;
    if ((is_dir || is_mixed) && is_value_scope_pinned(m, f, call->results[0])) return false;

    IrFunc *es_fn = get_or_make_hasher_exec_seed(m);
    if (!es_fn) return false;
    IrFunc *helper = get_or_make_set_insert_helper(m, es_fn);
    if (!helper) return false;
    IrValue *ex0 = NULL, *ex1 = NULL;
    if (!get_or_emit_exec_seed_in_entry(f, call, es_fn, &ex0, &ex1)) return false;

    const Ty *i1_ty = ty_builtin(m->cx, "Int1");

    IrBlock *entry_bb = call->block;
    IrB cb = {.m = m, .f = f, .block = entry_bb, .loc = call->loc, .scope = call->scope};
    IrBlock *bb_slow = irb_block(&cb);
    IrBlock *bb_fast = irb_block(&cb);
    IrBlock *bb_join = irb_block(&cb);
    const Ty *join_ty = is_mixed ? bool_ty : (is_dir ? tup_ty : NULL);
    IrValue *join_res = join_ty ? irb_param(&cb, bb_join, join_ty, false, IR_NONE) : NULL;

    if (join_res) replace_value_and_scopes(f, arena, call->results[0], join_res);
    split_block_after(f, call, bb_join);

    irb_at(&cb, entry_bb);
    IrValue *raw_addr = emit_bridge_raw_addr(&cb, self_addr);
    if (!raw_addr) { f->refused = true; return false; }
    IrValue *raw_rp = irb_inst(&cb, IR_ADDRESS_TO_POINTER_OP, &raw_addr, 1, NULL, NULL, 0)->results[0];
    IrValue *key_val = key_arg->is_addr
        ? irb_inst(&cb, IR_LOAD_OP, &key_arg, 1,
                   &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0]
        : key_arg;
    IrValue *key_w = emit_extract_key_word(&cb, key_val, key_field);
    IrValue *fref = irb_func_ref(&cb, helper);
    IrValue *hops[5] = {fref, raw_rp, key_w, ex0, ex1};
    IrValue *st = irb_inst(&cb, IR_APPLY_OP, hops, 5, NULL, NULL, 0)->results[0];
    IrBlock *bb_chk_grow = irb_block(&cb);
    IrValue *is_slow = emit_word_bin(&cb, "cmp_eq_Word", st, emit_word_lit(&cb, 0), i1_ty);
    irb_cond_br(&cb, is_slow, bb_slow, bb_chk_grow);

    /* Fast resize when st == 3 (native, unique, key absent, count >= cap). */
    const Ty *word_ty = ty_builtin(m->cx, "Word");
    const Dcl *int_decl = dcl_known(m->cx, DCL_K_INT);
    const Ty *int_ty = int_decl ? ty_nominal(m->cx, int_decl, NULL, 0) : NULL;
    const Ty *i64_ty = NULL;
    if (int_decl && int_ty) {
        DclList ifields;
        if (dcl_fields(m->cx, int_decl, &ifields) && ifields.count == 1) {
            const Ty *ft = ty_of_member(m->cx, int_ty, ifields.items[0], NULL);
            if (ft && ft->kind == TY_BUILTIN && sv_eq_cstr(ft->as.builtin, "Int64"))
                i64_ty = ft;
        }
    }
    IrFunc *init_fn = (i64_ty && subs->sig->conf_count == 1)
        ? get_or_make_set_init_min_cap(m, self_addr->ty, int_ty, subs->sig)
        : NULL;
    IrFunc *rehash_fn = init_fn ? get_or_make_set_rehash_insert_helper(m) : NULL;

    irb_at(&cb, bb_chk_grow);
    IrValue *is_grow = emit_word_bin(&cb, "cmp_eq_Word", st, emit_word_lit(&cb, 3), i1_ty);
    if (rehash_fn) {
        IrBlock *bb_grow = irb_block(&cb);
        IrBlock *bb_grow_go = irb_block(&cb);
        IrBlock *bb_grow_ok = irb_block(&cb);
        IrBlock *bb_grow_fail = irb_block(&cb);
        IrBlock *bb_grow_cap = irb_block(&cb);
        IrBlock *bb_gsmall = irb_block(&cb);
        IrBlock *bb_gbig = irb_block(&cb);
        irb_cond_br(&cb, is_grow, bb_grow, bb_fast);

        irb_at(&cb, bb_grow);
        IrValue *old_bits = emit_load_bridge_bits_from_addr(&cb, raw_addr);
        IrValue *old_p = emit_word_bin(&cb, "and_Word", old_bits,
                                       emit_word_lit(&cb, SPEC_BRIDGE_ADDR_MASK), word_ty);
        IrValue *old_cnt = emit_load_word_at(&cb, old_p, SPEC_SET_COUNT_OFFSET);
        IrValue *too_big = emit_word_bin(&cb, "cmp_uge_Word", old_cnt,
                                         emit_word_lit(&cb, UINT64_C(0x10000000)), i1_ty);
        irb_cond_br(&cb, too_big, bb_slow, bb_grow_cap);

        irb_at(&cb, bb_grow_cap);
        IrValue *min_cap = irb_param(&cb, bb_grow_go, word_ty, false, IR_NONE);
        irb_cond_br(&cb, emit_word_bin(&cb, "cmp_ult_Word", old_cnt, emit_word_lit(&cb, 4), i1_ty),
                    bb_gsmall, bb_gbig);
        irb_at(&cb, bb_gsmall);
        irb_br(&cb, bb_grow_go, (IrValue *[]){emit_word_lit(&cb, 8)}, 1);
        irb_at(&cb, bb_gbig);
        irb_br(&cb, bb_grow_go, (IrValue *[]){emit_word_bin(&cb, "shl_Word", old_cnt, emit_word_lit(&cb, 1), word_ty)}, 1);

        irb_at(&cb, bb_grow_go);
        IrValue *mc64 = irb_inst(&cb, IR_BUILTIN_OP, &min_cap, 1,
                                 &(IrAttrs){.text = sv_from_cstr("zextOrBitCast_Word_Int64")},
                                 &i64_ty, 1)->results[0];
        IrValue *mc_i = irb_inst(&cb, IR_STRUCT_OP, &mc64, 1, &(IrAttrs){.ty = int_ty}, NULL, 0)->results[0];
        IrValue *new_set = emit_set_init(&cb, init_fn, subs, self_addr->ty, mc_i);
        IrValue *new_bits = emit_array_raw_bits(&cb, new_set);
        if (!new_bits) { f->refused = true; return false; }
        IrValue *rref = irb_func_ref(&cb, rehash_fn);
        IrValue *rok = irb_inst(&cb, IR_APPLY_OP, (IrValue *[]){rref, new_bits, old_bits, key_w, ex0, ex1}, 6,
                                NULL, NULL, 0)->results[0];
        irb_cond_br(&cb, emit_word_bin(&cb, "cmp_ne_Word", rok, emit_word_lit(&cb, 0), i1_ty),
                    bb_grow_ok, bb_grow_fail);

        irb_at(&cb, bb_grow_fail);
        irb_destroy(&cb, new_set);
        irb_br(&cb, bb_slow, NULL, 0);

        irb_at(&cb, bb_grow_ok);
        IrValue *old_set = irb_inst(&cb, IR_LOAD_OP, &self_addr, 1,
                                    &(IrAttrs){.flags = IR_F_TAKE}, NULL, 0)->results[0];
        (void)irb_inst(&cb, IR_STORE_OP, (IrValue *[]){new_set, self_addr}, 2,
                       &(IrAttrs){.flags = IR_F_INIT}, NULL, 0);
        irb_destroy(&cb, old_set);
        IrValue *true_i1 = irb_inst(&cb, IR_INTEGER_LITERAL_OP, NULL, 0,
                                    &(IrAttrs){.ty = i1_ty, .text = sv_from_cstr("1")}, NULL, 0)->results[0];
        IrValue *t_bool = irb_inst(&cb, IR_STRUCT_OP, &true_i1, 1,
                                   &(IrAttrs){.ty = bool_ty}, NULL, 0)->results[0];
        if (is_mixed) {
            (void)irb_inst(&cb, IR_STORE_OP, (IrValue *[]){key_val, out_arg}, 2,
                           &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
            irb_br(&cb, bb_join, &t_bool, 1);
        } else if (is_dir) {
            IrValue *tv = irb_inst(&cb, IR_TUPLE_OP, (IrValue *[]){t_bool, key_val}, 2,
                                   &(IrAttrs){.ty = tup_ty}, NULL, 0)->results[0];
            irb_br(&cb, bb_join, &tv, 1);
        } else {
            IrValue *e0 = irb_inst(&cb, IR_TUPLE_ELEMENT_ADDR_OP, &out_arg, 1,
                                   &(IrAttrs){.index = 0}, NULL, 0)->results[0];
            IrValue *e1 = irb_inst(&cb, IR_TUPLE_ELEMENT_ADDR_OP, &out_arg, 1,
                                   &(IrAttrs){.index = 1}, NULL, 0)->results[0];
            (void)irb_inst(&cb, IR_STORE_OP, (IrValue *[]){t_bool, e0}, 2,
                           &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
            (void)irb_inst(&cb, IR_STORE_OP, (IrValue *[]){key_val, e1}, 2,
                           &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
            irb_br(&cb, bb_join, NULL, 0);
        }
    } else {
        irb_cond_br(&cb, is_grow, bb_slow, bb_fast);
    }

    irb_at(&cb, bb_fast);
    IrValue *ins_b = emit_word_bin(&cb, "cmp_eq_Word", st, emit_word_lit(&cb, 2), i1_ty);
    IrValue *ins_bool = irb_inst(&cb, IR_STRUCT_OP, &ins_b, 1,
                                 &(IrAttrs){.ty = bool_ty}, NULL, 0)->results[0];
    if (is_mixed) {
        (void)irb_inst(&cb, IR_STORE_OP, (IrValue *[]){key_val, out_arg}, 2,
                       &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
        irb_br(&cb, bb_join, &ins_bool, 1);
    } else if (is_dir) {
        IrValue *tops[2] = {ins_bool, key_val};
        IrValue *tv = irb_inst(&cb, IR_TUPLE_OP, tops, 2,
                               &(IrAttrs){.ty = tup_ty}, NULL, 0)->results[0];
        irb_br(&cb, bb_join, &tv, 1);
    } else {
        IrValue *e0 = irb_inst(&cb, IR_TUPLE_ELEMENT_ADDR_OP, &out_arg, 1,
                               &(IrAttrs){.index = 0}, NULL, 0)->results[0];
        IrValue *e1 = irb_inst(&cb, IR_TUPLE_ELEMENT_ADDR_OP, &out_arg, 1,
                               &(IrAttrs){.index = 1}, NULL, 0)->results[0];
        (void)irb_inst(&cb, IR_STORE_OP, (IrValue *[]){ins_bool, e0}, 2,
                       &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
        (void)irb_inst(&cb, IR_STORE_OP, (IrValue *[]){key_val, e1}, 2,
                       &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
        irb_br(&cb, bb_join, NULL, 0);
    }

    irb_at(&cb, bb_slow);
    IrInst *sc = NULL;
    if (!clone_call_into_block(&cb, call, &sc)) { f->refused = true; return false; }
    if (slow_call_out) *slow_call_out = sc;
    if (join_res) irb_br(&cb, bb_join, &sc->results[0], 1);
    else irb_br(&cb, bb_join, NULL, 0);

    for (uint32_t n = 0; n < call->operand_count; n++) call->operands[n]->uses--;
    ir_preds(f);
    return true;
}

static void emit_set_insert_unique_hash_w(IrB *cb, IrValue *hash,
                                          IrValue *res_mask, IrValue *res_bitmap_w,
                                          IrValue *res_elems_w, IrValue *key_w) {
    const Ty *word_ty = ty_builtin(cb->m->cx, "Word");
    const Ty *raw_ty = ty_builtin(cb->m->cx, "RawPointer");
    const Ty *i1_ty = ty_builtin(cb->m->cx, "Int1");

    IrValue *b0 = emit_word_bin(cb, "and_Word", hash, res_mask, word_ty);

    IrBlock *bb_lp = irb_block(cb);
    IrBlock *bb_step = irb_block(cb);
    IrBlock *bb_put = irb_block(cb);
    IrValue *b_cur = irb_param(cb, bb_lp, word_ty, false, IR_NONE);
    irb_br(cb, bb_lp, &b0, 1);

    irb_at(cb, bb_lp);
    IrValue *w_off = emit_word_bin(cb, "shl_Word",
                                   emit_word_bin(cb, "lshr_Word", b_cur, emit_word_lit(cb, 6), word_ty),
                                   emit_word_lit(cb, 3), word_ty);
    IrValue *w_addr_w = emit_word_bin(cb, "add_Word", res_bitmap_w, w_off, word_ty);
    IrValue *w_rp = irb_inst(cb, IR_BUILTIN_OP, &w_addr_w, 1,
                             &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")}, &raw_ty, 1)->results[0];
    IrValue *w_addr = irb_inst(cb, IR_POINTER_TO_ADDRESS_OP, &w_rp, 1,
                               &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
    IrValue *word = irb_inst(cb, IR_LOAD_OP, &w_addr, 1,
                             &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *b_idx = emit_word_bin(cb, "and_Word", b_cur, emit_word_lit(cb, 63), word_ty);
    IrValue *bit = emit_word_bin(cb, "and_Word",
                                 emit_word_bin(cb, "lshr_Word", word, b_idx, word_ty),
                                 emit_word_lit(cb, 1), word_ty);
    IrValue *occ = emit_word_bin(cb, "cmp_ne_Word", bit, emit_word_lit(cb, 0), i1_ty);
    irb_cond_br(cb, occ, bb_step, bb_put);

    irb_at(cb, bb_step);
    IrValue *b_nxt = emit_word_bin(cb, "and_Word",
                                   emit_word_bin(cb, "add_Word", b_cur, emit_word_lit(cb, 1), word_ty),
                                   res_mask, word_ty);
    irb_br(cb, bb_lp, &b_nxt, 1);

    irb_at(cb, bb_put);
    IrValue *nword = emit_word_bin(cb, "or_Word", word,
                                   emit_word_bin(cb, "shl_Word", emit_word_lit(cb, 1), b_idx, word_ty),
                                   word_ty);
    (void)irb_inst(cb, IR_STORE_OP, (IrValue *[]){nword, w_addr}, 2,
                   &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
    IrValue *e_addr_w = emit_word_bin(cb, "add_Word", res_elems_w,
                                      emit_word_bin(cb, "shl_Word", b_cur, emit_word_lit(cb, 3), word_ty),
                                      word_ty);
    IrValue *e_rp = irb_inst(cb, IR_BUILTIN_OP, &e_addr_w, 1,
                             &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")}, &raw_ty, 1)->results[0];
    IrValue *e_slot = irb_inst(cb, IR_POINTER_TO_ADDRESS_OP, &e_rp, 1,
                               &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
    (void)irb_inst(cb, IR_STORE_OP, (IrValue *[]){key_w, e_slot}, 2,
                   &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
}

static void emit_set_insert_unique_w(IrB *cb, IrFunc *hash_fn, IrValue *res_seed,
                                     IrValue *res_mask, IrValue *res_bitmap_w,
                                     IrValue *res_elems_w, IrValue *key_w) {
    IrValue *fref = irb_func_ref(cb, hash_fn);
    IrValue *hops[3] = {fref, res_seed, key_w};
    IrValue *hash = irb_inst(cb, IR_APPLY_OP, hops, 3, NULL, NULL, 0)->results[0];
    emit_set_insert_unique_hash_w(cb, hash, res_mask, res_bitmap_w, res_elems_w, key_w);
}

static IrValue *emit_load_set_nwords(IrB *cb, IrValue *base_w) {
    const Ty *word_ty = ty_builtin(cb->m->cx, "Word");
    const Ty *raw_ty = ty_builtin(cb->m->cx, "RawPointer");
    const Ty *i8_ty = ty_builtin(cb->m->cx, "Int8");
    const Ty *i1_ty = ty_builtin(cb->m->cx, "Int1");
    IrValue *sc_w = emit_word_bin(cb, "add_Word", base_w, emit_word_lit(cb, (uint64_t)SPEC_SET_SCALE_OFFSET), word_ty);
    IrValue *sc_rp = irb_inst(cb, IR_BUILTIN_OP, &sc_w, 1,
                              &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")}, &raw_ty, 1)->results[0];
    IrValue *sc_a = irb_inst(cb, IR_POINTER_TO_ADDRESS_OP, &sc_rp, 1,
                             &(IrAttrs){.ty = i8_ty}, NULL, 0)->results[0];
    IrValue *sc8 = irb_inst(cb, IR_LOAD_OP, &sc_a, 1,
                            &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *sc = irb_inst(cb, IR_BUILTIN_OP, &sc8, 1,
                           &(IrAttrs){.text = sv_from_cstr("zext_Int8_Word")}, &word_ty, 1)->results[0];
    IrValue *nb = emit_word_bin(cb, "shl_Word", emit_word_lit(cb, 1), sc, word_ty);
    IrValue *raw_nw = emit_word_bin(cb, "lshr_Word", nb, emit_word_lit(cb, 6), word_ty);
    IrValue *is_zero = emit_word_bin(cb, "cmp_eq_Word", raw_nw, emit_word_lit(cb, 0), i1_ty);
    IrBlock *bb_z = irb_block(cb);
    IrBlock *bb_ok = irb_block(cb);
    IrBlock *bb_j = irb_block(cb);
    IrValue *nw = irb_param(cb, bb_j, word_ty, false, IR_NONE);
    irb_cond_br(cb, is_zero, bb_z, bb_ok);
    irb_at(cb, bb_z);
    irb_br(cb, bb_j, (IrValue *[]){emit_word_lit(cb, 1)}, 1);
    irb_at(cb, bb_ok);
    irb_br(cb, bb_j, &raw_nw, 1);
    irb_at(cb, bb_j);
    return nw;
}

static IrValue *emit_load_word_at(IrB *cb, IrValue *base_w, int64_t off) {
    const Ty *word_ty = ty_builtin(cb->m->cx, "Word");
    const Ty *raw_ty = ty_builtin(cb->m->cx, "RawPointer");
    IrValue *aw = emit_word_bin(cb, "add_Word", base_w, emit_word_lit(cb, (uint64_t)off), word_ty);
    IrValue *rp = irb_inst(cb, IR_BUILTIN_OP, &aw, 1,
                           &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")}, &raw_ty, 1)->results[0];
    IrValue *pa = irb_inst(cb, IR_POINTER_TO_ADDRESS_OP, &rp, 1,
                           &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
    return irb_inst(cb, IR_LOAD_OP, &pa, 1, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
}

/* mode: 0 = union, 1 = intersection, 2 = subtracting.
 * Populates a freshly allocated unique `res` Set<Word>. Returns 1 on success, 0 to fallback. */
static IrFunc *get_or_make_set_alg_helper(IrModule *m, IrFunc *hash_fn, int mode) {
    static const char *const syms[3] = {
        "__rapidc_set_union_w",
        "__rapidc_set_inter_w",
        "__rapidc_set_sub_w",
    };
    const char *sym = syms[mode];
    IrFunc *fn = ir_find_func(m, sym);
    if (fn) return fn->refused ? NULL : fn;

    const Ty *word_ty = ty_builtin(m->cx, "Word");
    const Ty *raw_ty = ty_builtin(m->cx, "RawPointer");
    const Ty *i8_ty = ty_builtin(m->cx, "Int8");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");

    IrSlotTy params[3] = {
        {.ty = word_ty, .conv = IR_IN_TRIVIAL},
        {.ty = word_ty, .conv = IR_IN_TRIVIAL},
        {.ty = word_ty, .conv = IR_IN_TRIVIAL},
    };
    IrSlotTy res = {.ty = word_ty, .conv = IR_OUT_TRIVIAL};
    IrSig s = {
        .rep = IR_REP_THIN,
        .params = params, .param_count = 3,
        .results = &res, .result_count = 1,
    };
    const IrSig *sig = ir_sig(m->cx, &s);
    if (!sig) return NULL;
    fn = ir_func(m, sym, IR_PRIVATE, sig, NULL);
    if (!fn) return NULL;
    fn->stage = IR_CANONICAL;
    fn->is_declaration = false;

    IrB cb = {.m = m, .f = fn, .block = NULL};
    IrBlock *bb0 = irb_block(&cb);
    IrBlock *bb_slow = irb_block(&cb);
    IrBlock *bb_chk = irb_block(&cb);
    IrBlock *bb_go = irb_block(&cb);
    IrValue *res_bits = irb_param(&cb, bb0, word_ty, false, IR_NONE);
    IrValue *a_bits = irb_param(&cb, bb0, word_ty, false, IR_NONE);
    IrValue *b_bits = irb_param(&cb, bb0, word_ty, false, IR_NONE);

    irb_at(&cb, bb0);
    IrValue *bad_r = emit_dict_nonnative_check(&cb, res_bits);
    IrValue *bad_a = emit_dict_nonnative_check(&cb, a_bits);
    IrValue *bad_b = emit_dict_nonnative_check(&cb, b_bits);
    IrValue *bad_ab = emit_word_bin(&cb, "or_Int1", bad_a, bad_b, i1_ty);
    IrValue *bad_any = emit_word_bin(&cb, "or_Int1", bad_r, bad_ab, i1_ty);
    irb_cond_br(&cb, bad_any, bb_slow, bb_chk);

    irb_at(&cb, bb_slow);
    irb_return(&cb, emit_word_lit(&cb, 0));

    irb_at(&cb, bb_chk);
    IrValue *am = emit_word_lit(&cb, SPEC_BRIDGE_ADDR_MASK);
    IrValue *res_p = emit_word_bin(&cb, "and_Word", res_bits, am, word_ty);
    IrValue *a_p = emit_word_bin(&cb, "and_Word", a_bits, am, word_ty);
    IrValue *b_p = emit_word_bin(&cb, "and_Word", b_bits, am, word_ty);
    IrValue *a_cnt = emit_load_word_at(&cb, a_p, SPEC_SET_COUNT_OFFSET);
    IrValue *b_cnt = emit_load_word_at(&cb, b_p, SPEC_SET_COUNT_OFFSET);
    IrValue *res_cap = emit_load_word_at(&cb, res_p, SPEC_SET_CAP_OFFSET);
    IrValue *res_cnt0 = emit_load_word_at(&cb, res_p, SPEC_SET_COUNT_OFFSET);
    IrValue *zero = emit_word_lit(&cb, 0);
    IrValue *ok_empty = emit_word_bin(&cb, "cmp_eq_Word", res_cnt0, zero, i1_ty);
    IrValue *ok_cap = NULL;
    if (mode == 0) {
        IrValue *sum = emit_word_bin(&cb, "add_Word", a_cnt, b_cnt, word_ty);
        IrValue *no_ov = emit_word_bin(&cb, "cmp_uge_Word", sum, a_cnt, i1_ty);
        IrValue *fit = emit_word_bin(&cb, "cmp_uge_Word", res_cap, sum, i1_ty);
        ok_cap = emit_word_bin(&cb, "and_Int1", no_ov, fit, i1_ty);
    } else if (mode == 1) {
        IrValue *fit_a = emit_word_bin(&cb, "cmp_uge_Word", res_cap, a_cnt, i1_ty);
        IrValue *fit_b = emit_word_bin(&cb, "cmp_uge_Word", res_cap, b_cnt, i1_ty);
        ok_cap = emit_word_bin(&cb, "or_Int1", fit_a, fit_b, i1_ty);
    } else {
        ok_cap = emit_word_bin(&cb, "cmp_uge_Word", res_cap, a_cnt, i1_ty);
    }
    IrValue *ok_go = emit_word_bin(&cb, "and_Int1", ok_empty, ok_cap, i1_ty);
    irb_cond_br(&cb, ok_go, bb_go, bb_slow);

    irb_at(&cb, bb_go);
    IrValue *res_seed = emit_load_word_at(&cb, res_p, SPEC_SET_SEED_OFFSET);
    IrValue *res_elems = emit_load_word_at(&cb, res_p, SPEC_SET_ELEMS_OFFSET);
    IrValue *res_bitmap = emit_word_bin(&cb, "add_Word", res_p,
                                        emit_word_lit(&cb, (uint64_t)SPEC_SET_BITMAP_OFFSET), word_ty);
    IrValue *rsc_w = emit_word_bin(&cb, "add_Word", res_p,
                                   emit_word_lit(&cb, (uint64_t)SPEC_SET_SCALE_OFFSET), word_ty);
    IrValue *rsc_rp = irb_inst(&cb, IR_BUILTIN_OP, &rsc_w, 1,
                               &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")}, &raw_ty, 1)->results[0];
    IrValue *rsc_a = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &rsc_rp, 1,
                              &(IrAttrs){.ty = i8_ty}, NULL, 0)->results[0];
    IrValue *rsc8 = irb_inst(&cb, IR_LOAD_OP, &rsc_a, 1,
                             &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *rsc = irb_inst(&cb, IR_BUILTIN_OP, &rsc8, 1,
                            &(IrAttrs){.text = sv_from_cstr("zext_Int8_Word")}, &word_ty, 1)->results[0];
    IrValue *neg1 = emit_word_lit(&cb, UINT64_MAX);
    IrValue *res_mask = emit_word_bin(&cb, "xor_Word",
                                      emit_word_bin(&cb, "shl_Word", neg1, rsc, word_ty),
                                      neg1, word_ty);

    IrValue *out_cnt = zero;
    IrFunc *es_fn = get_or_make_hasher_exec_seed(m);
    if (mode == 0) {
        IrValue *riv0 = NULL, *riv1 = NULL, *riv2 = NULL, *riv3 = NULL;
        if (es_fn) emit_sip_init_state(&cb, es_fn, res_seed, &riv0, &riv1, &riv2, &riv3);
        /* Pass 1: insert every element of `a` into empty `res` (guaranteed unique). */
        IrValue *a_nw = emit_load_set_nwords(&cb, a_p);
        IrValue *a_bm_mask = emit_load_set_bm_mask(&cb, a_p);
        IrValue *a_bm = emit_word_bin(&cb, "add_Word", a_p,
                                      emit_word_lit(&cb, (uint64_t)SPEC_SET_BITMAP_OFFSET), word_ty);
        IrValue *a_el = emit_load_word_at(&cb, a_p, SPEC_SET_ELEMS_OFFSET);

        IrBlock *p1_hdr = irb_block(&cb);
        IrBlock *p1_body = irb_block(&cb);
        IrBlock *p1_take = irb_block(&cb);
        IrBlock *p1_bit = irb_block(&cb);
        IrBlock *p1_bmore = irb_block(&cb);
        IrBlock *p1_next_w = irb_block(&cb);
        IrBlock *p1_done = irb_block(&cb);
        IrValue *p1_wi = irb_param(&cb, p1_hdr, word_ty, false, IR_NONE);
        IrValue *p1_w = irb_param(&cb, p1_bit, word_ty, false, IR_NONE);
        irb_br(&cb, p1_hdr, &zero, 1);

        irb_at(&cb, p1_hdr);
        irb_cond_br(&cb, emit_word_bin(&cb, "cmp_ult_Word", p1_wi, a_nw, i1_ty), p1_body, p1_done);

        irb_at(&cb, p1_body);
        IrValue *w1_addr = emit_word_bin(&cb, "add_Word", a_bm,
                                         emit_word_bin(&cb, "shl_Word", p1_wi, emit_word_lit(&cb, 3), word_ty),
                                         word_ty);
        IrValue *w1_rp = irb_inst(&cb, IR_BUILTIN_OP, &w1_addr, 1,
                                  &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")}, &raw_ty, 1)->results[0];
        IrValue *w1_pa = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &w1_rp, 1,
                                  &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
        IrValue *w1 = emit_word_bin(&cb, "and_Word",
                                    irb_inst(&cb, IR_LOAD_OP, &w1_pa, 1,
                                             &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0],
                                    a_bm_mask, word_ty);
        irb_cond_br(&cb, emit_word_bin(&cb, "cmp_ne_Word", w1, zero, i1_ty), p1_take, p1_next_w);

        irb_at(&cb, p1_take);
        irb_br(&cb, p1_bit, &w1, 1);

        irb_at(&cb, p1_bit);
        IrValue *tz1 = irb_inst(&cb, IR_BUILTIN_OP, (IrValue *[]){p1_w, zero}, 2,
                                &(IrAttrs){.text = sv_from_cstr("int_cttz_Word")}, &word_ty, 1)->results[0];
        IrValue *p1_w2 = emit_word_bin(&cb, "and_Word", p1_w,
                                       emit_word_bin(&cb, "sub_Word", p1_w, emit_word_lit(&cb, 1), word_ty),
                                       word_ty);
        IrValue *bk1 = emit_word_bin(&cb, "or_Word",
                                     emit_word_bin(&cb, "shl_Word", p1_wi, emit_word_lit(&cb, 6), word_ty),
                                     tz1, word_ty);
        IrValue *k1_aw = emit_word_bin(&cb, "add_Word", a_el,
                                       emit_word_bin(&cb, "shl_Word", bk1, emit_word_lit(&cb, 3), word_ty),
                                       word_ty);
        IrValue *k1_rp = irb_inst(&cb, IR_BUILTIN_OP, &k1_aw, 1,
                                  &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")}, &raw_ty, 1)->results[0];
        IrValue *k1_pa = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &k1_rp, 1,
                                  &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
        IrValue *k1 = irb_inst(&cb, IR_LOAD_OP, &k1_pa, 1,
                               &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
        if (es_fn) {
            IrValue *h1 = emit_sip_hash_u64_leaf(&cb, riv0, riv1, riv2, riv3, k1);
            emit_set_insert_unique_hash_w(&cb, h1, res_mask, res_bitmap, res_elems, k1);
        } else {
            emit_set_insert_unique_w(&cb, hash_fn, res_seed, res_mask, res_bitmap, res_elems, k1);
        }
        irb_cond_br(&cb, emit_word_bin(&cb, "cmp_ne_Word", p1_w2, zero, i1_ty), p1_bmore, p1_next_w);

        irb_at(&cb, p1_bmore);
        irb_br(&cb, p1_bit, &p1_w2, 1);

        irb_at(&cb, p1_next_w);
        irb_br(&cb, p1_hdr, (IrValue *[]){emit_word_bin(&cb, "add_Word", p1_wi, emit_word_lit(&cb, 1), word_ty)}, 1);

        /* Pass 2: iterate `b`; insert directly into `res` via probe (1 hash per elem). */
        irb_at(&cb, p1_done);
        IrValue *b_nw = emit_load_set_nwords(&cb, b_p);
        IrValue *b_bm_mask = emit_load_set_bm_mask(&cb, b_p);
        IrValue *b_bm = emit_word_bin(&cb, "add_Word", b_p,
                                      emit_word_lit(&cb, (uint64_t)SPEC_SET_BITMAP_OFFSET), word_ty);
        IrValue *b_el = emit_load_word_at(&cb, b_p, SPEC_SET_ELEMS_OFFSET);

        IrBlock *p2_hdr = irb_block(&cb);
        IrBlock *p2_body = irb_block(&cb);
        IrBlock *p2_bit = irb_block(&cb);
        IrBlock *p2_found = irb_block(&cb);
        IrBlock *p2_miss = irb_block(&cb);
        IrBlock *p2_after = irb_block(&cb);
        IrBlock *p2_next_w = irb_block(&cb);
        IrBlock *p2_done = irb_block(&cb);
        IrValue *p2_wi = irb_param(&cb, p2_hdr, word_ty, false, IR_NONE);
        IrValue *p2_c = irb_param(&cb, p2_hdr, word_ty, false, IR_NONE);
        IrValue *p2_w = irb_param(&cb, p2_bit, word_ty, false, IR_NONE);
        IrValue *p2_bc = irb_param(&cb, p2_bit, word_ty, false, IR_NONE);
        (void)irb_param(&cb, p2_found, word_ty, false, IR_NONE);
        IrValue *p2_miss_b = irb_param(&cb, p2_miss, word_ty, false, IR_NONE);
        IrValue *p2_ac = irb_param(&cb, p2_after, word_ty, false, IR_NONE);
        IrValue *p2_nc = irb_param(&cb, p2_next_w, word_ty, false, IR_NONE);
        irb_br(&cb, p2_hdr, (IrValue *[]){zero, a_cnt}, 2);

        irb_at(&cb, p2_hdr);
        irb_cond_br(&cb, emit_word_bin(&cb, "cmp_ult_Word", p2_wi, b_nw, i1_ty), p2_body, p2_done);

        irb_at(&cb, p2_body);
        IrValue *w2_addr = emit_word_bin(&cb, "add_Word", b_bm,
                                         emit_word_bin(&cb, "shl_Word", p2_wi, emit_word_lit(&cb, 3), word_ty),
                                         word_ty);
        IrValue *w2_rp = irb_inst(&cb, IR_BUILTIN_OP, &w2_addr, 1,
                                  &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")}, &raw_ty, 1)->results[0];
        IrValue *w2_pa = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &w2_rp, 1,
                                  &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
        IrValue *w2 = emit_word_bin(&cb, "and_Word",
                                    irb_inst(&cb, IR_LOAD_OP, &w2_pa, 1,
                                             &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0],
                                    b_bm_mask, word_ty);
        IrValue *w2_nz = emit_word_bin(&cb, "cmp_ne_Word", w2, zero, i1_ty);
        IrBlock *p2_take = irb_block(&cb);
        IrBlock *p2_skip = irb_block(&cb);
        irb_cond_br(&cb, w2_nz, p2_take, p2_skip);
        irb_at(&cb, p2_take);
        irb_br(&cb, p2_bit, (IrValue *[]){w2, p2_c}, 2);
        irb_at(&cb, p2_skip);
        irb_br(&cb, p2_next_w, &p2_c, 1);

        irb_at(&cb, p2_bit);
        IrValue *tz2 = irb_inst(&cb, IR_BUILTIN_OP, (IrValue *[]){p2_w, zero}, 2,
                                &(IrAttrs){.text = sv_from_cstr("int_cttz_Word")}, &word_ty, 1)->results[0];
        IrValue *p2_w2 = emit_word_bin(&cb, "and_Word", p2_w,
                                       emit_word_bin(&cb, "sub_Word", p2_w, emit_word_lit(&cb, 1), word_ty),
                                       word_ty);
        IrValue *bk2 = emit_word_bin(&cb, "or_Word",
                                     emit_word_bin(&cb, "shl_Word", p2_wi, emit_word_lit(&cb, 6), word_ty),
                                     tz2, word_ty);
        IrValue *k2_aw = emit_word_bin(&cb, "add_Word", b_el,
                                       emit_word_bin(&cb, "shl_Word", bk2, emit_word_lit(&cb, 3), word_ty),
                                       word_ty);
        IrValue *k2_rp = irb_inst(&cb, IR_BUILTIN_OP, &k2_aw, 1,
                                  &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")}, &raw_ty, 1)->results[0];
        IrValue *k2_pa = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &k2_rp, 1,
                                  &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
        IrValue *k2 = irb_inst(&cb, IR_LOAD_OP, &k2_pa, 1,
                               &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
        if (es_fn) {
            emit_hash_table_probe_sip_preloaded(&cb, riv0, riv1, riv2, riv3, res_mask,
                                                res_bitmap, res_elems, k2,
                                                p2_found, p2_miss, NULL);
        } else {
            emit_hash_table_probe_preloaded(&cb, hash_fn, res_seed, res_mask,
                                            res_bitmap, res_elems, k2,
                                            p2_found, p2_miss, NULL);
        }

        irb_at(&cb, p2_found);
        irb_br(&cb, p2_after, &p2_bc, 1);

        irb_at(&cb, p2_miss);
        IrValue *rb_off = emit_word_bin(&cb, "shl_Word",
                                        emit_word_bin(&cb, "lshr_Word", p2_miss_b, emit_word_lit(&cb, 6), word_ty),
                                        emit_word_lit(&cb, 3), word_ty);
        IrValue *rb_aw = emit_word_bin(&cb, "add_Word", res_bitmap, rb_off, word_ty);
        IrValue *rb_rp = irb_inst(&cb, IR_BUILTIN_OP, &rb_aw, 1,
                                  &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")}, &raw_ty, 1)->results[0];
        IrValue *rb_pa = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &rb_rp, 1,
                                  &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
        IrValue *rb_old = irb_inst(&cb, IR_LOAD_OP, &rb_pa, 1,
                                   &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
        IrValue *rb_bi = emit_word_bin(&cb, "and_Word", p2_miss_b, emit_word_lit(&cb, 63), word_ty);
        IrValue *rb_new = emit_word_bin(&cb, "or_Word", rb_old,
                                        emit_word_bin(&cb, "shl_Word", emit_word_lit(&cb, 1), rb_bi, word_ty),
                                        word_ty);
        (void)irb_inst(&cb, IR_STORE_OP, (IrValue *[]){rb_new, rb_pa}, 2,
                       &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
        IrValue *re_aw = emit_word_bin(&cb, "add_Word", res_elems,
                                       emit_word_bin(&cb, "shl_Word", p2_miss_b, emit_word_lit(&cb, 3), word_ty),
                                       word_ty);
        IrValue *re_rp = irb_inst(&cb, IR_BUILTIN_OP, &re_aw, 1,
                                  &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")}, &raw_ty, 1)->results[0];
        IrValue *re_pa = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &re_rp, 1,
                                  &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
        (void)irb_inst(&cb, IR_STORE_OP, (IrValue *[]){k2, re_pa}, 2,
                       &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
        IrValue *p2_bc1 = emit_word_bin(&cb, "add_Word", p2_bc, emit_word_lit(&cb, 1), word_ty);
        irb_br(&cb, p2_after, &p2_bc1, 1);

        irb_at(&cb, p2_after);
        IrBlock *p2_bmore = irb_block(&cb);
        IrBlock *p2_bdone = irb_block(&cb);
        irb_cond_br(&cb, emit_word_bin(&cb, "cmp_ne_Word", p2_w2, zero, i1_ty), p2_bmore, p2_bdone);
        irb_at(&cb, p2_bmore);
        irb_br(&cb, p2_bit, (IrValue *[]){p2_w2, p2_ac}, 2);
        irb_at(&cb, p2_bdone);
        irb_br(&cb, p2_next_w, &p2_ac, 1);

        irb_at(&cb, p2_next_w);
        irb_br(&cb, p2_hdr, (IrValue *[]){emit_word_bin(&cb, "add_Word", p2_wi, emit_word_lit(&cb, 1), word_ty), p2_nc}, 2);

        irb_at(&cb, p2_done);
        out_cnt = p2_c;
    } else {
        /* Mode 1 (intersection): pick smaller set to iterate, larger to probe.
         * Mode 2 (subtracting): iterate `a`, probe `b`, keep misses. */
        IrValue *src_p = a_p, *oth_p = b_p;
        if (mode == 1) {
            IrBlock *sw_a = irb_block(&cb);
            IrBlock *sw_b = irb_block(&cb);
            IrBlock *sw_j = irb_block(&cb);
            IrValue *jp_s = irb_param(&cb, sw_j, word_ty, false, IR_NONE);
            IrValue *jp_o = irb_param(&cb, sw_j, word_ty, false, IR_NONE);
            irb_cond_br(&cb, emit_word_bin(&cb, "cmp_ule_Word", a_cnt, b_cnt, i1_ty), sw_a, sw_b);
            irb_at(&cb, sw_a);
            irb_br(&cb, sw_j, (IrValue *[]){a_p, b_p}, 2);
            irb_at(&cb, sw_b);
            irb_br(&cb, sw_j, (IrValue *[]){b_p, a_p}, 2);
            irb_at(&cb, sw_j);
            src_p = jp_s;
            oth_p = jp_o;
        }
        IrValue *s_nw = emit_load_set_nwords(&cb, src_p);
        IrValue *s_bm_mask = emit_load_set_bm_mask(&cb, src_p);
        IrValue *s_bm = emit_word_bin(&cb, "add_Word", src_p,
                                      emit_word_lit(&cb, (uint64_t)SPEC_SET_BITMAP_OFFSET), word_ty);
        IrValue *s_el = emit_load_word_at(&cb, src_p, SPEC_SET_ELEMS_OFFSET);
        /* Preload `oth` header fields and adopt `oth`'s seed into freshly allocated
         * empty `res` so each surviving element reuses the probe hash without rehashing. */
        IrValue *o_seed = emit_load_word_at(&cb, oth_p, SPEC_SET_SEED_OFFSET);
        IrValue *o_sc_w = emit_word_bin(&cb, "add_Word", oth_p,
                                        emit_word_lit(&cb, (uint64_t)SPEC_SET_SCALE_OFFSET), word_ty);
        IrValue *o_sc_rp = irb_inst(&cb, IR_BUILTIN_OP, &o_sc_w, 1,
                                    &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")},
                                    &raw_ty, 1)->results[0];
        IrValue *o_sc_a = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &o_sc_rp, 1,
                                   &(IrAttrs){.ty = i8_ty}, NULL, 0)->results[0];
        IrValue *o_sc8 = irb_inst(&cb, IR_LOAD_OP, &o_sc_a, 1,
                                  &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
        IrValue *o_sc = irb_inst(&cb, IR_BUILTIN_OP, &o_sc8, 1,
                                 &(IrAttrs){.text = sv_from_cstr("zext_Int8_Word")},
                                 &word_ty, 1)->results[0];
        IrValue *o_mask = emit_word_bin(&cb, "xor_Word",
                                        emit_word_bin(&cb, "shl_Word", neg1, o_sc, word_ty),
                                        neg1, word_ty);
        IrValue *o_bm = emit_word_bin(&cb, "add_Word", oth_p,
                                      emit_word_lit(&cb, (uint64_t)SPEC_SET_BITMAP_OFFSET), word_ty);
        IrValue *o_el = emit_load_word_at(&cb, oth_p, SPEC_SET_ELEMS_OFFSET);
        IrValue *rs_aw = emit_word_bin(&cb, "add_Word", res_p,
                                       emit_word_lit(&cb, (uint64_t)SPEC_SET_SEED_OFFSET), word_ty);
        IrValue *rs_rp = irb_inst(&cb, IR_BUILTIN_OP, &rs_aw, 1,
                                  &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")},
                                  &raw_ty, 1)->results[0];
        IrValue *rs_pa = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &rs_rp, 1,
                                  &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
        (void)irb_inst(&cb, IR_STORE_OP, (IrValue *[]){o_seed, rs_pa}, 2,
                       &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
        IrValue *oiv0 = NULL, *oiv1 = NULL, *oiv2 = NULL, *oiv3 = NULL;
        if (es_fn) emit_sip_init_state(&cb, es_fn, o_seed, &oiv0, &oiv1, &oiv2, &oiv3);

        IrBlock *lp_hdr = irb_block(&cb);
        IrBlock *lp_body = irb_block(&cb);
        IrBlock *lp_take = irb_block(&cb);
        IrBlock *lp_skip = irb_block(&cb);
        IrBlock *lp_bit = irb_block(&cb);
        IrBlock *lp_hit = irb_block(&cb);
        IrBlock *lp_miss = irb_block(&cb);
        IrBlock *lp_after = irb_block(&cb);
        IrBlock *lp_bmore = irb_block(&cb);
        IrBlock *lp_bdone = irb_block(&cb);
        IrBlock *lp_next_w = irb_block(&cb);
        IrBlock *lp_done = irb_block(&cb);

        IrValue *l_wi = irb_param(&cb, lp_hdr, word_ty, false, IR_NONE);
        IrValue *l_c = irb_param(&cb, lp_hdr, word_ty, false, IR_NONE);
        IrValue *l_w = irb_param(&cb, lp_bit, word_ty, false, IR_NONE);
        IrValue *l_bc = irb_param(&cb, lp_bit, word_ty, false, IR_NONE);
        (void)irb_param(&cb, lp_hit, word_ty, false, IR_NONE);
        (void)irb_param(&cb, lp_miss, word_ty, false, IR_NONE);
        IrValue *l_ac = irb_param(&cb, lp_after, word_ty, false, IR_NONE);
        IrValue *l_nc = irb_param(&cb, lp_next_w, word_ty, false, IR_NONE);
        irb_br(&cb, lp_hdr, (IrValue *[]){zero, zero}, 2);

        irb_at(&cb, lp_hdr);
        irb_cond_br(&cb, emit_word_bin(&cb, "cmp_ult_Word", l_wi, s_nw, i1_ty), lp_body, lp_done);

        irb_at(&cb, lp_body);
        IrValue *w_aw = emit_word_bin(&cb, "add_Word", s_bm,
                                      emit_word_bin(&cb, "shl_Word", l_wi, emit_word_lit(&cb, 3), word_ty),
                                      word_ty);
        IrValue *w_rp = irb_inst(&cb, IR_BUILTIN_OP, &w_aw, 1,
                                 &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")}, &raw_ty, 1)->results[0];
        IrValue *w_pa = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &w_rp, 1,
                                 &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
        IrValue *w = emit_word_bin(&cb, "and_Word",
                                   irb_inst(&cb, IR_LOAD_OP, &w_pa, 1,
                                            &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0],
                                   s_bm_mask, word_ty);
        irb_cond_br(&cb, emit_word_bin(&cb, "cmp_ne_Word", w, zero, i1_ty), lp_take, lp_skip);

        irb_at(&cb, lp_take);
        irb_br(&cb, lp_bit, (IrValue *[]){w, l_c}, 2);

        irb_at(&cb, lp_skip);
        irb_br(&cb, lp_next_w, &l_c, 1);

        irb_at(&cb, lp_bit);
        IrValue *tz = irb_inst(&cb, IR_BUILTIN_OP, (IrValue *[]){l_w, zero}, 2,
                               &(IrAttrs){.text = sv_from_cstr("int_cttz_Word")}, &word_ty, 1)->results[0];
        IrValue *l_w2 = emit_word_bin(&cb, "and_Word", l_w,
                                      emit_word_bin(&cb, "sub_Word", l_w, emit_word_lit(&cb, 1), word_ty),
                                      word_ty);
        IrValue *bk = emit_word_bin(&cb, "or_Word",
                                    emit_word_bin(&cb, "shl_Word", l_wi, emit_word_lit(&cb, 6), word_ty),
                                    tz, word_ty);
        IrValue *k_aw = emit_word_bin(&cb, "add_Word", s_el,
                                      emit_word_bin(&cb, "shl_Word", bk, emit_word_lit(&cb, 3), word_ty),
                                      word_ty);
        IrValue *k_rp = irb_inst(&cb, IR_BUILTIN_OP, &k_aw, 1,
                                 &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")}, &raw_ty, 1)->results[0];
        IrValue *k_pa = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &k_rp, 1,
                                 &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
        IrValue *k = irb_inst(&cb, IR_LOAD_OP, &k_pa, 1,
                              &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
        IrValue *k_hash = NULL;
        if (es_fn) {
            emit_hash_table_probe_sip_preloaded(&cb, oiv0, oiv1, oiv2, oiv3, o_mask, o_bm, o_el, k,
                                                lp_hit, lp_miss, &k_hash);
        } else {
            emit_hash_table_probe_preloaded(&cb, hash_fn, o_seed, o_mask, o_bm, o_el, k,
                                            lp_hit, lp_miss, &k_hash);
        }

        if (mode == 1) {
            irb_at(&cb, lp_hit);
            emit_set_insert_unique_hash_w(&cb, k_hash, res_mask, res_bitmap, res_elems, k);
            IrValue *c1 = emit_word_bin(&cb, "add_Word", l_bc, emit_word_lit(&cb, 1), word_ty);
            irb_br(&cb, lp_after, &c1, 1);
            irb_at(&cb, lp_miss);
            irb_br(&cb, lp_after, &l_bc, 1);
        } else {
            irb_at(&cb, lp_hit);
            irb_br(&cb, lp_after, &l_bc, 1);
            irb_at(&cb, lp_miss);
            emit_set_insert_unique_hash_w(&cb, k_hash, res_mask, res_bitmap, res_elems, k);
            IrValue *c1 = emit_word_bin(&cb, "add_Word", l_bc, emit_word_lit(&cb, 1), word_ty);
            irb_br(&cb, lp_after, &c1, 1);
        }

        irb_at(&cb, lp_after);
        irb_cond_br(&cb, emit_word_bin(&cb, "cmp_ne_Word", l_w2, zero, i1_ty), lp_bmore, lp_bdone);
        irb_at(&cb, lp_bmore);
        irb_br(&cb, lp_bit, (IrValue *[]){l_w2, l_ac}, 2);
        irb_at(&cb, lp_bdone);
        irb_br(&cb, lp_next_w, &l_ac, 1);

        irb_at(&cb, lp_next_w);
        irb_br(&cb, lp_hdr, (IrValue *[]){emit_word_bin(&cb, "add_Word", l_wi, emit_word_lit(&cb, 1), word_ty), l_nc}, 2);

        irb_at(&cb, lp_done);
        out_cnt = l_c;
    }

    IrValue *rc_a = emit_dict_field_addr(&cb,
                                         irb_inst(&cb, IR_BUILTIN_OP, &res_p, 1,
                                                  &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")},
                                                  &raw_ty, 1)->results[0],
                                         SPEC_SET_COUNT_OFFSET, word_ty);
    (void)irb_inst(&cb, IR_STORE_OP, (IrValue *[]){out_cnt, rc_a}, 2,
                   &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
    irb_return(&cb, emit_word_lit(&cb, 1));

    ir_preds(fn);
    sink_shift_literals(fn);
    if (!ir_verify_func(m, fn)) { fn->refused = true; return NULL; }
    return fn;
}

static IrValue *emit_load_set_bm_mask(IrB *cb, IrValue *base_w) {
    const Ty *word_ty = ty_builtin(cb->m->cx, "Word");
    const Ty *raw_ty = ty_builtin(cb->m->cx, "RawPointer");
    const Ty *i8_ty = ty_builtin(cb->m->cx, "Int8");
    const Ty *i1_ty = ty_builtin(cb->m->cx, "Int1");
    IrValue *sc_w = emit_word_bin(cb, "add_Word", base_w,
                                  emit_word_lit(cb, (uint64_t)SPEC_SET_SCALE_OFFSET), word_ty);
    IrValue *sc_rp = irb_inst(cb, IR_BUILTIN_OP, &sc_w, 1,
                              &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")}, &raw_ty, 1)->results[0];
    IrValue *sc_a = irb_inst(cb, IR_POINTER_TO_ADDRESS_OP, &sc_rp, 1,
                             &(IrAttrs){.ty = i8_ty}, NULL, 0)->results[0];
    IrValue *sc8 = irb_inst(cb, IR_LOAD_OP, &sc_a, 1,
                            &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *sc = irb_inst(cb, IR_BUILTIN_OP, &sc8, 1,
                           &(IrAttrs){.text = sv_from_cstr("zext_Int8_Word")}, &word_ty, 1)->results[0];
    IrValue *lt6 = emit_word_bin(cb, "cmp_ult_Word", sc, emit_word_lit(cb, 6), i1_ty);
    IrBlock *bb_s = irb_block(cb);
    IrBlock *bb_l = irb_block(cb);
    IrBlock *bb_j = irb_block(cb);
    IrValue *mask = irb_param(cb, bb_j, word_ty, false, IR_NONE);
    irb_cond_br(cb, lt6, bb_s, bb_l);
    irb_at(cb, bb_s);
    IrValue *nb = emit_word_bin(cb, "shl_Word", emit_word_lit(cb, 1), sc, word_ty);
    IrValue *m = emit_word_bin(cb, "sub_Word",
                               emit_word_bin(cb, "shl_Word", emit_word_lit(cb, 1), nb, word_ty),
                               emit_word_lit(cb, 1), word_ty);
    irb_br(cb, bb_j, &m, 1);
    irb_at(cb, bb_l);
    irb_br(cb, bb_j, (IrValue *[]){emit_word_lit(cb, UINT64_MAX)}, 1);
    irb_at(cb, bb_j);
    return mask;
}

/* Rehash a unique native Set<Word> into freshly allocated empty `new_bits`,
 * adopting old_bits's seed and inserting `key_w` (guaranteed absent).
 * Returns 1 on success, 0 to fall back to stdlib. */
static IrFunc *get_or_make_set_rehash_insert_helper(IrModule *m) {
    static const char *const sym = "__rapidc_set_rehash_insert_w";
    IrFunc *fn = ir_find_func(m, sym);
    if (fn) return fn->refused ? NULL : fn;

    const Ty *word_ty = ty_builtin(m->cx, "Word");
    const Ty *raw_ty = ty_builtin(m->cx, "RawPointer");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");

    IrSlotTy params[5] = {
        {.ty = word_ty, .conv = IR_IN_TRIVIAL},
        {.ty = word_ty, .conv = IR_IN_TRIVIAL},
        {.ty = word_ty, .conv = IR_IN_TRIVIAL},
        {.ty = word_ty, .conv = IR_IN_TRIVIAL},
        {.ty = word_ty, .conv = IR_IN_TRIVIAL},
    };
    IrSlotTy res = {.ty = word_ty, .conv = IR_OUT_TRIVIAL};
    IrSig s = {.rep = IR_REP_THIN, .params = params, .param_count = 5, .results = &res, .result_count = 1};
    const IrSig *sig = ir_sig(m->cx, &s);
    if (!sig) return NULL;
    fn = ir_func(m, sym, IR_PRIVATE, sig, NULL);
    if (!fn) return NULL;
    fn->stage = IR_CANONICAL;
    fn->is_declaration = false;

    IrB cb = {.m = m, .f = fn, .block = NULL};
    IrBlock *bb0 = irb_block(&cb);
    IrBlock *bb_slow = irb_block(&cb);
    IrBlock *bb_chk = irb_block(&cb);
    IrBlock *bb_go = irb_block(&cb);
    IrValue *new_bits = irb_param(&cb, bb0, word_ty, false, IR_NONE);
    IrValue *old_bits = irb_param(&cb, bb0, word_ty, false, IR_NONE);
    IrValue *key_w = irb_param(&cb, bb0, word_ty, false, IR_NONE);
    IrValue *ex0 = irb_param(&cb, bb0, word_ty, false, IR_NONE);
    IrValue *ex1 = irb_param(&cb, bb0, word_ty, false, IR_NONE);

    irb_at(&cb, bb0);
    IrValue *bad_any = emit_word_bin(&cb, "or_Int1",
                                     emit_dict_nonnative_check(&cb, new_bits),
                                     emit_dict_nonnative_check(&cb, old_bits), i1_ty);
    irb_cond_br(&cb, bad_any, bb_slow, bb_chk);

    irb_at(&cb, bb_slow);
    irb_return(&cb, emit_word_lit(&cb, 0));

    irb_at(&cb, bb_chk);
    IrValue *am = emit_word_lit(&cb, SPEC_BRIDGE_ADDR_MASK);
    IrValue *new_p = emit_word_bin(&cb, "and_Word", new_bits, am, word_ty);
    IrValue *old_p = emit_word_bin(&cb, "and_Word", old_bits, am, word_ty);
    IrValue *old_cnt = emit_load_word_at(&cb, old_p, SPEC_SET_COUNT_OFFSET);
    IrValue *new_cap = emit_load_word_at(&cb, new_p, SPEC_SET_CAP_OFFSET);
    IrValue *new_cnt0 = emit_load_word_at(&cb, new_p, SPEC_SET_COUNT_OFFSET);
    IrValue *zero = emit_word_lit(&cb, 0);
    IrValue *one = emit_word_lit(&cb, 1);
    IrValue *need = emit_word_bin(&cb, "add_Word", old_cnt, one, word_ty);
    IrValue *no_ov = emit_word_bin(&cb, "cmp_ugt_Word", need, old_cnt, i1_ty);
    IrValue *ok_cap = emit_word_bin(&cb, "cmp_uge_Word", new_cap, need, i1_ty);
    IrValue *ok_empty = emit_word_bin(&cb, "cmp_eq_Word", new_cnt0, zero, i1_ty);
    IrValue *ok = emit_word_bin(&cb, "and_Int1", ok_empty,
                                emit_word_bin(&cb, "and_Int1", no_ov, ok_cap, i1_ty), i1_ty);
    irb_cond_br(&cb, ok, bb_go, bb_slow);

    irb_at(&cb, bb_go);
    IrValue *seed = emit_load_word_at(&cb, old_p, SPEC_SET_SEED_OFFSET);
    IrValue *ns_aw = emit_word_bin(&cb, "add_Word", new_p,
                                   emit_word_lit(&cb, (uint64_t)SPEC_SET_SEED_OFFSET), word_ty);
    IrValue *ns_rp = irb_inst(&cb, IR_BUILTIN_OP, &ns_aw, 1,
                              &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")}, &raw_ty, 1)->results[0];
    IrValue *ns_pa = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &ns_rp, 1,
                              &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
    (void)irb_inst(&cb, IR_STORE_OP, (IrValue *[]){seed, ns_pa}, 2,
                   &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);

    IrValue *iv0 = NULL, *iv1 = NULL, *iv2 = NULL, *iv3 = NULL;
    emit_sip_init_state_xy(&cb, ex0, ex1, seed, &iv0, &iv1, &iv2, &iv3);
    IrValue *new_mask = emit_load_set_mask(&cb, new_p);
    IrValue *new_elems = emit_load_word_at(&cb, new_p, SPEC_SET_ELEMS_OFFSET);
    IrValue *new_bm = emit_word_bin(&cb, "add_Word", new_p,
                                    emit_word_lit(&cb, (uint64_t)SPEC_SET_BITMAP_OFFSET), word_ty);
    IrValue *old_nw = emit_load_set_nwords(&cb, old_p);
    IrValue *old_bm_mask = emit_load_set_bm_mask(&cb, old_p);
    IrValue *old_bm = emit_word_bin(&cb, "add_Word", old_p,
                                    emit_word_lit(&cb, (uint64_t)SPEC_SET_BITMAP_OFFSET), word_ty);
    IrValue *old_el = emit_load_word_at(&cb, old_p, SPEC_SET_ELEMS_OFFSET);

    IrBlock *hdr = irb_block(&cb);
    IrBlock *body = irb_block(&cb);
    IrBlock *take = irb_block(&cb);
    IrBlock *bit = irb_block(&cb);
    IrBlock *bmore = irb_block(&cb);
    IrBlock *next_w = irb_block(&cb);
    IrBlock *done = irb_block(&cb);
    IrValue *wi = irb_param(&cb, hdr, word_ty, false, IR_NONE);
    IrValue *w = irb_param(&cb, bit, word_ty, false, IR_NONE);
    irb_br(&cb, hdr, &zero, 1);

    irb_at(&cb, hdr);
    irb_cond_br(&cb, emit_word_bin(&cb, "cmp_ult_Word", wi, old_nw, i1_ty), body, done);

    irb_at(&cb, body);
    IrValue *w_aw = emit_word_bin(&cb, "add_Word", old_bm,
                                  emit_word_bin(&cb, "shl_Word", wi, emit_word_lit(&cb, 3), word_ty), word_ty);
    IrValue *w_rp = irb_inst(&cb, IR_BUILTIN_OP, &w_aw, 1,
                             &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")}, &raw_ty, 1)->results[0];
    IrValue *w_pa = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &w_rp, 1,
                             &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
    IrValue *wv_raw = irb_inst(&cb, IR_LOAD_OP, &w_pa, 1, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *wv = emit_word_bin(&cb, "and_Word", wv_raw, old_bm_mask, word_ty);
    irb_cond_br(&cb, emit_word_bin(&cb, "cmp_ne_Word", wv, zero, i1_ty), take, next_w);

    irb_at(&cb, take);
    irb_br(&cb, bit, &wv, 1);

    irb_at(&cb, bit);
    IrValue *tz = irb_inst(&cb, IR_BUILTIN_OP, (IrValue *[]){w, zero}, 2,
                           &(IrAttrs){.text = sv_from_cstr("int_cttz_Word")}, &word_ty, 1)->results[0];
    IrValue *w2 = emit_word_bin(&cb, "and_Word", w,
                                emit_word_bin(&cb, "sub_Word", w, one, word_ty), word_ty);
    IrValue *bk = emit_word_bin(&cb, "or_Word",
                                emit_word_bin(&cb, "shl_Word", wi, emit_word_lit(&cb, 6), word_ty),
                                tz, word_ty);
    IrValue *k_aw = emit_word_bin(&cb, "add_Word", old_el,
                                  emit_word_bin(&cb, "shl_Word", bk, emit_word_lit(&cb, 3), word_ty), word_ty);
    IrValue *k_rp = irb_inst(&cb, IR_BUILTIN_OP, &k_aw, 1,
                             &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")}, &raw_ty, 1)->results[0];
    IrValue *k_pa = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &k_rp, 1,
                             &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
    IrValue *k = irb_inst(&cb, IR_LOAD_OP, &k_pa, 1, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *hk = emit_sip_hash_u64_leaf(&cb, iv0, iv1, iv2, iv3, k);
    emit_set_insert_unique_hash_w(&cb, hk, new_mask, new_bm, new_elems, k);
    irb_cond_br(&cb, emit_word_bin(&cb, "cmp_ne_Word", w2, zero, i1_ty), bmore, next_w);

    irb_at(&cb, bmore);
    irb_br(&cb, bit, &w2, 1);

    irb_at(&cb, next_w);
    irb_br(&cb, hdr, (IrValue *[]){emit_word_bin(&cb, "add_Word", wi, one, word_ty)}, 1);

    irb_at(&cb, done);
    IrValue *hnew = emit_sip_hash_u64_leaf(&cb, iv0, iv1, iv2, iv3, key_w);
    emit_set_insert_unique_hash_w(&cb, hnew, new_mask, new_bm, new_elems, key_w);
    IrValue *nc_rp = irb_inst(&cb, IR_BUILTIN_OP, &new_p, 1,
                              &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")}, &raw_ty, 1)->results[0];
    IrValue *nc_a = emit_dict_field_addr(&cb, nc_rp, SPEC_SET_COUNT_OFFSET, word_ty);
    (void)irb_inst(&cb, IR_STORE_OP, (IrValue *[]){need, nc_a}, 2,
                   &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
    irb_return(&cb, one);

    ir_preds(fn);
    sink_shift_literals(fn);
    if (!ir_verify_func(m, fn)) { fn->refused = true; return NULL; }
    return fn;
}

static IrFunc *get_or_make_set_init_min_cap(IrModule *m, const Ty *set_ty,
                                            const Ty *int_ty, const GenSig *hash_gsig) {
    IrFunc *fn = ir_find_func(m, k_sym_set_init_min_cap);
    const Dcl *set_dcl = ty_decl(set_ty);
    if (!set_dcl || !hash_gsig || hash_gsig->param_count != 1 || hash_gsig->conf_count != 1)
        return NULL;
    const Ty *p0 = ty_param(m->cx, 0, 0, false);
    const Ty *set_p = ty_nominal(m->cx, set_dcl, &p0, 1);
    IrSlotTy params[] = {{.ty = int_ty, .conv = IR_IN_TRIVIAL},
                         {.ty = set_metatype(m->cx, set_p), .conv = IR_IN_TRIVIAL}};
    IrSlotTy res = {.ty = set_p, .conv = IR_OUT_OWNED};
    IrSig s = {
        .rep = IR_REP_METHOD, .generics = hash_gsig,
        .params = params, .param_count = 2,
        .results = &res, .result_count = 1,
    };
    const IrSig *sig = ir_sig(m->cx, &s);
    if (!sig) return NULL;
    if (fn) return !fn->refused && fn->sig == sig ? fn : NULL;
    return ir_func(m, k_sym_set_init_min_cap, IR_EXTERNAL, sig, NULL);
}

/* A sequence overload carries the element and sequence conformances. The
 * capacity initializer needs just the element's hashable conformance. */
static const Substs *set_element_substs(IrModule *m, const Ty *set_ty, const Substs *subs) {
    if (!subs || !subs->sig || subs->sig->param_count != 2 || !subs->confs ||
        !subs->sig->conf_count || !subs->confs[0] || subs->confs[0]->type != subs->types[0] ||
        !dcl_is_known(m->cx, subs->confs[0]->proto, DCL_K_HASHABLE)) return NULL;
    IrFunc *existing = ir_find_func(m, k_sym_set_init_min_cap);
    const GenSig *sig = existing && existing->sig ? existing->sig->generics : NULL;
    if (!existing && !dcl_sig(m->cx, ty_decl(set_ty), &sig)) return NULL;
    if (!sig || sig->param_count != 1 || sig->conf_count != 1) return NULL;
    return ty_substs_with(m->cx, sig, subs->types, subs->confs);
}

/* For an array of word keys, initialize private storage once and use the
 * checked native insertion primitive. The original call can still run if
 * any insertion declines, since neither input has been consumed or changed. */
static bool try_specialize_set_array(IrModule *m, IrFunc *f, IrInst *call, Arena *arena,
                                     IrInst **slow, bool mutating) {
    if ((call->at.flags & IR_F_IMPLICIT) || call->operand_count != 3 ||
        call->result_count != (mutating ? 0u : 1u)) return false;
    const IrSig *sig = call->operands[0]->def->at.func->sig;
    const Substs *subs = call->at.subs;
    if (!sig || sig->rep != IR_REP_METHOD || sig->error || sig->async ||
        sig->coro != IR_CORO_NONE || sig->param_count != 2 ||
        (sig->params[0].conv != IR_INDIRECT_IN && sig->params[0].conv != IR_INDIRECT_IN_GUARANTEED) ||
        !subs || !subs->sig || subs->sig->param_count != 2) return false;
    IrValue *array = call->operands[1], *set = mutating ? call->operands[2] : call->results[0];
    const Ty *key, *elem;
    if (!array->is_addr || !is_swift_array(array->ty, &elem) || !is_swift_set(set->ty, &key) ||
        !dcl_is_known(m->cx, ty_decl(array->ty), DCL_K_ARRAY) ||
        !dcl_is_known(m->cx, ty_decl(set->ty), DCL_K_SET) ||
        key != elem || key != subs->types[0] || array->ty != subs->types[1] ||
        !is_hasher_word_key(m, key, NULL) || !can_extract_array_raw_bits(m, set->ty) ||
        !can_extract_array_raw_bits(m, array->ty)) return false;
    if (mutating) {
        if (!set->is_addr || sig->params[1].conv != IR_INDIRECT_INOUT) return false;
    } else if (set->is_addr || set->own != IR_OWNED || is_value_scope_pinned(m, f, set) ||
               sig->params[1].conv != IR_IN_TRIVIAL ||
               call->operands[2]->ty != set_metatype(m->cx, set->ty)) return false;

    const Dcl *integer = dcl_known(m->cx, DCL_K_INT);
    const Ty *int_ty = integer ? ty_nominal(m->cx, integer, NULL, 0) : NULL;
    const Ty *i64 = ty_builtin(m->cx, "Int64");
    DclList fields;
    if (!int_ty || !dcl_fields(m->cx, integer, &fields) || fields.count != 1 ||
        ty_of_member(m->cx, int_ty, fields.items[0], NULL) != i64) return false;
    const Substs *element = set_element_substs(m, set->ty, subs);
    if (!element) return false;
    IrFunc *init = get_or_make_set_init_min_cap(m, set->ty, int_ty, element->sig);
    IrFunc *seed = get_or_make_hasher_exec_seed(m);
    IrFunc *insert = seed ? get_or_make_set_insert_helper(m, seed) : NULL;
    IrValue *x, *y;
    if (!init || !insert || !get_or_emit_exec_seed_in_entry(f, call, seed, &x, &y)) return false;

    IrB builder = {.m = m, .f = f, .block = call->block, .loc = call->loc, .scope = call->scope};
    IrB *b = &builder;
    const Ty *word = ty_builtin(m->cx, "Word"), *i1 = ty_builtin(m->cx, "Int1");
    IrBlock *entry = call->block, *generic = irb_block(b), *native = irb_block(b);
    IrBlock *create = irb_block(b), *test = irb_block(b), *body = irb_block(b);
    IrBlock *advance = irb_block(b), *done = irb_block(b), *fail = irb_block(b), *join = irb_block(b);
    if (!mutating)
        replace_value_and_scopes(f, arena, set, irb_param(b, join, set->ty, false, IR_OWNED));
    split_block_after(f, call, join);
    irb_at(b, entry);
    IrValue *bits = emit_load_bridge_bits_from_addr(b, emit_bridge_raw_addr(b, array));
    IrValue *foreign = emit_is_nonnative_check(b, bits), *old = NULL;
    if (mutating) {
        old = emit_load_bridge_bits_from_addr(b, emit_bridge_raw_addr(b, set));
        foreign = emit_word_bin(b, "or_Int1", foreign, emit_dict_nonnative_check(b, old), i1);
    }
    irb_cond_br(b, foreign, generic, native);
    irb_at(b, native);
    IrValue *count, *keys;
    emit_array_base_and_count(b, bits, word, &count, &keys);
    IrValue *zero = emit_word_lit(b, 0), *one = emit_word_lit(b, 1);
    /* Keep the same allocation bound as the native growth path. */
    IrValue *ok = emit_word_bin(b, "cmp_ult_Word", count, emit_word_lit(b, 0x10000000), i1);
    if (mutating) {
        /* Only replace empty storage with no reserved capacity. */
        IrValue *base = emit_word_bin(b, "and_Word", old, emit_word_lit(b, SPEC_BRIDGE_ADDR_MASK), word);
        IrValue *cap = emit_load_word_at(b, base, SPEC_SET_CAP_OFFSET);
        ok = emit_word_bin(b, "and_Int1", ok, emit_word_bin(b, "cmp_eq_Word", cap, zero, i1), i1);
    }
    irb_cond_br(b, ok, create, generic);
    irb_at(b, create);
    IrValue *n = irb_builtin(b, "zextOrBitCast_Word_Int64", NULL, i64, &count, 1);
    IrValue *capacity = irb_struct(b, int_ty, &n, 1);
    IrValue *fresh = emit_set_init(b, init, element, set->ty, capacity);
    IrValue *slot = irb_alloc_stack(b, set->ty, NULL);
    irb_store(b, fresh, slot, IR_F_INIT);
    IrValue *raw = emit_bridge_raw_addr(b, slot);
    IrValue *ptr = irb_inst(b, IR_ADDRESS_TO_POINTER_OP, &raw, 1, NULL, NULL, 0)->results[0];
    irb_br(b, test, &zero, 1);
    IrValue *idx = irb_param(b, test, word, false, IR_NONE);
    irb_at(b, test);
    irb_cond_br(b, emit_word_bin(b, "cmp_ult_Word", idx, count, i1), body, done);
    irb_at(b, body);
    IrValue *value = irb_load(b, irb_index_addr(b, keys, idx), IR_F_TRIVIAL);
    IrValue *args[] = {ptr, value, x, y};
    IrValue *status = irb_apply(b, irb_func_ref(b, insert), NULL, args, 4, 0);
    /* Status 1 is a duplicate and 2 is a new key. */
    IrValue *offset = emit_word_bin(b, "sub_Word", status, one, word);
    irb_cond_br(b, emit_word_bin(b, "cmp_ult_Word", offset, emit_word_lit(b, 2), i1), advance, fail);
    irb_at(b, advance);
    IrValue *next = emit_word_bin(b, "add_Word", idx, one, word);
    irb_br(b, test, &next, 1);
    irb_at(b, done);
    IrValue *result = irb_load(b, slot, IR_F_TAKE);
    irb_dealloc_stack(b, slot);
    if (sig->params[0].conv == IR_INDIRECT_IN) irb_destroy_addr(b, array);
    if (mutating) irb_store(b, result, set, IR_F_ASSIGN);
    irb_br(b, join, mutating ? NULL : &result, call->result_count);
    irb_at(b, fail);
    irb_destroy_addr(b, slot);
    irb_dealloc_stack(b, slot);
    irb_br(b, generic, NULL, 0);
    irb_at(b, generic);
    if (!clone_call_into_block(b, call, slow) || !*slow) { f->refused = true; return false; }
    (*slow)->at.flags |= IR_F_IMPLICIT;
    irb_br(b, join, (*slow)->results, call->result_count);
    for (uint32_t k = 0; k < call->operand_count; k++) call->operands[k]->uses--;
    ir_preds(f);
    return true;
}

static bool try_specialize_set_alg(IrModule *m, IrFunc *f, IrInst *call, Arena *arena,
                                   IrInst **slow_call_out, int mode) {
    if (call->result_count != 1 || call->operand_count != 3) return false;
    const Substs *subs = call->at.subs;
    if (!subs || !subs->sig) return false;
    if (mode == 0) {
        if (subs->sig->param_count != 2 || subs->sig->conf_count < 1) return false;
    } else {
        if (subs->sig->param_count != 1 || subs->sig->conf_count != 1) return false;
    }
    const Ty *elem_ty = subs->types[0];
    const Dcl *key_field = NULL;
    if (!is_hasher_word_key(m, elem_ty, &key_field)) return false;

    IrValue *other_arg = call->operands[1];
    IrValue *self_set = call->operands[2];
    const Ty *set_ty = self_set->ty;
    const Ty *set_el = NULL;
    if (!is_swift_set(set_ty, &set_el) || set_el != elem_ty) return false;
    if (mode == 0) {
        if (subs->types[1] != set_ty || !other_arg->is_addr || other_arg->ty != set_ty)
            return false;
    } else {
        if (other_arg->is_addr || other_arg->ty != set_ty) return false;
    }
    if (self_set->is_addr || call->results[0]->ty != set_ty) return false;
    if (is_value_scope_pinned(m, f, call->results[0])) return false;
    if (!can_extract_array_raw_bits(m, set_ty)) return false;

    const IrFunc *cf = call->operands[0]->def->at.func;
    if (!cf || !cf->sig || cf->sig->param_count != 2) return false;
    IrConv other_conv = cf->sig->params[0].conv;
    IrConv self_conv = cf->sig->params[1].conv;
    bool consumes_other = (other_conv == IR_INDIRECT_IN || other_conv == IR_IN_OWNED);
    bool consumes_self = (self_conv == IR_IN_OWNED);
    if (mode == 0 && other_conv != IR_INDIRECT_IN && other_conv != IR_INDIRECT_IN_GUARANTEED)
        return false;
    if (mode != 0 && other_conv != IR_IN_GUARANTEED && other_conv != IR_IN_OWNED)
        return false;
    if (self_conv != IR_IN_OWNED && self_conv != IR_IN_GUARANTEED) return false;

    const Dcl *int_decl = dcl_known(m->cx, DCL_K_INT);
    if (!int_decl) return false;
    const Ty *int_ty = ty_nominal(m->cx, int_decl, NULL, 0);
    DclList ifields;
    if (!dcl_fields(m->cx, int_decl, &ifields) || ifields.count != 1) return false;
    const Ty *i64_ty = ty_of_member(m->cx, int_ty, ifields.items[0], NULL);
    if (!i64_ty || i64_ty->kind != TY_BUILTIN || !sv_eq_cstr(i64_ty->as.builtin, "Int64"))
        return false;

    const Substs *init_subs = mode ? subs : set_element_substs(m, set_ty, subs);
    if (!init_subs) return false;
    IrFunc *init_fn = get_or_make_set_init_min_cap(m, set_ty, int_ty, init_subs->sig);
    IrFunc *hash_fn = get_or_make_hasher_hash(m);
    if (!init_fn || !hash_fn) return false;
    IrFunc *helper = get_or_make_set_alg_helper(m, hash_fn, mode);
    if (!helper) return false;

    const Ty *word_ty = ty_builtin(m->cx, "Word");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");

    IrBlock *entry_bb = call->block;
    IrB cb = {.m = m, .f = f, .block = entry_bb, .loc = call->loc, .scope = call->scope};
    IrBlock *bb_slow = irb_block(&cb);
    IrBlock *bb_alloc = irb_block(&cb);
    IrBlock *bb_fast = irb_block(&cb);
    IrBlock *bb_join = irb_block(&cb);
    IrValue *join_res = irb_param(&cb, bb_join, set_ty, false, IR_OWNED);

    replace_value_and_scopes(f, arena, call->results[0], join_res);
    split_block_after(f, call, bb_join);

    irb_at(&cb, entry_bb);
    IrValue *a_bits = emit_array_raw_bits(&cb, self_set);
    IrValue *b_bits = NULL;
    if (other_arg->is_addr) {
        IrValue *b_ra = emit_bridge_raw_addr(&cb, other_arg);
        if (!b_ra) { f->refused = true; return false; }
        b_bits = emit_load_bridge_bits_from_addr(&cb, b_ra);
    } else {
        b_bits = emit_array_raw_bits(&cb, other_arg);
    }
    if (!a_bits || !b_bits) { f->refused = true; return false; }
    IrValue *bad_a = emit_dict_nonnative_check(&cb, a_bits);
    IrValue *bad_b = emit_dict_nonnative_check(&cb, b_bits);
    IrValue *bad_ab = emit_word_bin(&cb, "or_Int1", bad_a, bad_b, i1_ty);
    irb_cond_br(&cb, bad_ab, bb_slow, bb_alloc);

    irb_at(&cb, bb_alloc);
    IrValue *am = emit_word_lit(&cb, SPEC_BRIDGE_ADDR_MASK);
    IrValue *a_p = emit_word_bin(&cb, "and_Word", a_bits, am, word_ty);
    IrValue *b_p = emit_word_bin(&cb, "and_Word", b_bits, am, word_ty);
    IrValue *a_cnt = emit_load_word_at(&cb, a_p, SPEC_SET_COUNT_OFFSET);
    IrValue *b_cnt = emit_load_word_at(&cb, b_p, SPEC_SET_COUNT_OFFSET);
    /* Fast path: returning self without allocation when the result is identical to self. */
    IrValue *z_w = emit_word_lit(&cb, 0);
    IrValue *ret_self_cond = NULL;
    if (mode == 2) {
        IrValue *a_z = emit_word_bin(&cb, "cmp_eq_Word", a_cnt, z_w, i1_ty);
        IrValue *b_z = emit_word_bin(&cb, "cmp_eq_Word", b_cnt, z_w, i1_ty);
        ret_self_cond = emit_word_bin(&cb, "or_Int1", a_z, b_z, i1_ty);
    } else if (mode == 1) {
        ret_self_cond = emit_word_bin(&cb, "cmp_eq_Word", a_cnt, z_w, i1_ty);
    } else {
        ret_self_cond = emit_word_bin(&cb, "cmp_eq_Word", b_cnt, z_w, i1_ty);
    }
    IrBlock *bb_ret_self = irb_block(&cb);
    IrBlock *bb_do_alloc = irb_block(&cb);
    irb_cond_br(&cb, ret_self_cond, bb_ret_self, bb_do_alloc);

    irb_at(&cb, bb_ret_self);
    IrValue *self_out = consumes_self
        ? self_set
        : irb_inst(&cb, IR_COPY_VALUE_OP, &self_set, 1, NULL, NULL, 0)->results[0];
    if (consumes_other) {
        if (other_arg->is_addr)
            (void)irb_inst(&cb, IR_DESTROY_ADDR_OP, &other_arg, 1, NULL, NULL, 0);
        else
            irb_destroy(&cb, other_arg);
    }
    irb_br(&cb, bb_join, &self_out, 1);

    irb_at(&cb, bb_do_alloc);
    IrValue *cap_w = NULL;
    if (mode == 0) {
        cap_w = emit_word_bin(&cb, "add_Word", a_cnt, b_cnt, word_ty);
    } else if (mode == 1) {
        IrBlock *m_a = irb_block(&cb);
        IrBlock *m_b = irb_block(&cb);
        IrBlock *m_j = irb_block(&cb);
        cap_w = irb_param(&cb, m_j, word_ty, false, IR_NONE);
        irb_cond_br(&cb, emit_word_bin(&cb, "cmp_ule_Word", a_cnt, b_cnt, i1_ty), m_a, m_b);
        irb_at(&cb, m_a); irb_br(&cb, m_j, &a_cnt, 1);
        irb_at(&cb, m_b); irb_br(&cb, m_j, &b_cnt, 1);
        irb_at(&cb, m_j);
    } else {
        cap_w = a_cnt;
    }
    IrValue *cap64 = irb_inst(&cb, IR_BUILTIN_OP, &cap_w, 1,
                              &(IrAttrs){.text = sv_from_cstr("zextOrBitCast_Word_Int64")},
                              &i64_ty, 1)->results[0];
    IrValue *cap_i = irb_inst(&cb, IR_STRUCT_OP, &cap64, 1,
                              &(IrAttrs){.ty = int_ty}, NULL, 0)->results[0];
    IrValue *new_set = emit_set_init(&cb, init_fn, init_subs, set_ty, cap_i);
    IrValue *res_bits = emit_array_raw_bits(&cb, new_set);
    if (!res_bits) { f->refused = true; return false; }
    IrValue *href = irb_func_ref(&cb, helper);
    IrValue *hops[4] = {href, res_bits, a_bits, b_bits};
    IrValue *st = irb_inst(&cb, IR_APPLY_OP, hops, 4, NULL, NULL, 0)->results[0];
    IrValue *ok = emit_word_bin(&cb, "cmp_ne_Word", st, emit_word_lit(&cb, 0), i1_ty);
    IrBlock *bb_fail = irb_block(&cb);
    irb_cond_br(&cb, ok, bb_fast, bb_fail);

    irb_at(&cb, bb_fast);
    if (consumes_self) irb_destroy(&cb, self_set);
    if (consumes_other) {
        if (other_arg->is_addr)
            (void)irb_inst(&cb, IR_DESTROY_ADDR_OP, &other_arg, 1, NULL, NULL, 0);
        else
            irb_destroy(&cb, other_arg);
    }
    irb_br(&cb, bb_join, &new_set, 1);

    irb_at(&cb, bb_fail);
    irb_destroy(&cb, new_set);
    irb_br(&cb, bb_slow, NULL, 0);

    irb_at(&cb, bb_slow);
    IrInst *sc = NULL;
    if (!clone_call_into_block(&cb, call, &sc)) { f->refused = true; return false; }
    if (slow_call_out) *slow_call_out = sc;
    irb_br(&cb, bb_join, &sc->results[0], 1);

    for (uint32_t n = 0; n < call->operand_count; n++) call->operands[n]->uses--;
    ir_preds(f);
    return true;
}

static bool is_swift_string_16(IrModule *m, const Ty *t) {
    if (!is_swift_nominal(t, "String")) return false;
    const TlInfo *info = tl_info(m->cx, t, NULL);
    return info && info->fixed && info->size == 16 && info->stride == 16 && info->align <= 8;
}

/* Returns Int1 = 1 iff (w0, w1) is an immortal small ASCII Swift.String of length <= 6
 * containing no CR (0x0D) byte, so bitwise equality == canonical String equality and
 * Hasher._hash(seed, w0 | (0xFF << len*8), len + 1) matches String._rawHashValue(seed:). */
static IrValue *emit_str_is_small_ascii6_no_cr(IrB *cb, IrValue *w0, IrValue *w1,
                                               IrValue **len_out) {
    const Ty *word_ty = ty_builtin(cb->m->cx, "Word");
    const Ty *i1_ty = ty_builtin(cb->m->cx, "Int1");
    IrValue *top = emit_word_bin(cb, "and_Word", w1,
                                 emit_word_lit(cb, UINT64_C(0xF000000000000000)), word_ty);
    IrValue *is_sa = emit_word_bin(cb, "cmp_eq_Word", top,
                                   emit_word_lit(cb, UINT64_C(0xE000000000000000)), i1_ty);
    IrValue *len = emit_word_bin(cb, "and_Word",
                                 emit_word_bin(cb, "lshr_Word", w1, emit_word_lit(cb, 56), word_ty),
                                 emit_word_lit(cb, 0xF), word_ty);
    if (len_out) *len_out = len;
    IrValue *le6 = emit_word_bin(cb, "cmp_ule_Word", len, emit_word_lit(cb, 6), i1_ty);
    IrValue *t = emit_word_bin(cb, "xor_Word", w0,
                               emit_word_lit(cb, UINT64_C(0x0D0D0D0D0D0D0D0D)), word_ty);
    IrValue *sub = emit_word_bin(cb, "sub_Word", t,
                                 emit_word_lit(cb, UINT64_C(0x0101010101010101)), word_ty);
    IrValue *not_t = emit_word_bin(cb, "xor_Word", t, emit_word_lit(cb, UINT64_MAX), word_ty);
    IrValue *cr_bits = emit_word_bin(cb, "and_Word",
                                     emit_word_bin(cb, "and_Word", sub, not_t, word_ty),
                                     emit_word_lit(cb, UINT64_C(0x8080808080808080)), word_ty);
    IrValue *no_cr = emit_word_bin(cb, "cmp_eq_Word", cr_bits, emit_word_lit(cb, 0), i1_ty);
    IrValue *ok1 = emit_word_bin(cb, "and_Int1", is_sa, le6, i1_ty);
    return emit_word_bin(cb, "and_Int1", ok1, no_cr, i1_ty);
}

static void emit_load_str_pair_at(IrB *cb, IrValue *elems_w, IrValue *bucket,
                                  IrValue **w0_out, IrValue **w1_out) {
    const Ty *word_ty = ty_builtin(cb->m->cx, "Word");
    const Ty *raw_ty = ty_builtin(cb->m->cx, "RawPointer");
    IrValue *off = emit_word_bin(cb, "shl_Word", bucket, emit_word_lit(cb, 4), word_ty);
    IrValue *a0_w = emit_word_bin(cb, "add_Word", elems_w, off, word_ty);
    IrValue *a0_rp = irb_inst(cb, IR_BUILTIN_OP, &a0_w, 1,
                              &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")}, &raw_ty, 1)->results[0];
    IrValue *a0 = irb_inst(cb, IR_POINTER_TO_ADDRESS_OP, &a0_rp, 1,
                           &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
    *w0_out = irb_inst(cb, IR_LOAD_OP, &a0, 1,
                       &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *a1_w = emit_word_bin(cb, "add_Word", a0_w, emit_word_lit(cb, 8), word_ty);
    IrValue *a1_rp = irb_inst(cb, IR_BUILTIN_OP, &a1_w, 1,
                              &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")}, &raw_ty, 1)->results[0];
    IrValue *a1 = irb_inst(cb, IR_POINTER_TO_ADDRESS_OP, &a1_rp, 1,
                           &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
    *w1_out = irb_inst(cb, IR_LOAD_OP, &a1, 1,
                       &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
}

static void emit_store_str_pair_at(IrB *cb, IrValue *elems_w, IrValue *bucket,
                                   IrValue *w0, IrValue *w1) {
    const Ty *word_ty = ty_builtin(cb->m->cx, "Word");
    const Ty *raw_ty = ty_builtin(cb->m->cx, "RawPointer");
    IrValue *off = emit_word_bin(cb, "shl_Word", bucket, emit_word_lit(cb, 4), word_ty);
    IrValue *a0_w = emit_word_bin(cb, "add_Word", elems_w, off, word_ty);
    IrValue *a0_rp = irb_inst(cb, IR_BUILTIN_OP, &a0_w, 1,
                              &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")}, &raw_ty, 1)->results[0];
    IrValue *a0 = irb_inst(cb, IR_POINTER_TO_ADDRESS_OP, &a0_rp, 1,
                           &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
    (void)irb_inst(cb, IR_STORE_OP, (IrValue *[]){w0, a0}, 2,
                   &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
    IrValue *a1_w = emit_word_bin(cb, "add_Word", a0_w, emit_word_lit(cb, 8), word_ty);
    IrValue *a1_rp = irb_inst(cb, IR_BUILTIN_OP, &a1_w, 1,
                              &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")}, &raw_ty, 1)->results[0];
    IrValue *a1 = irb_inst(cb, IR_POINTER_TO_ADDRESS_OP, &a1_rp, 1,
                           &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
    (void)irb_inst(cb, IR_STORE_OP, (IrValue *[]){w1, a1}, 2,
                   &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
}

/* Probe Set<String> for small-ASCII6 no-CR key (kw0, kw1).
 * Jumps to bb_found(bucket), bb_miss(bucket), or bb_bail() if an occupied
 * bucket holds a non-small/CR string whose equality cannot be checked bitwise. */
static void emit_set_str_probe_preloaded(IrB *cb,
                                         IrValue *iv0, IrValue *iv1,
                                         IrValue *iv2, IrValue *iv3,
                                         IrValue *mask,
                                         IrValue *bitmap_w, IrValue *elems_w,
                                         IrValue *kw0, IrValue *kw1, IrValue *klen,
                                         IrBlock *bb_found, IrBlock *bb_miss,
                                         IrBlock *bb_bail, IrValue **hash_out) {
    const Ty *word_ty = ty_builtin(cb->m->cx, "Word");
    const Ty *raw_ty = ty_builtin(cb->m->cx, "RawPointer");
    const Ty *i1_ty = ty_builtin(cb->m->cx, "Int1");

    IrValue *hash = emit_sip_hash_small6(cb, iv0, iv1, iv2, iv3, kw0, klen);
    if (hash_out) *hash_out = hash;
    IrValue *b0 = emit_word_bin(cb, "and_Word", hash, mask, word_ty);

    IrBlock *bb_probe = irb_block(cb);
    IrBlock *bb_chk = irb_block(cb);
    IrBlock *bb_chk_safe = irb_block(cb);
    IrBlock *bb_step = irb_block(cb);
    IrBlock *bb_empty = irb_block(cb);
    IrBlock *bb_hit = irb_block(cb);
    IrValue *b_cur = irb_param(cb, bb_probe, word_ty, false, IR_NONE);
    irb_br(cb, bb_probe, &b0, 1);

    irb_at(cb, bb_probe);
    IrValue *w_off = emit_word_bin(cb, "shl_Word",
                                   emit_word_bin(cb, "lshr_Word", b_cur, emit_word_lit(cb, 6), word_ty),
                                   emit_word_lit(cb, 3), word_ty);
    IrValue *w_addr_w = emit_word_bin(cb, "add_Word", bitmap_w, w_off, word_ty);
    IrValue *w_rp = irb_inst(cb, IR_BUILTIN_OP, &w_addr_w, 1,
                             &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")}, &raw_ty, 1)->results[0];
    IrValue *w_addr = irb_inst(cb, IR_POINTER_TO_ADDRESS_OP, &w_rp, 1,
                               &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
    IrValue *word = irb_inst(cb, IR_LOAD_OP, &w_addr, 1,
                             &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *bit_idx = emit_word_bin(cb, "and_Word", b_cur, emit_word_lit(cb, 63), word_ty);
    IrValue *bit = emit_word_bin(cb, "and_Word",
                                 emit_word_bin(cb, "lshr_Word", word, bit_idx, word_ty),
                                 emit_word_lit(cb, 1), word_ty);
    IrValue *occ = emit_word_bin(cb, "cmp_ne_Word", bit, emit_word_lit(cb, 0), i1_ty);
    irb_cond_br(cb, occ, bb_chk, bb_empty);

    irb_at(cb, bb_empty);
    irb_br(cb, bb_miss, &b_cur, 1);

    irb_at(cb, bb_chk);
    IrValue *cw0 = NULL, *cw1 = NULL;
    emit_load_str_pair_at(cb, elems_w, b_cur, &cw0, &cw1);
    IrValue *eq0 = emit_word_bin(cb, "cmp_eq_Word", cw0, kw0, i1_ty);
    IrValue *eq1 = emit_word_bin(cb, "cmp_eq_Word", cw1, kw1, i1_ty);
    IrValue *eq = emit_word_bin(cb, "and_Int1", eq0, eq1, i1_ty);
    irb_cond_br(cb, eq, bb_hit, bb_chk_safe);

    irb_at(cb, bb_chk_safe);
    /* Only safe to skip unequal occupied bucket if it is small ASCII without CR. */
    IrValue *top = emit_word_bin(cb, "and_Word", cw1,
                                 emit_word_lit(cb, UINT64_C(0xF000000000000000)), word_ty);
    IrValue *is_sa = emit_word_bin(cb, "cmp_eq_Word", top,
                                   emit_word_lit(cb, UINT64_C(0xE000000000000000)), i1_ty);
    IrValue *t0 = emit_word_bin(cb, "xor_Word", cw0,
                                emit_word_lit(cb, UINT64_C(0x0D0D0D0D0D0D0D0D)), word_ty);
    IrValue *s0 = emit_word_bin(cb, "sub_Word", t0,
                                emit_word_lit(cb, UINT64_C(0x0101010101010101)), word_ty);
    IrValue *n0 = emit_word_bin(cb, "xor_Word", t0, emit_word_lit(cb, UINT64_MAX), word_ty);
    IrValue *c0 = emit_word_bin(cb, "and_Word", emit_word_bin(cb, "and_Word", s0, n0, word_ty),
                                emit_word_lit(cb, UINT64_C(0x8080808080808080)), word_ty);
    IrValue *cw1_bytes = emit_word_bin(cb, "and_Word", cw1,
                                       emit_word_lit(cb, UINT64_C(0x00FFFFFFFFFFFFFF)), word_ty);
    IrValue *t1 = emit_word_bin(cb, "xor_Word", cw1_bytes,
                                emit_word_lit(cb, UINT64_C(0x0D0D0D0D0D0D0D0D)), word_ty);
    IrValue *s1 = emit_word_bin(cb, "sub_Word", t1,
                                emit_word_lit(cb, UINT64_C(0x0101010101010101)), word_ty);
    IrValue *n1 = emit_word_bin(cb, "xor_Word", t1, emit_word_lit(cb, UINT64_MAX), word_ty);
    IrValue *c1 = emit_word_bin(cb, "and_Word", emit_word_bin(cb, "and_Word", s1, n1, word_ty),
                                emit_word_lit(cb, UINT64_C(0x8080808080808080)), word_ty);
    IrValue *no_cr = emit_word_bin(cb, "cmp_eq_Word",
                                   emit_word_bin(cb, "or_Word", c0, c1, word_ty),
                                   emit_word_lit(cb, 0), i1_ty);
    IrValue *safe_ne = emit_word_bin(cb, "and_Int1", is_sa, no_cr, i1_ty);
    irb_cond_br(cb, safe_ne, bb_step, bb_bail);

    irb_at(cb, bb_hit);
    irb_br(cb, bb_found, &b_cur, 1);

    irb_at(cb, bb_step);
    IrValue *b_next = emit_word_bin(cb, "and_Word",
                                    emit_word_bin(cb, "add_Word", b_cur, emit_word_lit(cb, 1), word_ty),
                                    mask, word_ty);
    irb_br(cb, bb_probe, &b_next, 1);
}

static void emit_set_str_insert_unique_hash(IrB *cb, IrValue *hash,
                                            IrValue *res_mask, IrValue *res_bitmap_w,
                                            IrValue *res_elems_w,
                                            IrValue *w0, IrValue *w1) {
    const Ty *word_ty = ty_builtin(cb->m->cx, "Word");
    const Ty *raw_ty = ty_builtin(cb->m->cx, "RawPointer");
    const Ty *i1_ty = ty_builtin(cb->m->cx, "Int1");

    IrValue *b0 = emit_word_bin(cb, "and_Word", hash, res_mask, word_ty);
    IrBlock *bb_lp = irb_block(cb);
    IrBlock *bb_step = irb_block(cb);
    IrBlock *bb_put = irb_block(cb);
    IrValue *b_cur = irb_param(cb, bb_lp, word_ty, false, IR_NONE);
    irb_br(cb, bb_lp, &b0, 1);

    irb_at(cb, bb_lp);
    IrValue *w_off = emit_word_bin(cb, "shl_Word",
                                   emit_word_bin(cb, "lshr_Word", b_cur, emit_word_lit(cb, 6), word_ty),
                                   emit_word_lit(cb, 3), word_ty);
    IrValue *w_addr_w = emit_word_bin(cb, "add_Word", res_bitmap_w, w_off, word_ty);
    IrValue *w_rp = irb_inst(cb, IR_BUILTIN_OP, &w_addr_w, 1,
                             &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")}, &raw_ty, 1)->results[0];
    IrValue *w_addr = irb_inst(cb, IR_POINTER_TO_ADDRESS_OP, &w_rp, 1,
                               &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
    IrValue *word = irb_inst(cb, IR_LOAD_OP, &w_addr, 1,
                             &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *b_idx = emit_word_bin(cb, "and_Word", b_cur, emit_word_lit(cb, 63), word_ty);
    IrValue *bit = emit_word_bin(cb, "and_Word",
                                 emit_word_bin(cb, "lshr_Word", word, b_idx, word_ty),
                                 emit_word_lit(cb, 1), word_ty);
    IrValue *occ = emit_word_bin(cb, "cmp_ne_Word", bit, emit_word_lit(cb, 0), i1_ty);
    irb_cond_br(cb, occ, bb_step, bb_put);

    irb_at(cb, bb_step);
    IrValue *b_nxt = emit_word_bin(cb, "and_Word",
                                   emit_word_bin(cb, "add_Word", b_cur, emit_word_lit(cb, 1), word_ty),
                                   res_mask, word_ty);
    irb_br(cb, bb_lp, &b_nxt, 1);

    irb_at(cb, bb_put);
    IrValue *nword = emit_word_bin(cb, "or_Word", word,
                                   emit_word_bin(cb, "shl_Word", emit_word_lit(cb, 1), b_idx, word_ty),
                                   word_ty);
    (void)irb_inst(cb, IR_STORE_OP, (IrValue *[]){nword, w_addr}, 2,
                   &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
    emit_store_str_pair_at(cb, res_elems_w, b_cur, w0, w1);
}

static IrValue *emit_load_set_mask(IrB *cb, IrValue *base_w) {
    const Ty *word_ty = ty_builtin(cb->m->cx, "Word");
    const Ty *raw_ty = ty_builtin(cb->m->cx, "RawPointer");
    const Ty *i8_ty = ty_builtin(cb->m->cx, "Int8");
    IrValue *sc_w = emit_word_bin(cb, "add_Word", base_w,
                                  emit_word_lit(cb, (uint64_t)SPEC_SET_SCALE_OFFSET), word_ty);
    IrValue *sc_rp = irb_inst(cb, IR_BUILTIN_OP, &sc_w, 1,
                              &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")}, &raw_ty, 1)->results[0];
    IrValue *sc_a = irb_inst(cb, IR_POINTER_TO_ADDRESS_OP, &sc_rp, 1,
                             &(IrAttrs){.ty = i8_ty}, NULL, 0)->results[0];
    IrValue *sc8 = irb_inst(cb, IR_LOAD_OP, &sc_a, 1,
                            &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *sc = irb_inst(cb, IR_BUILTIN_OP, &sc8, 1,
                           &(IrAttrs){.text = sv_from_cstr("zext_Int8_Word")}, &word_ty, 1)->results[0];
    IrValue *neg1 = emit_word_lit(cb, UINT64_MAX);
    return emit_word_bin(cb, "xor_Word", emit_word_bin(cb, "shl_Word", neg1, sc, word_ty), neg1, word_ty);
}

/* Returns Word status: 0 = slow path, 1 = miss, 2 = hit. */
static IrFunc *get_or_make_set_str_contains_helper(IrModule *m, IrFunc *exec_seed_fn) {
    static const char *const sym = "__rapidc_set_try_contains_str";
    IrFunc *fn = ir_find_func(m, sym);
    if (fn) return fn->refused ? NULL : fn;

    const Ty *word_ty = ty_builtin(m->cx, "Word");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    IrSlotTy params[5] = {
        {.ty = word_ty, .conv = IR_IN_TRIVIAL},
        {.ty = word_ty, .conv = IR_IN_TRIVIAL},
        {.ty = word_ty, .conv = IR_IN_TRIVIAL},
        {.ty = word_ty, .conv = IR_IN_TRIVIAL},
        {.ty = word_ty, .conv = IR_IN_TRIVIAL},
    };
    IrSlotTy res = {.ty = word_ty, .conv = IR_OUT_TRIVIAL};
    IrSig s = {.rep = IR_REP_THIN, .params = params, .param_count = 5, .results = &res, .result_count = 1};
    const IrSig *sig = ir_sig(m->cx, &s);
    if (!sig) return NULL;
    fn = ir_func(m, sym, IR_PRIVATE, sig, NULL);
    if (!fn) return NULL;
    fn->stage = IR_CANONICAL;
    fn->is_declaration = false;

    IrB cb = {.m = m, .f = fn, .block = NULL};
    IrBlock *bb0 = irb_block(&cb);
    IrBlock *bb_slow = irb_block(&cb);
    IrBlock *bb_nat = irb_block(&cb);
    IrBlock *bb_do_probe = irb_block(&cb);
    IrBlock *bb_found = irb_block(&cb);
    IrBlock *bb_miss = irb_block(&cb);

    IrValue *bits = irb_param(&cb, bb0, word_ty, false, IR_NONE);
    IrValue *kw0 = irb_param(&cb, bb0, word_ty, false, IR_NONE);
    IrValue *kw1 = irb_param(&cb, bb0, word_ty, false, IR_NONE);
    IrValue *ex0 = irb_param(&cb, bb0, word_ty, false, IR_NONE);
    IrValue *ex1 = irb_param(&cb, bb0, word_ty, false, IR_NONE);
    (void)irb_param(&cb, bb_found, word_ty, false, IR_NONE);
    (void)irb_param(&cb, bb_miss, word_ty, false, IR_NONE);

    irb_at(&cb, bb0);
    IrValue *klen = NULL;
    IrValue *ok_k = emit_str_is_small_ascii6_no_cr(&cb, kw0, kw1, &klen);
    IrValue *is_bad = emit_dict_nonnative_check(&cb, bits);
    IrValue *not_k = emit_word_bin(&cb, "xor_Int1", ok_k,
                                   irb_inst(&cb, IR_INTEGER_LITERAL_OP, NULL, 0,
                                            &(IrAttrs){.ty = i1_ty, .text = sv_from_cstr("1")},
                                            NULL, 0)->results[0], i1_ty);
    irb_cond_br(&cb, emit_word_bin(&cb, "or_Int1", is_bad, not_k, i1_ty), bb_slow, bb_nat);

    irb_at(&cb, bb_slow);
    irb_return(&cb, emit_word_lit(&cb, 0));

    irb_at(&cb, bb_nat);
    IrValue *base_w = emit_word_bin(&cb, "and_Word", bits,
                                    emit_word_lit(&cb, SPEC_BRIDGE_ADDR_MASK), word_ty);
    IrValue *cnt = emit_load_word_at(&cb, base_w, SPEC_SET_COUNT_OFFSET);
    IrBlock *bb_empty = irb_block(&cb);
    irb_cond_br(&cb, emit_word_bin(&cb, "cmp_eq_Word", cnt, emit_word_lit(&cb, 0), i1_ty),
                bb_empty, bb_do_probe);
    irb_at(&cb, bb_empty);
    irb_return(&cb, emit_word_lit(&cb, 1));

    irb_at(&cb, bb_do_probe);
    IrValue *seed = emit_load_word_at(&cb, base_w, SPEC_SET_SEED_OFFSET);
    IrValue *iv0 = NULL, *iv1 = NULL, *iv2 = NULL, *iv3 = NULL;
    (void)exec_seed_fn;
    emit_sip_init_state_xy(&cb, ex0, ex1, seed, &iv0, &iv1, &iv2, &iv3);
    IrValue *mask = emit_load_set_mask(&cb, base_w);
    IrValue *elems_w = emit_load_word_at(&cb, base_w, SPEC_SET_ELEMS_OFFSET);
    IrValue *bitmap_w = emit_word_bin(&cb, "add_Word", base_w,
                                      emit_word_lit(&cb, (uint64_t)SPEC_SET_BITMAP_OFFSET), word_ty);
    emit_set_str_probe_preloaded(&cb, iv0, iv1, iv2, iv3, mask, bitmap_w, elems_w,
                                 kw0, kw1, klen, bb_found, bb_miss, bb_slow, NULL);

    irb_at(&cb, bb_found);
    irb_return(&cb, emit_word_lit(&cb, 2));
    irb_at(&cb, bb_miss);
    irb_return(&cb, emit_word_lit(&cb, 1));

    ir_preds(fn);
    sink_shift_literals(fn);
    if (!ir_verify_func(m, fn)) { fn->refused = true; return NULL; }
    return fn;
}

/* Returns Word status: 0 = slow path, 1 = already present, 2 = inserted. */
static IrFunc *get_or_make_set_str_insert_helper(IrModule *m, IrFunc *exec_seed_fn) {
    static const char *const sym = "__rapidc_set_try_insert_str";
    IrFunc *fn = ir_find_func(m, sym);
    if (fn) return fn->refused ? NULL : fn;

    const Ty *word_ty = ty_builtin(m->cx, "Word");
    const Ty *raw_ty = ty_builtin(m->cx, "RawPointer");
    const Ty *bridge_ty = ty_builtin(m->cx, "BridgeObject");
    const Ty *i32_ty = ty_builtin(m->cx, "Int32");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");

    IrSlotTy params[5] = {
        {.ty = raw_ty, .conv = IR_IN_TRIVIAL},
        {.ty = word_ty, .conv = IR_IN_TRIVIAL},
        {.ty = word_ty, .conv = IR_IN_TRIVIAL},
        {.ty = word_ty, .conv = IR_IN_TRIVIAL},
        {.ty = word_ty, .conv = IR_IN_TRIVIAL},
    };
    IrSlotTy res = {.ty = word_ty, .conv = IR_OUT_TRIVIAL};
    IrSig s = {.rep = IR_REP_THIN, .params = params, .param_count = 5, .results = &res, .result_count = 1};
    const IrSig *sig = ir_sig(m->cx, &s);
    if (!sig) return NULL;
    fn = ir_func(m, sym, IR_PRIVATE, sig, NULL);
    if (!fn) return NULL;
    fn->stage = IR_CANONICAL;
    fn->is_declaration = false;

    IrB cb = {.m = m, .f = fn, .block = NULL};
    IrBlock *bb0 = irb_block(&cb);
    IrBlock *bb_slow = irb_block(&cb);
    IrBlock *bb_chk_uniq = irb_block(&cb);
    IrBlock *bb_nat = irb_block(&cb);
    IrBlock *bb_found = irb_block(&cb);
    IrBlock *bb_miss = irb_block(&cb);
    IrBlock *bb_insert = irb_block(&cb);

    IrValue *raw_rp = irb_param(&cb, bb0, raw_ty, false, IR_NONE);
    IrValue *kw0 = irb_param(&cb, bb0, word_ty, false, IR_NONE);
    IrValue *kw1 = irb_param(&cb, bb0, word_ty, false, IR_NONE);
    IrValue *ex0 = irb_param(&cb, bb0, word_ty, false, IR_NONE);
    IrValue *ex1 = irb_param(&cb, bb0, word_ty, false, IR_NONE);
    (void)irb_param(&cb, bb_found, word_ty, false, IR_NONE);
    IrValue *miss_b = irb_param(&cb, bb_miss, word_ty, false, IR_NONE);

    irb_at(&cb, bb0);
    IrValue *klen = NULL;
    IrValue *ok_k = emit_str_is_small_ascii6_no_cr(&cb, kw0, kw1, &klen);
    IrValue *raw_addr = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &raw_rp, 1,
                                 &(IrAttrs){.ty = bridge_ty}, NULL, 0)->results[0];
    IrValue *bits = emit_load_bridge_bits_from_addr(&cb, raw_addr);
    IrValue *is_bad = emit_dict_nonnative_check(&cb, bits);
    IrValue *not_k = emit_word_bin(&cb, "xor_Int1", ok_k,
                                   irb_inst(&cb, IR_INTEGER_LITERAL_OP, NULL, 0,
                                            &(IrAttrs){.ty = i1_ty, .text = sv_from_cstr("1")},
                                            NULL, 0)->results[0], i1_ty);
    irb_cond_br(&cb, emit_word_bin(&cb, "or_Int1", is_bad, not_k, i1_ty), bb_slow, bb_chk_uniq);

    irb_at(&cb, bb_slow);
    irb_return(&cb, emit_word_lit(&cb, 0));

    irb_at(&cb, bb_chk_uniq);
    IrValue *base_w = emit_word_bin(&cb, "and_Word", bits,
                                    emit_word_lit(&cb, SPEC_BRIDGE_ADDR_MASK), word_ty);
    IrValue *base_ptr = irb_inst(&cb, IR_BUILTIN_OP, &base_w, 1,
                                 &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")}, &raw_ty, 1)->results[0];
    IrFunc *uniq_fn = get_or_make_is_unique_native(m);
    IrValue *is_u = NULL;
    if (uniq_fn) {
        IrValue *ufref = irb_func_ref(&cb, uniq_fn);
        is_u = irb_inst(&cb, IR_APPLY_OP, (IrValue *[]){ufref, base_ptr}, 2, NULL, NULL, 0)->results[0];
    } else {
        is_u = irb_inst(&cb, IR_IS_UNIQUE_OP, &raw_addr, 1, NULL, NULL, 0)->results[0];
    }
    irb_cond_br(&cb, is_u, bb_nat, bb_slow);

    irb_at(&cb, bb_nat);
    IrValue *seed = emit_load_word_at(&cb, base_w, SPEC_SET_SEED_OFFSET);
    IrValue *iv0 = NULL, *iv1 = NULL, *iv2 = NULL, *iv3 = NULL;
    (void)exec_seed_fn;
    emit_sip_init_state_xy(&cb, ex0, ex1, seed, &iv0, &iv1, &iv2, &iv3);
    IrValue *mask = emit_load_set_mask(&cb, base_w);
    IrValue *elems_w = emit_load_word_at(&cb, base_w, SPEC_SET_ELEMS_OFFSET);
    IrValue *bitmap_w = emit_word_bin(&cb, "add_Word", base_w,
                                      emit_word_lit(&cb, (uint64_t)SPEC_SET_BITMAP_OFFSET), word_ty);
    emit_set_str_probe_preloaded(&cb, iv0, iv1, iv2, iv3, mask, bitmap_w, elems_w,
                                 kw0, kw1, klen, bb_found, bb_miss, bb_slow, NULL);

    irb_at(&cb, bb_found);
    irb_return(&cb, emit_word_lit(&cb, 1));

    irb_at(&cb, bb_miss);
    IrValue *cnt_a = emit_dict_field_addr(&cb, base_ptr, SPEC_SET_COUNT_OFFSET, word_ty);
    IrValue *cnt = irb_inst(&cb, IR_LOAD_OP, &cnt_a, 1,
                            &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *cap = emit_load_word_at(&cb, base_w, SPEC_SET_CAP_OFFSET);
    IrBlock *bb_full = irb_block(&cb);
    irb_cond_br(&cb, emit_word_bin(&cb, "cmp_slt_Word", cnt, cap, i1_ty), bb_insert, bb_full);

    irb_at(&cb, bb_full);
    /* Native, unique, key absent, count >= cap: signal fast resize path. */
    irb_return(&cb, emit_word_lit(&cb, 3));

    irb_at(&cb, bb_insert);
    IrValue *one = emit_word_lit(&cb, 1);
    IrValue *w_off = emit_word_bin(&cb, "shl_Word",
                                   emit_word_bin(&cb, "lshr_Word", miss_b, emit_word_lit(&cb, 6), word_ty),
                                   emit_word_lit(&cb, 3), word_ty);
    IrValue *w_addr_w = emit_word_bin(&cb, "add_Word", bitmap_w, w_off, word_ty);
    IrValue *w_rp = irb_inst(&cb, IR_BUILTIN_OP, &w_addr_w, 1,
                             &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")}, &raw_ty, 1)->results[0];
    IrValue *w_addr = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &w_rp, 1,
                               &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
    IrValue *word = irb_inst(&cb, IR_LOAD_OP, &w_addr, 1,
                             &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *b_idx = emit_word_bin(&cb, "and_Word", miss_b, emit_word_lit(&cb, 63), word_ty);
    IrValue *nword = emit_word_bin(&cb, "or_Word", word,
                                   emit_word_bin(&cb, "shl_Word", one, b_idx, word_ty), word_ty);
    (void)irb_inst(&cb, IR_STORE_OP, (IrValue *[]){nword, w_addr}, 2,
                   &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
    emit_store_str_pair_at(&cb, elems_w, miss_b, kw0, kw1);
    IrValue *ncnt = emit_word_bin(&cb, "add_Word", cnt, one, word_ty);
    (void)irb_inst(&cb, IR_STORE_OP, (IrValue *[]){ncnt, cnt_a}, 2,
                   &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
    IrValue *age_a = emit_dict_field_addr(&cb, base_ptr, SPEC_SET_AGE_OFFSET, i32_ty);
    IrValue *age = irb_inst(&cb, IR_LOAD_OP, &age_a, 1,
                            &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *one32 = irb_inst(&cb, IR_INTEGER_LITERAL_OP, NULL, 0,
                              &(IrAttrs){.ty = i32_ty, .text = sv_from_cstr("1")}, NULL, 0)->results[0];
    IrValue *nage = irb_inst(&cb, IR_BUILTIN_OP, (IrValue *[]){age, one32}, 2,
                             &(IrAttrs){.text = sv_from_cstr("add_Int32")}, &i32_ty, 1)->results[0];
    (void)irb_inst(&cb, IR_STORE_OP, (IrValue *[]){nage, age_a}, 2,
                   &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
    irb_return(&cb, emit_word_lit(&cb, 2));

    ir_preds(fn);
    sink_shift_literals(fn);
    if (!ir_verify_func(m, fn)) { fn->refused = true; return NULL; }
    return fn;
}

/* mode: 0 = union, 1 = intersection, 2 = subtracting for Set<String> (small ASCII6 no-CR). */
static IrFunc *get_or_make_set_str_alg_helper(IrModule *m, IrFunc *exec_seed_fn, int mode) {
    static const char *const syms[3] = {
        "__rapidc_set_union_str",
        "__rapidc_set_inter_str",
        "__rapidc_set_sub_str",
    };
    const char *sym = syms[mode];
    IrFunc *fn = ir_find_func(m, sym);
    if (fn) return fn->refused ? NULL : fn;

    const Ty *word_ty = ty_builtin(m->cx, "Word");
    const Ty *raw_ty = ty_builtin(m->cx, "RawPointer");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");

    IrSlotTy params[3] = {
        {.ty = word_ty, .conv = IR_IN_TRIVIAL},
        {.ty = word_ty, .conv = IR_IN_TRIVIAL},
        {.ty = word_ty, .conv = IR_IN_TRIVIAL},
    };
    IrSlotTy res = {.ty = word_ty, .conv = IR_OUT_TRIVIAL};
    IrSig s = {.rep = IR_REP_THIN, .params = params, .param_count = 3, .results = &res, .result_count = 1};
    const IrSig *sig = ir_sig(m->cx, &s);
    if (!sig) return NULL;
    fn = ir_func(m, sym, IR_PRIVATE, sig, NULL);
    if (!fn) return NULL;
    fn->stage = IR_CANONICAL;
    fn->is_declaration = false;

    IrB cb = {.m = m, .f = fn, .block = NULL};
    IrBlock *bb0 = irb_block(&cb);
    IrBlock *bb_slow = irb_block(&cb);
    IrBlock *bb_chk = irb_block(&cb);
    IrBlock *bb_go = irb_block(&cb);
    IrValue *res_bits = irb_param(&cb, bb0, word_ty, false, IR_NONE);
    IrValue *a_bits = irb_param(&cb, bb0, word_ty, false, IR_NONE);
    IrValue *b_bits = irb_param(&cb, bb0, word_ty, false, IR_NONE);

    irb_at(&cb, bb0);
    IrValue *bad_r = emit_dict_nonnative_check(&cb, res_bits);
    IrValue *bad_a = emit_dict_nonnative_check(&cb, a_bits);
    IrValue *bad_b = emit_dict_nonnative_check(&cb, b_bits);
    irb_cond_br(&cb, emit_word_bin(&cb, "or_Int1", bad_r,
                                   emit_word_bin(&cb, "or_Int1", bad_a, bad_b, i1_ty), i1_ty),
                bb_slow, bb_chk);

    irb_at(&cb, bb_slow);
    irb_return(&cb, emit_word_lit(&cb, 0));

    irb_at(&cb, bb_chk);
    IrValue *am = emit_word_lit(&cb, SPEC_BRIDGE_ADDR_MASK);
    IrValue *res_p = emit_word_bin(&cb, "and_Word", res_bits, am, word_ty);
    IrValue *a_p = emit_word_bin(&cb, "and_Word", a_bits, am, word_ty);
    IrValue *b_p = emit_word_bin(&cb, "and_Word", b_bits, am, word_ty);
    IrValue *a_cnt = emit_load_word_at(&cb, a_p, SPEC_SET_COUNT_OFFSET);
    IrValue *b_cnt = emit_load_word_at(&cb, b_p, SPEC_SET_COUNT_OFFSET);
    IrValue *res_cap = emit_load_word_at(&cb, res_p, SPEC_SET_CAP_OFFSET);
    IrValue *res_cnt0 = emit_load_word_at(&cb, res_p, SPEC_SET_COUNT_OFFSET);
    IrValue *zero = emit_word_lit(&cb, 0);
    IrValue *ok_empty = emit_word_bin(&cb, "cmp_eq_Word", res_cnt0, zero, i1_ty);
    IrValue *ok_cap = NULL;
    if (mode == 0) {
        IrValue *sum = emit_word_bin(&cb, "add_Word", a_cnt, b_cnt, word_ty);
        IrValue *no_ov = emit_word_bin(&cb, "cmp_uge_Word", sum, a_cnt, i1_ty);
        IrValue *fit = emit_word_bin(&cb, "cmp_uge_Word", res_cap, sum, i1_ty);
        ok_cap = emit_word_bin(&cb, "and_Int1", no_ov, fit, i1_ty);
    } else if (mode == 1) {
        IrValue *fit_a = emit_word_bin(&cb, "cmp_uge_Word", res_cap, a_cnt, i1_ty);
        IrValue *fit_b = emit_word_bin(&cb, "cmp_uge_Word", res_cap, b_cnt, i1_ty);
        ok_cap = emit_word_bin(&cb, "or_Int1", fit_a, fit_b, i1_ty);
    } else {
        ok_cap = emit_word_bin(&cb, "cmp_uge_Word", res_cap, a_cnt, i1_ty);
    }
    irb_cond_br(&cb, emit_word_bin(&cb, "and_Int1", ok_empty, ok_cap, i1_ty), bb_go, bb_slow);

    irb_at(&cb, bb_go);
    IrValue *res_seed = emit_load_word_at(&cb, res_p, SPEC_SET_SEED_OFFSET);
    IrValue *res_elems = emit_load_word_at(&cb, res_p, SPEC_SET_ELEMS_OFFSET);
    IrValue *res_bitmap = emit_word_bin(&cb, "add_Word", res_p,
                                        emit_word_lit(&cb, (uint64_t)SPEC_SET_BITMAP_OFFSET), word_ty);
    IrValue *res_mask = emit_load_set_mask(&cb, res_p);
    IrValue *out_cnt = zero;

    if (mode == 0) {
        IrValue *riv0 = NULL, *riv1 = NULL, *riv2 = NULL, *riv3 = NULL;
        emit_sip_init_state(&cb, exec_seed_fn, res_seed, &riv0, &riv1, &riv2, &riv3);
        IrValue *a_nw = emit_load_set_nwords(&cb, a_p);
        IrValue *a_bm_mask = emit_load_set_bm_mask(&cb, a_p);
        IrValue *a_bm = emit_word_bin(&cb, "add_Word", a_p,
                                      emit_word_lit(&cb, (uint64_t)SPEC_SET_BITMAP_OFFSET), word_ty);
        IrValue *a_el = emit_load_word_at(&cb, a_p, SPEC_SET_ELEMS_OFFSET);

        IrBlock *p1_hdr = irb_block(&cb);
        IrBlock *p1_body = irb_block(&cb);
        IrBlock *p1_take = irb_block(&cb);
        IrBlock *p1_bit = irb_block(&cb);
        IrBlock *p1_ok = irb_block(&cb);
        IrBlock *p1_bmore = irb_block(&cb);
        IrBlock *p1_next_w = irb_block(&cb);
        IrBlock *p1_done = irb_block(&cb);
        IrValue *p1_wi = irb_param(&cb, p1_hdr, word_ty, false, IR_NONE);
        IrValue *p1_w = irb_param(&cb, p1_bit, word_ty, false, IR_NONE);
        irb_br(&cb, p1_hdr, &zero, 1);

        irb_at(&cb, p1_hdr);
        irb_cond_br(&cb, emit_word_bin(&cb, "cmp_ult_Word", p1_wi, a_nw, i1_ty), p1_body, p1_done);

        irb_at(&cb, p1_body);
        IrValue *w1_aw = emit_word_bin(&cb, "add_Word", a_bm,
                                       emit_word_bin(&cb, "shl_Word", p1_wi, emit_word_lit(&cb, 3), word_ty),
                                       word_ty);
        IrValue *w1_rp = irb_inst(&cb, IR_BUILTIN_OP, &w1_aw, 1,
                                  &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")}, &raw_ty, 1)->results[0];
        IrValue *w1_pa = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &w1_rp, 1,
                                  &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
        IrValue *w1 = emit_word_bin(&cb, "and_Word",
                                    irb_inst(&cb, IR_LOAD_OP, &w1_pa, 1,
                                             &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0],
                                    a_bm_mask, word_ty);
        irb_cond_br(&cb, emit_word_bin(&cb, "cmp_ne_Word", w1, zero, i1_ty), p1_take, p1_next_w);

        irb_at(&cb, p1_take);
        irb_br(&cb, p1_bit, &w1, 1);

        irb_at(&cb, p1_bit);
        IrValue *tz1 = irb_inst(&cb, IR_BUILTIN_OP, (IrValue *[]){p1_w, zero}, 2,
                                &(IrAttrs){.text = sv_from_cstr("int_cttz_Word")}, &word_ty, 1)->results[0];
        IrValue *p1_w2 = emit_word_bin(&cb, "and_Word", p1_w,
                                       emit_word_bin(&cb, "sub_Word", p1_w, emit_word_lit(&cb, 1), word_ty),
                                       word_ty);
        IrValue *bk1 = emit_word_bin(&cb, "or_Word",
                                     emit_word_bin(&cb, "shl_Word", p1_wi, emit_word_lit(&cb, 6), word_ty),
                                     tz1, word_ty);
        IrValue *s1_w0 = NULL, *s1_w1 = NULL, *s1_len = NULL;
        emit_load_str_pair_at(&cb, a_el, bk1, &s1_w0, &s1_w1);
        irb_cond_br(&cb, emit_str_is_small_ascii6_no_cr(&cb, s1_w0, s1_w1, &s1_len), p1_ok, bb_slow);

        irb_at(&cb, p1_ok);
        IrValue *h1 = emit_sip_hash_small6(&cb, riv0, riv1, riv2, riv3, s1_w0, s1_len);
        emit_set_str_insert_unique_hash(&cb, h1, res_mask, res_bitmap, res_elems, s1_w0, s1_w1);
        irb_cond_br(&cb, emit_word_bin(&cb, "cmp_ne_Word", p1_w2, zero, i1_ty), p1_bmore, p1_next_w);

        irb_at(&cb, p1_bmore);
        irb_br(&cb, p1_bit, &p1_w2, 1);

        irb_at(&cb, p1_next_w);
        irb_br(&cb, p1_hdr, (IrValue *[]){emit_word_bin(&cb, "add_Word", p1_wi, emit_word_lit(&cb, 1), word_ty)}, 1);

        irb_at(&cb, p1_done);
        IrValue *b_nw = emit_load_set_nwords(&cb, b_p);
        IrValue *b_bm_mask = emit_load_set_bm_mask(&cb, b_p);
        IrValue *b_bm = emit_word_bin(&cb, "add_Word", b_p,
                                      emit_word_lit(&cb, (uint64_t)SPEC_SET_BITMAP_OFFSET), word_ty);
        IrValue *b_el = emit_load_word_at(&cb, b_p, SPEC_SET_ELEMS_OFFSET);

        IrBlock *p2_hdr = irb_block(&cb);
        IrBlock *p2_body = irb_block(&cb);
        IrBlock *p2_take = irb_block(&cb);
        IrBlock *p2_skip = irb_block(&cb);
        IrBlock *p2_bit = irb_block(&cb);
        IrBlock *p2_ok = irb_block(&cb);
        IrBlock *p2_found = irb_block(&cb);
        IrBlock *p2_miss = irb_block(&cb);
        IrBlock *p2_after = irb_block(&cb);
        IrBlock *p2_bmore = irb_block(&cb);
        IrBlock *p2_bdone = irb_block(&cb);
        IrBlock *p2_next_w = irb_block(&cb);
        IrBlock *p2_done = irb_block(&cb);
        IrValue *p2_wi = irb_param(&cb, p2_hdr, word_ty, false, IR_NONE);
        IrValue *p2_c = irb_param(&cb, p2_hdr, word_ty, false, IR_NONE);
        IrValue *p2_w = irb_param(&cb, p2_bit, word_ty, false, IR_NONE);
        IrValue *p2_bc = irb_param(&cb, p2_bit, word_ty, false, IR_NONE);
        (void)irb_param(&cb, p2_found, word_ty, false, IR_NONE);
        IrValue *p2_miss_b = irb_param(&cb, p2_miss, word_ty, false, IR_NONE);
        IrValue *p2_ac = irb_param(&cb, p2_after, word_ty, false, IR_NONE);
        IrValue *p2_nc = irb_param(&cb, p2_next_w, word_ty, false, IR_NONE);
        irb_br(&cb, p2_hdr, (IrValue *[]){zero, a_cnt}, 2);

        irb_at(&cb, p2_hdr);
        irb_cond_br(&cb, emit_word_bin(&cb, "cmp_ult_Word", p2_wi, b_nw, i1_ty), p2_body, p2_done);

        irb_at(&cb, p2_body);
        IrValue *w2_aw = emit_word_bin(&cb, "add_Word", b_bm,
                                       emit_word_bin(&cb, "shl_Word", p2_wi, emit_word_lit(&cb, 3), word_ty),
                                       word_ty);
        IrValue *w2_rp = irb_inst(&cb, IR_BUILTIN_OP, &w2_aw, 1,
                                  &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")}, &raw_ty, 1)->results[0];
        IrValue *w2_pa = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &w2_rp, 1,
                                  &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
        IrValue *w2 = emit_word_bin(&cb, "and_Word",
                                    irb_inst(&cb, IR_LOAD_OP, &w2_pa, 1,
                                             &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0],
                                    b_bm_mask, word_ty);
        irb_cond_br(&cb, emit_word_bin(&cb, "cmp_ne_Word", w2, zero, i1_ty), p2_take, p2_skip);
        irb_at(&cb, p2_take);
        irb_br(&cb, p2_bit, (IrValue *[]){w2, p2_c}, 2);
        irb_at(&cb, p2_skip);
        irb_br(&cb, p2_next_w, &p2_c, 1);

        irb_at(&cb, p2_bit);
        IrValue *tz2 = irb_inst(&cb, IR_BUILTIN_OP, (IrValue *[]){p2_w, zero}, 2,
                                &(IrAttrs){.text = sv_from_cstr("int_cttz_Word")}, &word_ty, 1)->results[0];
        IrValue *p2_w2 = emit_word_bin(&cb, "and_Word", p2_w,
                                       emit_word_bin(&cb, "sub_Word", p2_w, emit_word_lit(&cb, 1), word_ty),
                                       word_ty);
        IrValue *bk2 = emit_word_bin(&cb, "or_Word",
                                     emit_word_bin(&cb, "shl_Word", p2_wi, emit_word_lit(&cb, 6), word_ty),
                                     tz2, word_ty);
        IrValue *s2_w0 = NULL, *s2_w1 = NULL, *s2_len = NULL;
        emit_load_str_pair_at(&cb, b_el, bk2, &s2_w0, &s2_w1);
        irb_cond_br(&cb, emit_str_is_small_ascii6_no_cr(&cb, s2_w0, s2_w1, &s2_len), p2_ok, bb_slow);

        irb_at(&cb, p2_ok);
        emit_set_str_probe_preloaded(&cb, riv0, riv1, riv2, riv3, res_mask,
                                     res_bitmap, res_elems, s2_w0, s2_w1, s2_len,
                                     p2_found, p2_miss, bb_slow, NULL);

        irb_at(&cb, p2_found);
        irb_br(&cb, p2_after, &p2_bc, 1);

        irb_at(&cb, p2_miss);
        IrValue *rb_off = emit_word_bin(&cb, "shl_Word",
                                        emit_word_bin(&cb, "lshr_Word", p2_miss_b, emit_word_lit(&cb, 6), word_ty),
                                        emit_word_lit(&cb, 3), word_ty);
        IrValue *rb_aw = emit_word_bin(&cb, "add_Word", res_bitmap, rb_off, word_ty);
        IrValue *rb_rp = irb_inst(&cb, IR_BUILTIN_OP, &rb_aw, 1,
                                  &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")}, &raw_ty, 1)->results[0];
        IrValue *rb_pa = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &rb_rp, 1,
                                  &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
        IrValue *rb_old = irb_inst(&cb, IR_LOAD_OP, &rb_pa, 1,
                                   &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
        IrValue *rb_bi = emit_word_bin(&cb, "and_Word", p2_miss_b, emit_word_lit(&cb, 63), word_ty);
        IrValue *rb_new = emit_word_bin(&cb, "or_Word", rb_old,
                                        emit_word_bin(&cb, "shl_Word", emit_word_lit(&cb, 1), rb_bi, word_ty),
                                        word_ty);
        (void)irb_inst(&cb, IR_STORE_OP, (IrValue *[]){rb_new, rb_pa}, 2,
                       &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
        emit_store_str_pair_at(&cb, res_elems, p2_miss_b, s2_w0, s2_w1);
        irb_br(&cb, p2_after, (IrValue *[]){emit_word_bin(&cb, "add_Word", p2_bc, emit_word_lit(&cb, 1), word_ty)}, 1);

        irb_at(&cb, p2_after);
        irb_cond_br(&cb, emit_word_bin(&cb, "cmp_ne_Word", p2_w2, zero, i1_ty), p2_bmore, p2_bdone);
        irb_at(&cb, p2_bmore);
        irb_br(&cb, p2_bit, (IrValue *[]){p2_w2, p2_ac}, 2);
        irb_at(&cb, p2_bdone);
        irb_br(&cb, p2_next_w, &p2_ac, 1);

        irb_at(&cb, p2_next_w);
        irb_br(&cb, p2_hdr, (IrValue *[]){emit_word_bin(&cb, "add_Word", p2_wi, emit_word_lit(&cb, 1), word_ty), p2_nc}, 2);

        irb_at(&cb, p2_done);
        out_cnt = p2_c;
    } else {
        IrValue *src_p = a_p, *oth_p = b_p;
        if (mode == 1) {
            IrBlock *sw_a = irb_block(&cb);
            IrBlock *sw_b = irb_block(&cb);
            IrBlock *sw_j = irb_block(&cb);
            IrValue *jp_s = irb_param(&cb, sw_j, word_ty, false, IR_NONE);
            IrValue *jp_o = irb_param(&cb, sw_j, word_ty, false, IR_NONE);
            irb_cond_br(&cb, emit_word_bin(&cb, "cmp_ule_Word", a_cnt, b_cnt, i1_ty), sw_a, sw_b);
            irb_at(&cb, sw_a); irb_br(&cb, sw_j, (IrValue *[]){a_p, b_p}, 2);
            irb_at(&cb, sw_b); irb_br(&cb, sw_j, (IrValue *[]){b_p, a_p}, 2);
            irb_at(&cb, sw_j);
            src_p = jp_s;
            oth_p = jp_o;
        }
        IrValue *s_nw = emit_load_set_nwords(&cb, src_p);
        IrValue *s_bm_mask = emit_load_set_bm_mask(&cb, src_p);
        IrValue *s_bm = emit_word_bin(&cb, "add_Word", src_p,
                                      emit_word_lit(&cb, (uint64_t)SPEC_SET_BITMAP_OFFSET), word_ty);
        IrValue *s_el = emit_load_word_at(&cb, src_p, SPEC_SET_ELEMS_OFFSET);
        IrValue *o_seed = emit_load_word_at(&cb, oth_p, SPEC_SET_SEED_OFFSET);
        IrValue *o_mask = emit_load_set_mask(&cb, oth_p);
        IrValue *o_bm = emit_word_bin(&cb, "add_Word", oth_p,
                                      emit_word_lit(&cb, (uint64_t)SPEC_SET_BITMAP_OFFSET), word_ty);
        IrValue *o_el = emit_load_word_at(&cb, oth_p, SPEC_SET_ELEMS_OFFSET);
        /* Adopt `oth`'s seed into freshly allocated empty `res` to reuse probe hash. */
        IrValue *rs_aw = emit_word_bin(&cb, "add_Word", res_p,
                                       emit_word_lit(&cb, (uint64_t)SPEC_SET_SEED_OFFSET), word_ty);
        IrValue *rs_rp = irb_inst(&cb, IR_BUILTIN_OP, &rs_aw, 1,
                                  &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")}, &raw_ty, 1)->results[0];
        IrValue *rs_pa = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &rs_rp, 1,
                                  &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
        (void)irb_inst(&cb, IR_STORE_OP, (IrValue *[]){o_seed, rs_pa}, 2,
                       &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
        IrValue *oiv0 = NULL, *oiv1 = NULL, *oiv2 = NULL, *oiv3 = NULL;
        emit_sip_init_state(&cb, exec_seed_fn, o_seed, &oiv0, &oiv1, &oiv2, &oiv3);

        IrBlock *lp_hdr = irb_block(&cb);
        IrBlock *lp_body = irb_block(&cb);
        IrBlock *lp_take = irb_block(&cb);
        IrBlock *lp_skip = irb_block(&cb);
        IrBlock *lp_bit = irb_block(&cb);
        IrBlock *lp_ok = irb_block(&cb);
        IrBlock *lp_hit = irb_block(&cb);
        IrBlock *lp_miss = irb_block(&cb);
        IrBlock *lp_after = irb_block(&cb);
        IrBlock *lp_bmore = irb_block(&cb);
        IrBlock *lp_bdone = irb_block(&cb);
        IrBlock *lp_next_w = irb_block(&cb);
        IrBlock *lp_done = irb_block(&cb);

        IrValue *l_wi = irb_param(&cb, lp_hdr, word_ty, false, IR_NONE);
        IrValue *l_c = irb_param(&cb, lp_hdr, word_ty, false, IR_NONE);
        IrValue *l_w = irb_param(&cb, lp_bit, word_ty, false, IR_NONE);
        IrValue *l_bc = irb_param(&cb, lp_bit, word_ty, false, IR_NONE);
        (void)irb_param(&cb, lp_hit, word_ty, false, IR_NONE);
        (void)irb_param(&cb, lp_miss, word_ty, false, IR_NONE);
        IrValue *l_ac = irb_param(&cb, lp_after, word_ty, false, IR_NONE);
        IrValue *l_nc = irb_param(&cb, lp_next_w, word_ty, false, IR_NONE);
        irb_br(&cb, lp_hdr, (IrValue *[]){zero, zero}, 2);

        irb_at(&cb, lp_hdr);
        irb_cond_br(&cb, emit_word_bin(&cb, "cmp_ult_Word", l_wi, s_nw, i1_ty), lp_body, lp_done);

        irb_at(&cb, lp_body);
        IrValue *w_aw = emit_word_bin(&cb, "add_Word", s_bm,
                                      emit_word_bin(&cb, "shl_Word", l_wi, emit_word_lit(&cb, 3), word_ty),
                                      word_ty);
        IrValue *w_rp = irb_inst(&cb, IR_BUILTIN_OP, &w_aw, 1,
                                 &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")}, &raw_ty, 1)->results[0];
        IrValue *w_pa = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &w_rp, 1,
                                 &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
        IrValue *w = emit_word_bin(&cb, "and_Word",
                                   irb_inst(&cb, IR_LOAD_OP, &w_pa, 1,
                                            &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0],
                                   s_bm_mask, word_ty);
        irb_cond_br(&cb, emit_word_bin(&cb, "cmp_ne_Word", w, zero, i1_ty), lp_take, lp_skip);
        irb_at(&cb, lp_take);
        irb_br(&cb, lp_bit, (IrValue *[]){w, l_c}, 2);
        irb_at(&cb, lp_skip);
        irb_br(&cb, lp_next_w, &l_c, 1);

        irb_at(&cb, lp_bit);
        IrValue *tz = irb_inst(&cb, IR_BUILTIN_OP, (IrValue *[]){l_w, zero}, 2,
                               &(IrAttrs){.text = sv_from_cstr("int_cttz_Word")}, &word_ty, 1)->results[0];
        IrValue *l_w2 = emit_word_bin(&cb, "and_Word", l_w,
                                      emit_word_bin(&cb, "sub_Word", l_w, emit_word_lit(&cb, 1), word_ty),
                                      word_ty);
        IrValue *bk = emit_word_bin(&cb, "or_Word",
                                    emit_word_bin(&cb, "shl_Word", l_wi, emit_word_lit(&cb, 6), word_ty),
                                    tz, word_ty);
        IrValue *kw0 = NULL, *kw1 = NULL, *klen = NULL;
        emit_load_str_pair_at(&cb, s_el, bk, &kw0, &kw1);
        irb_cond_br(&cb, emit_str_is_small_ascii6_no_cr(&cb, kw0, kw1, &klen), lp_ok, bb_slow);

        irb_at(&cb, lp_ok);
        IrValue *k_hash = NULL;
        emit_set_str_probe_preloaded(&cb, oiv0, oiv1, oiv2, oiv3, o_mask, o_bm, o_el,
                                     kw0, kw1, klen, lp_hit, lp_miss, bb_slow, &k_hash);

        if (mode == 1) {
            irb_at(&cb, lp_hit);
            emit_set_str_insert_unique_hash(&cb, k_hash, res_mask, res_bitmap, res_elems, kw0, kw1);
            irb_br(&cb, lp_after, (IrValue *[]){emit_word_bin(&cb, "add_Word", l_bc, emit_word_lit(&cb, 1), word_ty)}, 1);
            irb_at(&cb, lp_miss);
            irb_br(&cb, lp_after, &l_bc, 1);
        } else {
            irb_at(&cb, lp_hit);
            irb_br(&cb, lp_after, &l_bc, 1);
            irb_at(&cb, lp_miss);
            emit_set_str_insert_unique_hash(&cb, k_hash, res_mask, res_bitmap, res_elems, kw0, kw1);
            irb_br(&cb, lp_after, (IrValue *[]){emit_word_bin(&cb, "add_Word", l_bc, emit_word_lit(&cb, 1), word_ty)}, 1);
        }

        irb_at(&cb, lp_after);
        irb_cond_br(&cb, emit_word_bin(&cb, "cmp_ne_Word", l_w2, zero, i1_ty), lp_bmore, lp_bdone);
        irb_at(&cb, lp_bmore);
        irb_br(&cb, lp_bit, (IrValue *[]){l_w2, l_ac}, 2);
        irb_at(&cb, lp_bdone);
        irb_br(&cb, lp_next_w, &l_ac, 1);

        irb_at(&cb, lp_next_w);
        irb_br(&cb, lp_hdr, (IrValue *[]){emit_word_bin(&cb, "add_Word", l_wi, emit_word_lit(&cb, 1), word_ty), l_nc}, 2);

        irb_at(&cb, lp_done);
        out_cnt = l_c;
    }

    IrValue *rc_a = emit_dict_field_addr(&cb,
                                         irb_inst(&cb, IR_BUILTIN_OP, &res_p, 1,
                                                  &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")},
                                                  &raw_ty, 1)->results[0],
                                         SPEC_SET_COUNT_OFFSET, word_ty);
    (void)irb_inst(&cb, IR_STORE_OP, (IrValue *[]){out_cnt, rc_a}, 2,
                   &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
    irb_return(&cb, emit_word_lit(&cb, 1));

    ir_preds(fn);
    sink_shift_literals(fn);
    if (!ir_verify_func(m, fn)) { fn->refused = true; return NULL; }
    return fn;
}

static bool emit_read_str_arg_words(IrB *cb, IrValue *str_arg,
                                    IrValue **w0_out, IrValue **w1_out) {
    const Ty *word_ty = ty_builtin(cb->m->cx, "Word");
    if (str_arg->is_addr) {
        IrValue *rp = irb_inst(cb, IR_ADDRESS_TO_POINTER_OP, &str_arg, 1, NULL, NULL, 0)->results[0];
        IrValue *a0 = irb_inst(cb, IR_POINTER_TO_ADDRESS_OP, &rp, 1,
                               &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
        *w0_out = irb_inst(cb, IR_LOAD_OP, &a0, 1, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
        IrValue *rp1 = irb_inst(cb, IR_INDEX_RAW_POINTER_OP,
                                (IrValue *[]){rp, emit_word_lit(cb, 8)}, 2, NULL, NULL, 0)->results[0];
        IrValue *a1 = irb_inst(cb, IR_POINTER_TO_ADDRESS_OP, &rp1, 1,
                               &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
        *w1_out = irb_inst(cb, IR_LOAD_OP, &a1, 1, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
        return true;
    }
    IrValue *slot = irb_inst(cb, IR_ALLOC_STACK_OP, NULL, 0,
                             &(IrAttrs){.ty = str_arg->ty}, NULL, 0)->results[0];
    IrValue *sb = irb_inst(cb, IR_STORE_BORROW_OP, (IrValue *[]){str_arg, slot}, 2,
                           NULL, NULL, 0)->results[0];
    IrValue *rp = irb_inst(cb, IR_ADDRESS_TO_POINTER_OP, &sb, 1, NULL, NULL, 0)->results[0];
    IrValue *a0 = irb_inst(cb, IR_POINTER_TO_ADDRESS_OP, &rp, 1,
                           &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
    *w0_out = irb_inst(cb, IR_LOAD_OP, &a0, 1, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *rp1 = irb_inst(cb, IR_INDEX_RAW_POINTER_OP,
                            (IrValue *[]){rp, emit_word_lit(cb, 8)}, 2, NULL, NULL, 0)->results[0];
    IrValue *a1 = irb_inst(cb, IR_POINTER_TO_ADDRESS_OP, &rp1, 1,
                           &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
    *w1_out = irb_inst(cb, IR_LOAD_OP, &a1, 1, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    (void)irb_inst(cb, IR_END_BORROW_OP, &sb, 1, NULL, NULL, 0);
    (void)irb_inst(cb, IR_DEALLOC_STACK_OP, &slot, 1, NULL, NULL, 0);
    return true;
}

static bool try_specialize_set_str_contains(IrModule *m, IrFunc *f, IrInst *call, Arena *arena,
                                            IrInst **slow_call_out) {
    if (call->result_count != 1 || call->operand_count != 3) return false;
    const Substs *subs = call->at.subs;
    if (!subs || !subs->sig || subs->sig->param_count != 1) return false;
    const Ty *elem_ty = subs->types[0];
    if (!is_swift_string_16(m, elem_ty)) return false;

    IrValue *key_arg = call->operands[1];
    IrValue *self_set = call->operands[2];
    const Ty *set_el = NULL;
    if (!is_swift_set(self_set->ty, &set_el) || set_el != elem_ty) return false;
    if (!can_extract_array_raw_bits(m, self_set->ty)) return false;
    const IrFunc *cf = call->operands[0]->def->at.func;
    if (!cf || !cf->sig || cf->sig->param_count < 2) return false;
    bool consumes_self = false;
    if (!self_set->is_addr && self_set->own == IR_OWNED) {
        IrConv sc = cf->sig->params[cf->sig->param_count - 1u].conv;
        if (sc == IR_IN_OWNED) consumes_self = true;
        else if (sc != IR_IN_GUARANTEED) return false;
    }
    if (!key_arg->is_addr && key_arg->own == IR_OWNED) return false;
    const Ty *bool_ty = call->results[0]->ty;
    if (!is_swift_bool(bool_ty) || is_value_scope_pinned(m, f, call->results[0])) return false;

    IrFunc *hb_fn = get_or_make_hasher_exec_seed(m);
    if (!hb_fn) return false;
    IrFunc *helper = get_or_make_set_str_contains_helper(m, hb_fn);
    if (!helper) return false;
    IrValue *ex0 = NULL, *ex1 = NULL;
    if (!get_or_emit_exec_seed_in_entry(f, call, hb_fn, &ex0, &ex1)) return false;

    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    IrBlock *entry_bb = call->block;
    IrB cb = {.m = m, .f = f, .block = entry_bb, .loc = call->loc, .scope = call->scope};
    IrBlock *bb_slow = irb_block(&cb);
    IrBlock *bb_nat = irb_block(&cb);
    IrBlock *bb_join = irb_block(&cb);
    IrValue *join_res = irb_param(&cb, bb_join, bool_ty, false, IR_NONE);

    replace_value_and_scopes(f, arena, call->results[0], join_res);
    split_block_after(f, call, bb_join);

    irb_at(&cb, entry_bb);
    IrValue *bits = NULL;
    if (self_set->is_addr) {
        IrValue *raw_addr = emit_bridge_raw_addr(&cb, self_set);
        if (!raw_addr) { f->refused = true; return false; }
        bits = emit_load_bridge_bits_from_addr(&cb, raw_addr);
    } else {
        bits = emit_array_raw_bits(&cb, self_set);
    }
    if (!bits) { f->refused = true; return false; }
    IrValue *kw0 = NULL, *kw1 = NULL;
    if (!emit_read_str_arg_words(&cb, key_arg, &kw0, &kw1)) { f->refused = true; return false; }
    IrValue *fref = irb_func_ref(&cb, helper);
    IrValue *st = irb_inst(&cb, IR_APPLY_OP, (IrValue *[]){fref, bits, kw0, kw1, ex0, ex1}, 6,
                           NULL, NULL, 0)->results[0];
    irb_cond_br(&cb, emit_word_bin(&cb, "cmp_eq_Word", st, emit_word_lit(&cb, 0), i1_ty),
                bb_slow, bb_nat);

    irb_at(&cb, bb_nat);
    IrValue *hit_b = emit_word_bin(&cb, "cmp_eq_Word", st, emit_word_lit(&cb, 2), i1_ty);
    IrValue *res_bool = irb_inst(&cb, IR_STRUCT_OP, &hit_b, 1,
                                 &(IrAttrs){.ty = bool_ty}, NULL, 0)->results[0];
    if (consumes_self) irb_destroy(&cb, self_set);
    irb_br(&cb, bb_join, &res_bool, 1);

    irb_at(&cb, bb_slow);
    IrInst *sc = NULL;
    if (!clone_call_into_block(&cb, call, &sc)) { f->refused = true; return false; }
    if (slow_call_out) *slow_call_out = sc;
    irb_br(&cb, bb_join, &sc->results[0], 1);

    for (uint32_t n = 0; n < call->operand_count; n++) call->operands[n]->uses--;
    ir_preds(f);
    return true;
}

/* Rehash a unique native Set<String> (immortal small ASCII <= 6 bytes, no CR)
 * into freshly allocated empty `new_bits`, adopting `old_bits`'s seed and
 * inserting `(kw0, kw1)` (guaranteed absent). Returns 1 on success, 0 to fall back. */
static IrFunc *get_or_make_set_rehash_insert_str_helper(IrModule *m) {
    static const char *const sym = "__rapidc_set_rehash_insert_str";
    IrFunc *fn = ir_find_func(m, sym);
    if (fn) return fn->refused ? NULL : fn;

    const Ty *word_ty = ty_builtin(m->cx, "Word");
    const Ty *raw_ty = ty_builtin(m->cx, "RawPointer");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");

    IrSlotTy params[6] = {
        {.ty = word_ty, .conv = IR_IN_TRIVIAL},
        {.ty = word_ty, .conv = IR_IN_TRIVIAL},
        {.ty = word_ty, .conv = IR_IN_TRIVIAL},
        {.ty = word_ty, .conv = IR_IN_TRIVIAL},
        {.ty = word_ty, .conv = IR_IN_TRIVIAL},
        {.ty = word_ty, .conv = IR_IN_TRIVIAL},
    };
    IrSlotTy res = {.ty = word_ty, .conv = IR_OUT_TRIVIAL};
    IrSig s = {.rep = IR_REP_THIN, .params = params, .param_count = 6,
               .results = &res, .result_count = 1};
    const IrSig *sig = ir_sig(m->cx, &s);
    if (!sig) return NULL;
    fn = ir_func(m, sym, IR_PRIVATE, sig, NULL);
    if (!fn) return NULL;
    fn->stage = IR_CANONICAL;
    fn->is_declaration = false;

    IrB cb = {.m = m, .f = fn, .block = NULL};
    IrBlock *bb0 = irb_block(&cb);
    IrBlock *bb_slow = irb_block(&cb);
    IrBlock *bb_chk = irb_block(&cb);
    IrBlock *bb_go = irb_block(&cb);
    IrValue *new_bits = irb_param(&cb, bb0, word_ty, false, IR_NONE);
    IrValue *old_bits = irb_param(&cb, bb0, word_ty, false, IR_NONE);
    IrValue *kw0 = irb_param(&cb, bb0, word_ty, false, IR_NONE);
    IrValue *kw1 = irb_param(&cb, bb0, word_ty, false, IR_NONE);
    IrValue *ex0 = irb_param(&cb, bb0, word_ty, false, IR_NONE);
    IrValue *ex1 = irb_param(&cb, bb0, word_ty, false, IR_NONE);

    irb_at(&cb, bb0);
    IrValue *bad_any = emit_word_bin(&cb, "or_Int1",
                                     emit_dict_nonnative_check(&cb, new_bits),
                                     emit_dict_nonnative_check(&cb, old_bits), i1_ty);
    irb_cond_br(&cb, bad_any, bb_slow, bb_chk);

    irb_at(&cb, bb_slow);
    irb_return(&cb, emit_word_lit(&cb, 0));

    irb_at(&cb, bb_chk);
    IrValue *klen = NULL;
    IrValue *ok_new = emit_str_is_small_ascii6_no_cr(&cb, kw0, kw1, &klen);
    IrValue *am = emit_word_lit(&cb, SPEC_BRIDGE_ADDR_MASK);
    IrValue *new_p = emit_word_bin(&cb, "and_Word", new_bits, am, word_ty);
    IrValue *old_p = emit_word_bin(&cb, "and_Word", old_bits, am, word_ty);
    IrValue *old_cnt = emit_load_word_at(&cb, old_p, SPEC_SET_COUNT_OFFSET);
    IrValue *new_cap = emit_load_word_at(&cb, new_p, SPEC_SET_CAP_OFFSET);
    IrValue *new_cnt0 = emit_load_word_at(&cb, new_p, SPEC_SET_COUNT_OFFSET);
    IrValue *zero = emit_word_lit(&cb, 0);
    IrValue *one = emit_word_lit(&cb, 1);
    IrValue *need = emit_word_bin(&cb, "add_Word", old_cnt, one, word_ty);
    IrValue *no_ov = emit_word_bin(&cb, "cmp_ugt_Word", need, old_cnt, i1_ty);
    IrValue *ok_cap = emit_word_bin(&cb, "cmp_uge_Word", new_cap, need, i1_ty);
    IrValue *ok_empty = emit_word_bin(&cb, "cmp_eq_Word", new_cnt0, zero, i1_ty);
    IrValue *ok = emit_word_bin(&cb, "and_Int1", ok_new,
                                emit_word_bin(&cb, "and_Int1", ok_empty,
                                              emit_word_bin(&cb, "and_Int1", no_ov, ok_cap, i1_ty),
                                              i1_ty),
                                i1_ty);
    irb_cond_br(&cb, ok, bb_go, bb_slow);

    irb_at(&cb, bb_go);
    IrValue *seed = emit_load_word_at(&cb, old_p, SPEC_SET_SEED_OFFSET);
    IrValue *ns_aw = emit_word_bin(&cb, "add_Word", new_p,
                                   emit_word_lit(&cb, (uint64_t)SPEC_SET_SEED_OFFSET), word_ty);
    IrValue *ns_rp = irb_inst(&cb, IR_BUILTIN_OP, &ns_aw, 1,
                              &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")}, &raw_ty, 1)->results[0];
    IrValue *ns_pa = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &ns_rp, 1,
                              &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
    (void)irb_inst(&cb, IR_STORE_OP, (IrValue *[]){seed, ns_pa}, 2,
                   &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);

    IrValue *iv0 = NULL, *iv1 = NULL, *iv2 = NULL, *iv3 = NULL;
    emit_sip_init_state_xy(&cb, ex0, ex1, seed, &iv0, &iv1, &iv2, &iv3);
    IrValue *new_mask = emit_load_set_mask(&cb, new_p);
    IrValue *new_elems = emit_load_word_at(&cb, new_p, SPEC_SET_ELEMS_OFFSET);
    IrValue *new_bm = emit_word_bin(&cb, "add_Word", new_p,
                                    emit_word_lit(&cb, (uint64_t)SPEC_SET_BITMAP_OFFSET), word_ty);
    IrValue *old_nw = emit_load_set_nwords(&cb, old_p);
    IrValue *old_bm_mask = emit_load_set_bm_mask(&cb, old_p);
    IrValue *old_bm = emit_word_bin(&cb, "add_Word", old_p,
                                    emit_word_lit(&cb, (uint64_t)SPEC_SET_BITMAP_OFFSET), word_ty);
    IrValue *old_el = emit_load_word_at(&cb, old_p, SPEC_SET_ELEMS_OFFSET);

    IrBlock *hdr = irb_block(&cb);
    IrBlock *body = irb_block(&cb);
    IrBlock *take = irb_block(&cb);
    IrBlock *bit = irb_block(&cb);
    IrBlock *bit_ok = irb_block(&cb);
    IrBlock *bmore = irb_block(&cb);
    IrBlock *next_w = irb_block(&cb);
    IrBlock *done = irb_block(&cb);
    IrValue *wi = irb_param(&cb, hdr, word_ty, false, IR_NONE);
    IrValue *w = irb_param(&cb, bit, word_ty, false, IR_NONE);
    irb_br(&cb, hdr, &zero, 1);

    irb_at(&cb, hdr);
    irb_cond_br(&cb, emit_word_bin(&cb, "cmp_ult_Word", wi, old_nw, i1_ty), body, done);

    irb_at(&cb, body);
    IrValue *w_aw = emit_word_bin(&cb, "add_Word", old_bm,
                                  emit_word_bin(&cb, "shl_Word", wi, emit_word_lit(&cb, 3), word_ty), word_ty);
    IrValue *w_rp = irb_inst(&cb, IR_BUILTIN_OP, &w_aw, 1,
                             &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")}, &raw_ty, 1)->results[0];
    IrValue *w_pa = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &w_rp, 1,
                             &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
    IrValue *wv_raw = irb_inst(&cb, IR_LOAD_OP, &w_pa, 1, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *wv = emit_word_bin(&cb, "and_Word", wv_raw, old_bm_mask, word_ty);
    irb_cond_br(&cb, emit_word_bin(&cb, "cmp_ne_Word", wv, zero, i1_ty), take, next_w);

    irb_at(&cb, take);
    irb_br(&cb, bit, &wv, 1);

    irb_at(&cb, bit);
    IrValue *tz = irb_inst(&cb, IR_BUILTIN_OP, (IrValue *[]){w, zero}, 2,
                           &(IrAttrs){.text = sv_from_cstr("int_cttz_Word")}, &word_ty, 1)->results[0];
    IrValue *w2 = emit_word_bin(&cb, "and_Word", w,
                                emit_word_bin(&cb, "sub_Word", w, one, word_ty), word_ty);
    IrValue *bk = emit_word_bin(&cb, "or_Word",
                                emit_word_bin(&cb, "shl_Word", wi, emit_word_lit(&cb, 6), word_ty),
                                tz, word_ty);
    IrValue *sw0 = NULL, *sw1 = NULL;
    emit_load_str_pair_at(&cb, old_el, bk, &sw0, &sw1);
    IrValue *slen = NULL;
    IrValue *sok = emit_str_is_small_ascii6_no_cr(&cb, sw0, sw1, &slen);
    irb_cond_br(&cb, sok, bit_ok, bb_slow);

    irb_at(&cb, bit_ok);
    IrValue *hk = emit_sip_hash_small6(&cb, iv0, iv1, iv2, iv3, sw0, slen);
    emit_set_str_insert_unique_hash(&cb, hk, new_mask, new_bm, new_elems, sw0, sw1);
    irb_cond_br(&cb, emit_word_bin(&cb, "cmp_ne_Word", w2, zero, i1_ty), bmore, next_w);

    irb_at(&cb, bmore);
    irb_br(&cb, bit, &w2, 1);

    irb_at(&cb, next_w);
    irb_br(&cb, hdr, (IrValue *[]){emit_word_bin(&cb, "add_Word", wi, one, word_ty)}, 1);

    irb_at(&cb, done);
    IrValue *hnew = emit_sip_hash_small6(&cb, iv0, iv1, iv2, iv3, kw0, klen);
    emit_set_str_insert_unique_hash(&cb, hnew, new_mask, new_bm, new_elems, kw0, kw1);
    IrValue *nc_rp = irb_inst(&cb, IR_BUILTIN_OP, &new_p, 1,
                              &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")}, &raw_ty, 1)->results[0];
    IrValue *nc_a = emit_dict_field_addr(&cb, nc_rp, SPEC_SET_COUNT_OFFSET, word_ty);
    (void)irb_inst(&cb, IR_STORE_OP, (IrValue *[]){need, nc_a}, 2,
                   &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
    irb_return(&cb, one);

    ir_preds(fn);
    sink_shift_literals(fn);
    if (!ir_verify_func(m, fn)) { fn->refused = true; return NULL; }
    return fn;
}

static bool try_specialize_set_str_insert(IrModule *m, IrFunc *f, IrInst *call, Arena *arena,
                                          IrInst **slow_call_out) {
    bool is_mixed = (call->result_count == 1 && call->operand_count == 4);
    bool is_ind = (call->result_count == 0 && call->operand_count == 4);
    bool is_dir = (call->result_count == 1 && call->operand_count == 3);
    if (!is_mixed && !is_ind && !is_dir) return false;
    const Substs *subs = call->at.subs;
    if (!subs || !subs->sig || subs->sig->param_count != 1) return false;
    const Ty *elem_ty = subs->types[0];
    if (!is_swift_string_16(m, elem_ty)) return false;

    IrValue *out_arg = (is_mixed || is_ind) ? call->operands[1] : NULL;
    IrValue *key_arg = call->operands[(is_mixed || is_ind) ? 2 : 1];
    IrValue *self_addr = call->operands[(is_mixed || is_ind) ? 3 : 2];
    if (!is_mixed && !is_ind) return false; /* keep direct String tuple insert simple */
    const Ty *bool_ty = NULL;
    if (is_mixed) {
        bool_ty = call->results[0]->ty;
        if (!is_swift_bool(bool_ty) || !out_arg->is_addr || out_arg->ty != elem_ty) return false;
    } else {
        const Ty *tup_ty = out_arg->ty;
        if (!tup_ty || tup_ty->kind != TY_TUPLE || tup_ty->as.tuple.count != 2) return false;
        bool_ty = tup_ty->as.tuple.elems[0].type;
        if (!is_swift_bool(bool_ty) || tup_ty->as.tuple.elems[1].type != elem_ty) return false;
        if (!out_arg->is_addr) return false;
    }
    const Ty *set_el = NULL;
    if (!self_addr->is_addr || !is_swift_set(self_addr->ty, &set_el) || set_el != elem_ty)
        return false;
    if (!can_extract_array_raw_bits(m, self_addr->ty)) return false;
    if (is_mixed && is_value_scope_pinned(m, f, call->results[0])) return false;

    IrFunc *hb_fn = get_or_make_hasher_exec_seed(m);
    if (!hb_fn) return false;
    IrFunc *helper = get_or_make_set_str_insert_helper(m, hb_fn);
    if (!helper) return false;
    IrValue *ex0 = NULL, *ex1 = NULL;
    if (!get_or_emit_exec_seed_in_entry(f, call, hb_fn, &ex0, &ex1)) return false;

    const Ty *word_ty = ty_builtin(m->cx, "Word");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    IrBlock *entry_bb = call->block;
    IrB cb = {.m = m, .f = f, .block = entry_bb, .loc = call->loc, .scope = call->scope};
    IrBlock *bb_slow = irb_block(&cb);
    IrBlock *bb_fast = irb_block(&cb);
    IrBlock *bb_join = irb_block(&cb);
    IrValue *join_res = is_mixed ? irb_param(&cb, bb_join, bool_ty, false, IR_NONE) : NULL;
    if (join_res) replace_value_and_scopes(f, arena, call->results[0], join_res);
    split_block_after(f, call, bb_join);

    irb_at(&cb, entry_bb);
    IrValue *raw_addr = emit_bridge_raw_addr(&cb, self_addr);
    if (!raw_addr) { f->refused = true; return false; }
    IrValue *raw_rp = irb_inst(&cb, IR_ADDRESS_TO_POINTER_OP, &raw_addr, 1, NULL, NULL, 0)->results[0];
    IrValue *kw0 = NULL, *kw1 = NULL;
    if (!emit_read_str_arg_words(&cb, key_arg, &kw0, &kw1)) { f->refused = true; return false; }
    IrValue *fref = irb_func_ref(&cb, helper);
    IrValue *st = irb_inst(&cb, IR_APPLY_OP, (IrValue *[]){fref, raw_rp, kw0, kw1, ex0, ex1}, 6,
                           NULL, NULL, 0)->results[0];
    IrBlock *bb_chk_grow = irb_block(&cb);
    irb_cond_br(&cb, emit_word_bin(&cb, "cmp_eq_Word", st, emit_word_lit(&cb, 0), i1_ty),
                bb_slow, bb_chk_grow);

    /* Fast resize when st == 3 (native, unique, small ASCII key absent, count >= cap). */
    const Dcl *int_decl = dcl_known(m->cx, DCL_K_INT);
    const Ty *int_ty = int_decl ? ty_nominal(m->cx, int_decl, NULL, 0) : NULL;
    const Ty *i64_ty = NULL;
    if (int_decl && int_ty) {
        DclList ifields;
        if (dcl_fields(m->cx, int_decl, &ifields) && ifields.count == 1) {
            const Ty *ft = ty_of_member(m->cx, int_ty, ifields.items[0], NULL);
            if (ft && ft->kind == TY_BUILTIN && sv_eq_cstr(ft->as.builtin, "Int64"))
                i64_ty = ft;
        }
    }
    IrFunc *init_fn = (i64_ty && subs->sig->conf_count == 1)
        ? get_or_make_set_init_min_cap(m, self_addr->ty, int_ty, subs->sig)
        : NULL;
    IrFunc *rehash_fn = init_fn ? get_or_make_set_rehash_insert_str_helper(m) : NULL;

    irb_at(&cb, bb_chk_grow);
    IrValue *is_grow = emit_word_bin(&cb, "cmp_eq_Word", st, emit_word_lit(&cb, 3), i1_ty);
    if (rehash_fn) {
        IrBlock *bb_grow = irb_block(&cb);
        IrBlock *bb_grow_cap = irb_block(&cb);
        IrBlock *bb_gsmall = irb_block(&cb);
        IrBlock *bb_gbig = irb_block(&cb);
        IrBlock *bb_grow_go = irb_block(&cb);
        IrBlock *bb_grow_ok = irb_block(&cb);
        IrBlock *bb_grow_fail = irb_block(&cb);
        irb_cond_br(&cb, is_grow, bb_grow, bb_fast);

        irb_at(&cb, bb_grow);
        IrValue *old_bits = emit_load_bridge_bits_from_addr(&cb, raw_addr);
        IrValue *old_p = emit_word_bin(&cb, "and_Word", old_bits,
                                       emit_word_lit(&cb, SPEC_BRIDGE_ADDR_MASK), word_ty);
        IrValue *old_cnt = emit_load_word_at(&cb, old_p, SPEC_SET_COUNT_OFFSET);
        IrValue *too_big = emit_word_bin(&cb, "cmp_uge_Word", old_cnt,
                                         emit_word_lit(&cb, UINT64_C(0x10000000)), i1_ty);
        irb_cond_br(&cb, too_big, bb_slow, bb_grow_cap);

        irb_at(&cb, bb_grow_cap);
        IrValue *min_cap = irb_param(&cb, bb_grow_go, word_ty, false, IR_NONE);
        irb_cond_br(&cb, emit_word_bin(&cb, "cmp_ult_Word", old_cnt, emit_word_lit(&cb, 4), i1_ty),
                    bb_gsmall, bb_gbig);
        irb_at(&cb, bb_gsmall);
        irb_br(&cb, bb_grow_go, (IrValue *[]){emit_word_lit(&cb, 8)}, 1);
        irb_at(&cb, bb_gbig);
        irb_br(&cb, bb_grow_go, (IrValue *[]){emit_word_bin(&cb, "shl_Word", old_cnt, emit_word_lit(&cb, 1), word_ty)}, 1);

        irb_at(&cb, bb_grow_go);
        IrValue *mc64 = irb_inst(&cb, IR_BUILTIN_OP, &min_cap, 1,
                                 &(IrAttrs){.text = sv_from_cstr("zextOrBitCast_Word_Int64")},
                                 &i64_ty, 1)->results[0];
        IrValue *mc_i = irb_inst(&cb, IR_STRUCT_OP, &mc64, 1, &(IrAttrs){.ty = int_ty}, NULL, 0)->results[0];
        IrValue *new_set = emit_set_init(&cb, init_fn, subs, self_addr->ty, mc_i);
        IrValue *new_bits = emit_array_raw_bits(&cb, new_set);
        if (!new_bits) { f->refused = true; return false; }
        IrValue *rref = irb_func_ref(&cb, rehash_fn);
        IrValue *rok = irb_inst(&cb, IR_APPLY_OP, (IrValue *[]){rref, new_bits, old_bits, kw0, kw1, ex0, ex1}, 7,
                                NULL, NULL, 0)->results[0];
        irb_cond_br(&cb, emit_word_bin(&cb, "cmp_ne_Word", rok, emit_word_lit(&cb, 0), i1_ty),
                    bb_grow_ok, bb_grow_fail);

        irb_at(&cb, bb_grow_fail);
        irb_destroy(&cb, new_set);
        irb_br(&cb, bb_slow, NULL, 0);

        irb_at(&cb, bb_grow_ok);
        IrValue *old_set = irb_inst(&cb, IR_LOAD_OP, &self_addr, 1,
                                    &(IrAttrs){.flags = IR_F_TAKE}, NULL, 0)->results[0];
        (void)irb_inst(&cb, IR_STORE_OP, (IrValue *[]){new_set, self_addr}, 2,
                       &(IrAttrs){.flags = IR_F_INIT}, NULL, 0);
        irb_destroy(&cb, old_set);
        IrValue *true_i1 = irb_inst(&cb, IR_INTEGER_LITERAL_OP, NULL, 0,
                                    &(IrAttrs){.ty = i1_ty, .text = sv_from_cstr("1")}, NULL, 0)->results[0];
        IrValue *t_bool = irb_inst(&cb, IR_STRUCT_OP, &true_i1, 1,
                                   &(IrAttrs){.ty = bool_ty}, NULL, 0)->results[0];
        IrValue *dst_a = is_mixed
            ? out_arg
            : irb_inst(&cb, IR_TUPLE_ELEMENT_ADDR_OP, &out_arg, 1, &(IrAttrs){.index = 1}, NULL, 0)->results[0];
        IrValue *gdrp = irb_inst(&cb, IR_ADDRESS_TO_POINTER_OP, &dst_a, 1, NULL, NULL, 0)->results[0];
        IrValue *gda0 = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &gdrp, 1,
                                 &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
        (void)irb_inst(&cb, IR_STORE_OP, (IrValue *[]){kw0, gda0}, 2,
                       &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
        IrValue *gdrp1 = irb_inst(&cb, IR_INDEX_RAW_POINTER_OP,
                                  (IrValue *[]){gdrp, emit_word_lit(&cb, 8)}, 2, NULL, NULL, 0)->results[0];
        IrValue *gda1 = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &gdrp1, 1,
                                 &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
        (void)irb_inst(&cb, IR_STORE_OP, (IrValue *[]){kw1, gda1}, 2,
                       &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
        if (is_mixed) {
            irb_br(&cb, bb_join, &t_bool, 1);
        } else {
            IrValue *e0 = irb_inst(&cb, IR_TUPLE_ELEMENT_ADDR_OP, &out_arg, 1,
                                   &(IrAttrs){.index = 0}, NULL, 0)->results[0];
            (void)irb_inst(&cb, IR_STORE_OP, (IrValue *[]){t_bool, e0}, 2,
                           &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
            irb_br(&cb, bb_join, NULL, 0);
        }
    } else {
        irb_cond_br(&cb, is_grow, bb_slow, bb_fast);
    }

    irb_at(&cb, bb_fast);
    IrValue *ins_b = emit_word_bin(&cb, "cmp_eq_Word", st, emit_word_lit(&cb, 2), i1_ty);
    IrValue *ins_bool = irb_inst(&cb, IR_STRUCT_OP, &ins_b, 1,
                                 &(IrAttrs){.ty = bool_ty}, NULL, 0)->results[0];
    /* key is verified small immortal ASCII, so writing raw words needs no retain/release. */
    IrValue *dst_addr = is_mixed
        ? out_arg
        : irb_inst(&cb, IR_TUPLE_ELEMENT_ADDR_OP, &out_arg, 1, &(IrAttrs){.index = 1}, NULL, 0)->results[0];
    IrValue *drp = irb_inst(&cb, IR_ADDRESS_TO_POINTER_OP, &dst_addr, 1, NULL, NULL, 0)->results[0];
    IrValue *da0 = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &drp, 1,
                            &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
    (void)irb_inst(&cb, IR_STORE_OP, (IrValue *[]){kw0, da0}, 2,
                   &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
    IrValue *drp1 = irb_inst(&cb, IR_INDEX_RAW_POINTER_OP,
                             (IrValue *[]){drp, emit_word_lit(&cb, 8)}, 2, NULL, NULL, 0)->results[0];
    IrValue *da1 = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &drp1, 1,
                            &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
    (void)irb_inst(&cb, IR_STORE_OP, (IrValue *[]){kw1, da1}, 2,
                   &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
    if (is_mixed) {
        irb_br(&cb, bb_join, &ins_bool, 1);
    } else {
        IrValue *e0 = irb_inst(&cb, IR_TUPLE_ELEMENT_ADDR_OP, &out_arg, 1,
                               &(IrAttrs){.index = 0}, NULL, 0)->results[0];
        (void)irb_inst(&cb, IR_STORE_OP, (IrValue *[]){ins_bool, e0}, 2,
                       &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
        irb_br(&cb, bb_join, NULL, 0);
    }

    irb_at(&cb, bb_slow);
    IrInst *sc = NULL;
    if (!clone_call_into_block(&cb, call, &sc)) { f->refused = true; return false; }
    if (slow_call_out) *slow_call_out = sc;
    if (join_res) irb_br(&cb, bb_join, &sc->results[0], 1);
    else irb_br(&cb, bb_join, NULL, 0);

    for (uint32_t n = 0; n < call->operand_count; n++) call->operands[n]->uses--;
    ir_preds(f);
    return true;
}

static bool try_specialize_set_str_alg(IrModule *m, IrFunc *f, IrInst *call, Arena *arena,
                                       IrInst **slow_call_out, int mode) {
    if (call->result_count != 1 || call->operand_count != 3) return false;
    const Substs *subs = call->at.subs;
    if (!subs || !subs->sig) return false;
    if (mode == 0) {
        if (subs->sig->param_count != 2 || subs->sig->conf_count < 1) return false;
    } else {
        if (subs->sig->param_count != 1 || subs->sig->conf_count != 1) return false;
    }
    const Ty *elem_ty = subs->types[0];
    if (!is_swift_string_16(m, elem_ty)) return false;

    IrValue *other_arg = call->operands[1];
    IrValue *self_set = call->operands[2];
    const Ty *set_ty = self_set->ty;
    const Ty *set_el = NULL;
    if (!is_swift_set(set_ty, &set_el) || set_el != elem_ty) return false;
    if (mode == 0) {
        if (subs->types[1] != set_ty || !other_arg->is_addr || other_arg->ty != set_ty) return false;
    } else {
        if (other_arg->is_addr || other_arg->ty != set_ty) return false;
    }
    if (self_set->is_addr || call->results[0]->ty != set_ty) return false;
    if (is_value_scope_pinned(m, f, call->results[0])) return false;
    if (!can_extract_array_raw_bits(m, set_ty)) return false;

    const IrFunc *cf = call->operands[0]->def->at.func;
    if (!cf || !cf->sig || cf->sig->param_count != 2) return false;
    IrConv other_conv = cf->sig->params[0].conv;
    IrConv self_conv = cf->sig->params[1].conv;
    bool consumes_other = (other_conv == IR_INDIRECT_IN || other_conv == IR_IN_OWNED);
    bool consumes_self = (self_conv == IR_IN_OWNED);
    if (mode == 0 && other_conv != IR_INDIRECT_IN && other_conv != IR_INDIRECT_IN_GUARANTEED)
        return false;
    if (mode != 0 && other_conv != IR_IN_GUARANTEED && other_conv != IR_IN_OWNED)
        return false;
    if (self_conv != IR_IN_OWNED && self_conv != IR_IN_GUARANTEED) return false;

    const Dcl *int_decl = dcl_known(m->cx, DCL_K_INT);
    if (!int_decl) return false;
    const Ty *int_ty = ty_nominal(m->cx, int_decl, NULL, 0);
    DclList ifields;
    if (!dcl_fields(m->cx, int_decl, &ifields) || ifields.count != 1) return false;
    const Ty *i64_ty = ty_of_member(m->cx, int_ty, ifields.items[0], NULL);
    if (!i64_ty || i64_ty->kind != TY_BUILTIN || !sv_eq_cstr(i64_ty->as.builtin, "Int64"))
        return false;

    const Substs *init_subs = mode ? subs : set_element_substs(m, set_ty, subs);
    if (!init_subs) return false;
    IrFunc *init_fn = get_or_make_set_init_min_cap(m, set_ty, int_ty, init_subs->sig);
    IrFunc *hb_fn = get_or_make_hasher_exec_seed(m);
    if (!init_fn || !hb_fn) return false;
    IrFunc *helper = get_or_make_set_str_alg_helper(m, hb_fn, mode);
    if (!helper) return false;

    const Ty *word_ty = ty_builtin(m->cx, "Word");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    IrBlock *entry_bb = call->block;
    IrB cb = {.m = m, .f = f, .block = entry_bb, .loc = call->loc, .scope = call->scope};
    IrBlock *bb_slow = irb_block(&cb);
    IrBlock *bb_alloc = irb_block(&cb);
    IrBlock *bb_fast = irb_block(&cb);
    IrBlock *bb_join = irb_block(&cb);
    IrValue *join_res = irb_param(&cb, bb_join, set_ty, false, IR_OWNED);
    replace_value_and_scopes(f, arena, call->results[0], join_res);
    split_block_after(f, call, bb_join);

    irb_at(&cb, entry_bb);
    IrValue *a_bits = emit_array_raw_bits(&cb, self_set);
    IrValue *b_bits = NULL;
    if (other_arg->is_addr) {
        IrValue *b_ra = emit_bridge_raw_addr(&cb, other_arg);
        if (!b_ra) { f->refused = true; return false; }
        b_bits = emit_load_bridge_bits_from_addr(&cb, b_ra);
    } else {
        b_bits = emit_array_raw_bits(&cb, other_arg);
    }
    if (!a_bits || !b_bits) { f->refused = true; return false; }
    IrValue *bad_ab = emit_word_bin(&cb, "or_Int1",
                                    emit_dict_nonnative_check(&cb, a_bits),
                                    emit_dict_nonnative_check(&cb, b_bits), i1_ty);
    irb_cond_br(&cb, bad_ab, bb_slow, bb_alloc);

    irb_at(&cb, bb_alloc);
    IrValue *am = emit_word_lit(&cb, SPEC_BRIDGE_ADDR_MASK);
    IrValue *a_p = emit_word_bin(&cb, "and_Word", a_bits, am, word_ty);
    IrValue *b_p = emit_word_bin(&cb, "and_Word", b_bits, am, word_ty);
    IrValue *a_cnt = emit_load_word_at(&cb, a_p, SPEC_SET_COUNT_OFFSET);
    IrValue *b_cnt = emit_load_word_at(&cb, b_p, SPEC_SET_COUNT_OFFSET);
    /* Fast path: returning self without allocation when the result is identical to self. */
    IrValue *z_w = emit_word_lit(&cb, 0);
    IrValue *ret_self_cond = NULL;
    if (mode == 2) {
        IrValue *a_z = emit_word_bin(&cb, "cmp_eq_Word", a_cnt, z_w, i1_ty);
        IrValue *b_z = emit_word_bin(&cb, "cmp_eq_Word", b_cnt, z_w, i1_ty);
        ret_self_cond = emit_word_bin(&cb, "or_Int1", a_z, b_z, i1_ty);
    } else if (mode == 1) {
        ret_self_cond = emit_word_bin(&cb, "cmp_eq_Word", a_cnt, z_w, i1_ty);
    } else {
        ret_self_cond = emit_word_bin(&cb, "cmp_eq_Word", b_cnt, z_w, i1_ty);
    }
    IrBlock *bb_ret_self = irb_block(&cb);
    IrBlock *bb_do_alloc = irb_block(&cb);
    irb_cond_br(&cb, ret_self_cond, bb_ret_self, bb_do_alloc);

    irb_at(&cb, bb_ret_self);
    IrValue *self_out = consumes_self
        ? self_set
        : irb_inst(&cb, IR_COPY_VALUE_OP, &self_set, 1, NULL, NULL, 0)->results[0];
    if (consumes_other) {
        if (other_arg->is_addr)
            (void)irb_inst(&cb, IR_DESTROY_ADDR_OP, &other_arg, 1, NULL, NULL, 0);
        else
            irb_destroy(&cb, other_arg);
    }
    irb_br(&cb, bb_join, &self_out, 1);

    irb_at(&cb, bb_do_alloc);
    IrValue *cap_w = NULL;
    if (mode == 0) {
        cap_w = emit_word_bin(&cb, "add_Word", a_cnt, b_cnt, word_ty);
    } else if (mode == 1) {
        IrBlock *m_a = irb_block(&cb);
        IrBlock *m_b = irb_block(&cb);
        IrBlock *m_j = irb_block(&cb);
        cap_w = irb_param(&cb, m_j, word_ty, false, IR_NONE);
        irb_cond_br(&cb, emit_word_bin(&cb, "cmp_ule_Word", a_cnt, b_cnt, i1_ty), m_a, m_b);
        irb_at(&cb, m_a); irb_br(&cb, m_j, &a_cnt, 1);
        irb_at(&cb, m_b); irb_br(&cb, m_j, &b_cnt, 1);
        irb_at(&cb, m_j);
    } else {
        cap_w = a_cnt;
    }
    IrValue *cap64 = irb_inst(&cb, IR_BUILTIN_OP, &cap_w, 1,
                              &(IrAttrs){.text = sv_from_cstr("zextOrBitCast_Word_Int64")},
                              &i64_ty, 1)->results[0];
    IrValue *cap_i = irb_inst(&cb, IR_STRUCT_OP, &cap64, 1, &(IrAttrs){.ty = int_ty}, NULL, 0)->results[0];
    IrValue *new_set = emit_set_init(&cb, init_fn, init_subs, set_ty, cap_i);
    IrValue *res_bits = emit_array_raw_bits(&cb, new_set);
    if (!res_bits) { f->refused = true; return false; }
    IrValue *href = irb_func_ref(&cb, helper);
    IrValue *st = irb_inst(&cb, IR_APPLY_OP, (IrValue *[]){href, res_bits, a_bits, b_bits}, 4,
                           NULL, NULL, 0)->results[0];
    IrBlock *bb_fail = irb_block(&cb);
    irb_cond_br(&cb, emit_word_bin(&cb, "cmp_ne_Word", st, emit_word_lit(&cb, 0), i1_ty),
                bb_fast, bb_fail);

    irb_at(&cb, bb_fast);
    if (consumes_self) irb_destroy(&cb, self_set);
    if (consumes_other) {
        if (other_arg->is_addr)
            (void)irb_inst(&cb, IR_DESTROY_ADDR_OP, &other_arg, 1, NULL, NULL, 0);
        else
            irb_destroy(&cb, other_arg);
    }
    irb_br(&cb, bb_join, &new_set, 1);

    irb_at(&cb, bb_fail);
    irb_destroy(&cb, new_set);
    irb_br(&cb, bb_slow, NULL, 0);

    irb_at(&cb, bb_slow);
    IrInst *sc = NULL;
    if (!clone_call_into_block(&cb, call, &sc)) { f->refused = true; return false; }
    if (slow_call_out) *slow_call_out = sc;
    irb_br(&cb, bb_join, &sc->results[0], 1);

    for (uint32_t n = 0; n < call->operand_count; n++) call->operands[n]->uses--;
    ir_preds(f);
    return true;
}

static bool try_specialize_set_op(IrModule *m, IrFunc *f, IrInst *call, Arena *arena,
                                  IrInst **slow_call_out) {
    if (!call || call->op != IR_APPLY_OP) return false;
    const IrValue *cv = call->operands[0];
    if (!cv || !cv->def || cv->def->op != IR_FUNCTION_REF_OP || !cv->def->at.func ||
        !cv->def->at.func->symbol)
        return false;
    const char *sym = cv->def->at.func->symbol;
    if (strcmp(sym, "$sShyShyxGqd__nc7ElementQyd__RszSTRd__lufC") == 0)
        return try_specialize_set_array(m, f, call, arena, slow_call_out, false);
    if (strcmp(sym, "$sSh9formUnionyyqd__n7ElementQyd__RszSTRd__lF") == 0)
        return try_specialize_set_array(m, f, call, arena, slow_call_out, true);
    if (strcmp(sym, k_sym_set_count) == 0)
        return try_specialize_set_count(m, f, call, arena, slow_call_out);
    if (strcmp(sym, k_sym_set_contains) == 0)
        return try_specialize_set_contains(m, f, call, arena, slow_call_out) ||
               try_specialize_set_str_contains(m, f, call, arena, slow_call_out);
    if (strcmp(sym, k_sym_set_insert) == 0)
        return try_specialize_set_insert(m, f, call, arena, slow_call_out) ||
               try_specialize_set_str_insert(m, f, call, arena, slow_call_out);
    if (strcmp(sym, k_sym_set_union) == 0)
        return try_specialize_set_alg(m, f, call, arena, slow_call_out, 0) ||
               try_specialize_set_str_alg(m, f, call, arena, slow_call_out, 0);
    if (strcmp(sym, k_sym_set_intersection) == 0)
        return try_specialize_set_alg(m, f, call, arena, slow_call_out, 1) ||
               try_specialize_set_str_alg(m, f, call, arena, slow_call_out, 1);
    if (strcmp(sym, k_sym_set_subtracting) == 0)
        return try_specialize_set_alg(m, f, call, arena, slow_call_out, 2) ||
               try_specialize_set_str_alg(m, f, call, arena, slow_call_out, 2);
    return false;
}

/* ---- Part F: Linear-accumulator loop closed-form reduction ---- */

static bool is_bi_named(const IrInst *i, const char *prefix, const Ty *ty) {
    if (!i || i->op != IR_BUILTIN_OP || !i->result_count) return false;
    if (i->results[0]->ty != ty) return false;
    const char *suf = sv_eq_cstr(ty->as.builtin, "Word") ? "Word" : "Int64";
    char buf[48];
    snprintf(buf, sizeof buf, "%s_%s", prefix, suf);
    return sv_eq_cstr(i->at.text, buf);
}

static bool is_cmp_named(const IrInst *i, const char *prefix, const Ty *ty) {
    if (!i || i->op != IR_BUILTIN_OP || !i->result_count) return false;
    if (!i->results[0]->ty || i->results[0]->ty->kind != TY_BUILTIN ||
        !sv_eq_cstr(i->results[0]->ty->as.builtin, "Int1"))
        return false;
    const char *suf = sv_eq_cstr(ty->as.builtin, "Word") ? "Word" : "Int64";
    char buf[48];
    snprintf(buf, sizeof buf, "%s_%s", prefix, suf);
    return sv_eq_cstr(i->at.text, buf);
}

static bool is_int_lit_val(const IrValue *v, uint64_t *out) {
    if (!v || !v->def || v->def->op != IR_INTEGER_LITERAL_OP || !v->def->at.text.len)
        return false;
    uint64_t acc = 0;
    const char *p = v->def->at.text.ptr;
    uint32_t len = v->def->at.text.len;
    bool neg = false;
    uint32_t i = 0;
    if (p[0] == '-') { neg = true; i = 1; }
    if (i >= len) return false;
    for (; i < len; i++) {
        if (p[i] < '0' || p[i] > '9') return false;
        acc = acc * 10u + (uint64_t)(p[i] - '0');
    }
    if (out) *out = neg ? (uint64_t)(0u - acc) : acc;
    return true;
}

static IrValue *emit_int_bin_ty(IrB *cb, const char *prefix, IrValue *a, IrValue *b, const Ty *ty) {
    const char *suf = sv_eq_cstr(ty->as.builtin, "Word") ? "Word" : "Int64";
    char buf[48];
    snprintf(buf, sizeof buf, "%s_%s", prefix, suf);
    IrValue *ops[2] = {a, b};
    return irb_inst(cb, IR_BUILTIN_OP, ops, 2,
                    &(IrAttrs){.text = arena_copy_sv(cb->m->cx->arena, sv_from_cstr(buf))},
                    &ty, 1)->results[0];
}

static IrValue *emit_int_lit_ty(IrB *cb, const Ty *ty, uint64_t val) {
    char buf[32];
    int len = snprintf(buf, sizeof buf, "%llu", (unsigned long long)val);
    StrView text = arena_copy_sv(cb->m->cx->arena, sv_make(buf, (uint32_t)len));
    return irb_inst(cb, IR_INTEGER_LITERAL_OP, NULL, 0,
                    &(IrAttrs){.ty = ty, .text = text}, NULL, 0)->results[0];
}

static bool is_val_outside_loop_d(const IrValue *v, const IrBlock *hdr, const IrBlock *body, int depth) {
    if (!v || depth > 8) return false;
    if (v->def) {
        if (v->def->block != hdr && v->def->block != body) return true;
        if (v->def->op == IR_STRUCT_EXTRACT_OP && v->def->operand_count == 1) {
            return is_val_outside_loop_d(v->def->operands[0], hdr, body, depth + 1);
        }
        return false;
    }
    return v->block != hdr && v->block != body;
}

static bool is_val_outside_loop(const IrValue *v, const IrBlock *hdr, const IrBlock *body) {
    return is_val_outside_loop_d(v, hdr, body, 0);
}

static IrValue *clone_extract_to_pre(IrB *cb, IrValue *v, const IrBlock *hdr, const IrBlock *body) {
    if (!v || !v->def) return v;
    if (v->def->block != hdr && v->def->block != body) return v;
    if (v->def->op == IR_STRUCT_EXTRACT_OP && v->def->operand_count == 1) {
        IrValue *base = clone_extract_to_pre(cb, v->def->operands[0], hdr, body);
        return irb_inst(cb, IR_STRUCT_EXTRACT_OP, &base, 1, &v->def->at, NULL, 0)->results[0];
    }
    return v;
}

static const IrValue *peel_scalar_wrappers(const IrValue *v) {
    for (int d = 0; d < 8 && v && v->def; d++) {
        const IrInst *i = v->def;
        if ((i->op == IR_STRUCT_OP || i->op == IR_STRUCT_EXTRACT_OP ||
             i->op == IR_COPY_VALUE_OP || i->op == IR_MOVE_VALUE_OP ||
             i->op == IR_UNCHECKED_OWNERSHIP_OP) &&
            i->operand_count == 1) {
            if ((i->op == IR_STRUCT_OP && is_swift_nominal(v->ty, "Int")) ||
                (i->op == IR_STRUCT_EXTRACT_OP && is_swift_nominal(i->operands[0]->ty, "Int")) ||
                (i->op != IR_STRUCT_OP && i->op != IR_STRUCT_EXTRACT_OP)) {
                v = i->operands[0];
                continue;
            }
        }
        break;
    }
    return v;
}

static bool get_int_struct_field(IrModule *m, const Ty *t, const Dcl **field_out, const Ty **inner_out) {
    if (is_word_builtin(t)) {
        if (field_out) *field_out = NULL;
        if (inner_out) *inner_out = t;
        return true;
    }
    if (!is_swift_nominal(t, "Int")) return false;
    const Dcl *d = ty_decl(t);
    DclList fields;
    if (!d || !dcl_fields(m->cx, d, &fields) || fields.count != 1) return false;
    const Ty *ft = ty_of_member(m->cx, t, fields.items[0], NULL);
    if (!is_word_builtin(ft)) return false;
    if (field_out) *field_out = fields.items[0];
    if (inner_out) *inner_out = ft;
    return true;
}

/* Matches `v` as `A * idx + B` (mod 2^64) with A, B strictly loop-invariant. */
static bool match_affine_term(const IrValue *v, const IrValue *idx, const Ty *ty,
                              const IrBlock *hdr, const IrBlock *body,
                              IrValue **a_out, bool *a_is_one,
                              IrValue **b_out) {
    v = peel_scalar_wrappers(v);
    if (v == idx) {
        *a_out = NULL; *a_is_one = true; *b_out = NULL;
        return true;
    }
    if (is_val_outside_loop(v, hdr, body)) {
        *a_out = NULL; *a_is_one = false; *b_out = (IrValue *)v;
        return true;
    }
    if (!v || !v->def) return false;
    const IrInst *d = v->def;
    if (is_bi_named(d, "mul", ty) && d->operand_count == 2) {
        const IrValue *o0 = peel_scalar_wrappers(d->operands[0]);
        const IrValue *o1 = peel_scalar_wrappers(d->operands[1]);
        if (o0 == idx && is_val_outside_loop(o1, hdr, body)) {
            *a_out = (IrValue *)o1; *a_is_one = false; *b_out = NULL;
            return true;
        }
        if (o1 == idx && is_val_outside_loop(o0, hdr, body)) {
            *a_out = (IrValue *)o0; *a_is_one = false; *b_out = NULL;
            return true;
        }
    }
    if (is_bi_named(d, "add", ty) && d->operand_count == 2) {
        const IrValue *l = peel_scalar_wrappers(d->operands[0]);
        const IrValue *r = peel_scalar_wrappers(d->operands[1]);
        if (is_val_outside_loop(r, hdr, body) &&
            match_affine_term(l, idx, ty, hdr, body, a_out, a_is_one, b_out) && !*b_out) {
            *b_out = (IrValue *)r;
            return true;
        }
        if (is_val_outside_loop(l, hdr, body) &&
            match_affine_term(r, idx, ty, hdr, body, a_out, a_is_one, b_out) && !*b_out) {
            *b_out = (IrValue *)l;
            return true;
        }
    }
    return false;
}

static bool is_pure_loop_inst(const IrInst *ci) {
    switch (ci->op) {
    case IR_INTEGER_LITERAL_OP:
    case IR_BUILTIN_OP:
    case IR_STRUCT_OP:
    case IR_STRUCT_EXTRACT_OP:
    case IR_COPY_VALUE_OP:
    case IR_MOVE_VALUE_OP:
    case IR_UNCHECKED_OWNERSHIP_OP:
    case IR_BR_OP:
    case IR_COND_BR_OP:
        return true;
    default:
        return false;
    }
}

/* Also folds the canonical alloc_stack-based 2-block counting loop produced
 * for Swift `var acc = init; var i = 0; while i < n { acc = acc &+ A*i + B; i &+= 1 }`. */
static bool try_fold_stack_linear_acc_loop(IrModule *m, IrFunc *f) {
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *hdr = f->blocks.items[b];
        if (!hdr || hdr->params.count != 0 || hdr->preds.count != 2) continue;
        if (!hdr->last || hdr->last->op != IR_COND_BR_OP || hdr->last->at.succ_count != 2) continue;

        IrBlock *t_bb = hdr->last->at.succs[0].block;
        IrBlock *f_bb = hdr->last->at.succs[1].block;
        if (t_bb == hdr || f_bb == hdr || t_bb == f_bb) continue;

        IrBlock *body = NULL, *exit_bb = NULL, *pre = NULL;
        bool body_on_true = false;
        if (t_bb->last && t_bb->last->op == IR_BR_OP && t_bb->last->at.succ_count == 1 &&
            t_bb->last->at.succs[0].block == hdr && t_bb->preds.count == 1 &&
            t_bb->params.count == 0 && t_bb->last->operand_count == 0) {
            body = t_bb; exit_bb = f_bb; body_on_true = true;
        } else if (f_bb->last && f_bb->last->op == IR_BR_OP && f_bb->last->at.succ_count == 1 &&
                   f_bb->last->at.succs[0].block == hdr && f_bb->preds.count == 1 &&
                   f_bb->params.count == 0 && f_bb->last->operand_count == 0) {
            body = f_bb; exit_bb = t_bb; body_on_true = false;
        } else {
            continue;
        }
        if (hdr->preds.items[0] == body) pre = hdr->preds.items[1];
        else if (hdr->preds.items[1] == body) pre = hdr->preds.items[0];
        else continue;
        if (!pre || !pre->last || pre->last->op != IR_BR_OP || pre->last->at.succ_count != 1 ||
            pre->last->at.succs[0].block != hdr || pre->last->operand_count != 0) continue;
        if (exit_bb->preds.count != 1 || exit_bb->params.count != 0) continue;

        /* Identify the single local alloc_stack i_slot read in hdr and updated in body. */
        const IrInst *cmp = hdr->last->operands[0]->def;
        if (!cmp || !cmp->result_count || cmp->operand_count != 2) continue;
        const IrValue *c0 = peel_scalar_wrappers(cmp->operands[0]);
        const IrValue *c1 = peel_scalar_wrappers(cmp->operands[1]);
        const IrValue *i_load = NULL;
        IrValue *bound_n = NULL;
        if (body_on_true && cmp->op == IR_BUILTIN_OP && cmp->at.text.len >= 7 &&
            strncmp(cmp->at.text.ptr, "cmp_slt", 7) == 0 && is_val_outside_loop(c1, hdr, body)) {
            i_load = c0; bound_n = (IrValue *)c1;
        } else if (body_on_true && cmp->op == IR_BUILTIN_OP && cmp->at.text.len >= 7 &&
                   strncmp(cmp->at.text.ptr, "cmp_sgt", 7) == 0 && is_val_outside_loop(c0, hdr, body)) {
            i_load = c1; bound_n = (IrValue *)c0;
        } else if (!body_on_true && cmp->op == IR_BUILTIN_OP && cmp->at.text.len >= 7 &&
                   strncmp(cmp->at.text.ptr, "cmp_sge", 7) == 0 && is_val_outside_loop(c1, hdr, body)) {
            i_load = c0; bound_n = (IrValue *)c1;
        } else if (!body_on_true && cmp->op == IR_BUILTIN_OP && cmp->at.text.len >= 7 &&
                   strncmp(cmp->at.text.ptr, "cmp_sle", 7) == 0 && is_val_outside_loop(c0, hdr, body)) {
            i_load = c1; bound_n = (IrValue *)c0;
        }
        if (!i_load || !i_load->def || i_load->def->op != IR_LOAD_OP) continue;
        IrValue *i_addr = i_load->def->operands[0];
        if (i_addr->def && i_addr->def->op == IR_BEGIN_ACCESS_OP) i_addr = i_addr->def->operands[0];
        if (!i_addr || !i_addr->def || i_addr->def->op != IR_ALLOC_STACK_OP ||
            i_addr->def->block != pre) continue;

        const Dcl *int_field = NULL;
        const Ty *ty = NULL;
        if (!get_int_struct_field(m, i_addr->ty, &int_field, &ty)) continue;
        const Ty *slot_ty = i_addr->ty;
        if (!is_trivial_ty(m, slot_ty, NULL)) continue;

        /* Verify hdr only reads i_addr and compares against bound_n. */
        bool hdr_ok = true;
        for (const IrInst *ci = hdr->first; ci && hdr_ok; ci = ci->next) {
            switch (ci->op) {
            case IR_BEGIN_ACCESS_OP:
            case IR_END_ACCESS_OP:
            case IR_STRUCT_EXTRACT_OP:
            case IR_COPY_VALUE_OP:
            case IR_MOVE_VALUE_OP:
            case IR_BUILTIN_OP:
            case IR_COND_BR_OP:
                break;
            case IR_LOAD_OP: {
                IrValue *a = ci->operands[0];
                if (a->def && a->def->op == IR_BEGIN_ACCESS_OP) a = a->def->operands[0];
                if (a != i_addr) hdr_ok = false;
                break;
            }
            default:
                hdr_ok = false;
                break;
            }
        }
        if (!hdr_ok) continue;

        /* Verify body only loads/stores exactly two local alloc_stack slots (i_addr and acc_addr). */
        IrValue *acc_addr = NULL;
        IrInst *i_store = NULL, *acc_store = NULL;
        bool body_ok = true;
        for (const IrInst *ci = body->first; ci && body_ok; ci = ci->next) {
            switch (ci->op) {
            case IR_BEGIN_ACCESS_OP:
            case IR_END_ACCESS_OP:
            case IR_INTEGER_LITERAL_OP:
            case IR_STRUCT_OP:
            case IR_STRUCT_EXTRACT_OP:
            case IR_COPY_VALUE_OP:
            case IR_MOVE_VALUE_OP:
            case IR_BUILTIN_OP:
            case IR_BR_OP:
                break;
            case IR_LOAD_OP: {
                IrValue *a = ci->operands[0];
                if (a->def && a->def->op == IR_BEGIN_ACCESS_OP) a = a->def->operands[0];
                if (!a || !a->def || a->def->op != IR_ALLOC_STACK_OP || a->def->block != pre) {
                    body_ok = false;
                    break;
                }
                if (a != i_addr) {
                    if (acc_addr && acc_addr != a) body_ok = false;
                    else acc_addr = a;
                }
                break;
            }
            case IR_STORE_OP: {
                IrValue *a = ci->operands[1];
                if (a->def && a->def->op == IR_BEGIN_ACCESS_OP) a = a->def->operands[0];
                if (a == i_addr) {
                    if (i_store) body_ok = false;
                    else i_store = (IrInst *)ci;
                } else {
                    if (acc_addr && acc_addr != a) body_ok = false;
                    else acc_addr = a;
                    if (acc_store) body_ok = false;
                    else acc_store = (IrInst *)ci;
                }
                break;
            }
            default:
                body_ok = false;
                break;
            }
        }
        if (!body_ok || !acc_addr || !i_store || !acc_store || acc_addr->ty != slot_ty) continue;
        if (!acc_addr->def || acc_addr->def->op != IR_ALLOC_STACK_OP || acc_addr->def->block != pre)
            continue;

        /* Find initial stores to i_addr and acc_addr in pre; ensure neither escapes. */
        IrValue *i0_raw = NULL, *acc0_raw = NULL;
        bool pre_ok = true;
        for (const IrInst *ci = pre->first; ci && pre_ok; ci = ci->next) {
            for (uint32_t k = 0; k < ci->operand_count; k++) {
                IrValue *op = ci->operands[k];
                if (op != i_addr && op != acc_addr) continue;
                bool ok = (ci->op == IR_STORE_OP && k == 1) ||
                          (ci->op == IR_LOAD_OP && k == 0) ||
                          (ci->op == IR_BEGIN_ACCESS_OP && k == 0) ||
                          (ci->op == IR_END_ACCESS_OP && k == 0) ||
                          (ci->op == IR_DEALLOC_STACK_OP && k == 0);
                if (!ok) { pre_ok = false; break; }
            }
            if (ci->op == IR_STORE_OP) {
                IrValue *a = ci->operands[1];
                if (a->def && a->def->op == IR_BEGIN_ACCESS_OP) a = a->def->operands[0];
                if (a == i_addr) i0_raw = ci->operands[0];
                else if (a == acc_addr) acc0_raw = ci->operands[0];
            }
        }
        if (!pre_ok || !i0_raw || !acc0_raw) continue;

        /* Verify i_addr is NOT loaded in exit_bb or anywhere outside hdr/body/pre. */
        bool i_live_out = false;
        for (uint32_t ob = 0; ob < f->blocks.count && !i_live_out; ob++) {
            IrBlock *o = f->blocks.items[ob];
            if (o == pre || o == hdr || o == body) continue;
            for (const IrInst *ci = o->first; ci && !i_live_out; ci = ci->next) {
                if (ci->op == IR_DEALLOC_STACK_OP) continue;
                for (uint32_t k = 0; k < ci->operand_count; k++) {
                    const IrValue *op = ci->operands[k];
                    if (op == i_addr || (op->def && op->def->op == IR_BEGIN_ACCESS_OP && op->def->operands[0] == i_addr)) {
                        i_live_out = true;
                        break;
                    }
                }
            }
        }
        if (i_live_out) continue;

        /* Match `i_store = add(load(i_addr), 1)`. */
        const IrValue *in_v = peel_scalar_wrappers(i_store->operands[0]);
        if (!in_v || !in_v->def || !is_bi_named(in_v->def, "add", ty) || in_v->def->operand_count != 2)
            continue;
        uint64_t step_v = 0;
        const IrValue *in0 = peel_scalar_wrappers(in_v->def->operands[0]);
        const IrValue *in1 = peel_scalar_wrappers(in_v->def->operands[1]);
        const IrValue *i_rhs = NULL;
        if (is_int_lit_val(in1, &step_v) && step_v == 1) i_rhs = in0;
        else if (is_int_lit_val(in0, &step_v) && step_v == 1) i_rhs = in1;
        if (!i_rhs || !i_rhs->def || i_rhs->def->op != IR_LOAD_OP) continue;
        IrValue *ia_chk = i_rhs->def->operands[0];
        if (ia_chk->def && ia_chk->def->op == IR_BEGIN_ACCESS_OP) ia_chk = ia_chk->def->operands[0];
        if (ia_chk != i_addr) continue;

        /* Match `acc_store = add(load(acc_addr), A * load(i_addr) + B)`. */
        const IrValue *an_v = peel_scalar_wrappers(acc_store->operands[0]);
        if (!an_v || !an_v->def || !is_bi_named(an_v->def, "add", ty) || an_v->def->operand_count != 2)
            continue;
        const IrValue *an0 = peel_scalar_wrappers(an_v->def->operands[0]);
        const IrValue *an1 = peel_scalar_wrappers(an_v->def->operands[1]);
        const IrValue *term = NULL;
        if (an0 && an0->def && an0->def->op == IR_LOAD_OP) {
            IrValue *aa = an0->def->operands[0];
            if (aa->def && aa->def->op == IR_BEGIN_ACCESS_OP) aa = aa->def->operands[0];
            if (aa == acc_addr) term = an1;
        }
        if (!term && an1 && an1->def && an1->def->op == IR_LOAD_OP) {
            IrValue *aa = an1->def->operands[0];
            if (aa->def && aa->def->op == IR_BEGIN_ACCESS_OP) aa = aa->def->operands[0];
            if (aa == acc_addr) term = an0;
        }
        if (!term) continue;

        /* Match term as `A * load(i_addr) + B` (where A, B are loop-invariant). */
        IrValue *a_val = NULL, *b_val = NULL;
        bool a_is_one = false;
        const IrValue *tv = peel_scalar_wrappers(term);
        if (tv && tv->def && is_bi_named(tv->def, "add", ty) && tv->def->operand_count == 2) {
            const IrValue *tl = peel_scalar_wrappers(tv->def->operands[0]);
            const IrValue *tr = peel_scalar_wrappers(tv->def->operands[1]);
            if (is_val_outside_loop(tr, hdr, body)) { b_val = (IrValue *)tr; tv = tl; }
            else if (is_val_outside_loop(tl, hdr, body)) { b_val = (IrValue *)tl; tv = tr; }
        }
        if (tv && tv->def && is_bi_named(tv->def, "mul", ty) && tv->def->operand_count == 2) {
            const IrValue *ml = peel_scalar_wrappers(tv->def->operands[0]);
            const IrValue *mr = peel_scalar_wrappers(tv->def->operands[1]);
            const IrValue *m_idx = NULL;
            if (is_val_outside_loop(mr, hdr, body)) { a_val = (IrValue *)mr; m_idx = ml; }
            else if (is_val_outside_loop(ml, hdr, body)) { a_val = (IrValue *)ml; m_idx = mr; }
            if (!m_idx || !m_idx->def || m_idx->def->op != IR_LOAD_OP) continue;
            IrValue *mia = m_idx->def->operands[0];
            if (mia->def && mia->def->op == IR_BEGIN_ACCESS_OP) mia = mia->def->operands[0];
            if (mia != i_addr) continue;
        } else if (tv && tv->def && tv->def->op == IR_LOAD_OP) {
            IrValue *tia = tv->def->operands[0];
            if (tia->def && tia->def->op == IR_BEGIN_ACCESS_OP) tia = tia->def->operands[0];
            if (tia != i_addr) continue;
            a_is_one = true;
        } else {
            continue;
        }

        /* Ensure no values defined in hdr/body escape outside the loop. */
        bool escapes = false;
        for (uint32_t ob = 0; ob < f->blocks.count && !escapes; ob++) {
            IrBlock *o = f->blocks.items[ob];
            if (o == hdr || o == body) continue;
            for (const IrInst *ci = o->first; ci && !escapes; ci = ci->next) {
                for (uint32_t k = 0; k < ci->operand_count; k++) {
                    const IrValue *op = ci->operands[k];
                    if (op->def && (op->def->block == hdr || op->def->block == body)) {
                        escapes = true;
                        break;
                    }
                }
            }
        }
        if (escapes) continue;

        /* Rewrite pre -> closed-form blocks -> store final acc to acc_addr -> exit_bb! */
        IrB cb = {.m = m, .f = f, .block = pre, .loc = pre->last->loc, .scope = pre->last->scope};
        IrBlock *bb_calc = irb_block(&cb);
        IrBlock *bb_even = irb_block(&cb);
        IrBlock *bb_odd = irb_block(&cb);
        IrBlock *bb_fin = irb_block(&cb);
        IrValue *tri_p = irb_param(&cb, bb_fin, ty, false, IR_NONE);

        ir_remove(pre->last);
        irb_at(&cb, pre);
        IrValue *i0 = (int_field && i0_raw->ty != ty)
            ? irb_inst(&cb, IR_STRUCT_EXTRACT_OP, &i0_raw, 1,
                       &(IrAttrs){.decl = int_field}, NULL, 0)->results[0]
            : i0_raw;
        IrValue *acc0 = (int_field && acc0_raw->ty != ty)
            ? irb_inst(&cb, IR_STRUCT_EXTRACT_OP, &acc0_raw, 1,
                       &(IrAttrs){.decl = int_field}, NULL, 0)->results[0]
            : acc0_raw;
        IrValue *n_val = clone_extract_to_pre(&cb, bound_n, hdr, body);
        if (int_field && n_val->ty != ty) {
            n_val = irb_inst(&cb, IR_STRUCT_EXTRACT_OP, &n_val, 1,
                             &(IrAttrs){.decl = int_field}, NULL, 0)->results[0];
        }
        IrValue *a_in = a_val ? clone_extract_to_pre(&cb, a_val, hdr, body) : NULL;
        if (a_in && int_field && a_in->ty != ty) {
            a_in = irb_inst(&cb, IR_STRUCT_EXTRACT_OP, &a_in, 1,
                            &(IrAttrs){.decl = int_field}, NULL, 0)->results[0];
        }
        IrValue *b_in = b_val ? clone_extract_to_pre(&cb, b_val, hdr, body) : NULL;
        if (b_in && int_field && b_in->ty != ty) {
            b_in = irb_inst(&cb, IR_STRUCT_EXTRACT_OP, &b_in, 1,
                            &(IrAttrs){.decl = int_field}, NULL, 0)->results[0];
        }

        const Ty *i1_ty = ty_builtin(m->cx, "Int1");
        const char *suf = sv_eq_cstr(ty->as.builtin, "Word") ? "Word" : "Int64";
        char cname[48];
        snprintf(cname, sizeof cname, "cmp_slt_%s", suf);
        IrValue *cops[2] = {i0, n_val};
        IrValue *cond0 = irb_inst(&cb, IR_BUILTIN_OP, cops, 2,
                                  &(IrAttrs){.text = arena_copy_sv(m->cx->arena, sv_from_cstr(cname))},
                                  &i1_ty, 1)->results[0];
        irb_cond_br(&cb, cond0, bb_calc, exit_bb);

        irb_at(&cb, bb_calc);
        IrValue *one = emit_int_lit_ty(&cb, ty, 1);
        IrValue *zero = emit_int_lit_ty(&cb, ty, 0);
        IrValue *m_cnt = emit_int_bin_ty(&cb, "sub", n_val, i0, ty);
        IrValue *m_m1 = emit_int_bin_ty(&cb, "sub", m_cnt, one, ty);
        IrValue *m_lsb = emit_int_bin_ty(&cb, "and", m_cnt, one, ty);
        const char *eq_name = sv_eq_cstr(ty->as.builtin, "Word") ? "cmp_eq_Word" : "cmp_eq_Int64";
        IrValue *eq_ops[2] = {m_lsb, zero};
        IrValue *is_even = irb_inst(&cb, IR_BUILTIN_OP, eq_ops, 2,
                                    &(IrAttrs){.text = sv_from_cstr(eq_name)},
                                    &i1_ty, 1)->results[0];
        irb_cond_br(&cb, is_even, bb_even, bb_odd);

        irb_at(&cb, bb_even);
        IrValue *half_m = emit_int_bin_ty(&cb, "lshr", m_cnt, one, ty);
        IrValue *tri_e = emit_int_bin_ty(&cb, "mul", half_m, m_m1, ty);
        irb_br(&cb, bb_fin, &tri_e, 1);

        irb_at(&cb, bb_odd);
        IrValue *half_m1 = emit_int_bin_ty(&cb, "lshr", m_m1, one, ty);
        IrValue *tri_o = emit_int_bin_ty(&cb, "mul", m_cnt, half_m1, ty);
        irb_br(&cb, bb_fin, &tri_o, 1);

        irb_at(&cb, bb_fin);
        uint64_t i0_const = 0;
        IrValue *sum_i = (is_int_lit_val(i0, &i0_const) && i0_const == 0)
            ? tri_p
            : emit_int_bin_ty(&cb, "add", emit_int_bin_ty(&cb, "mul", m_cnt, i0, ty), tri_p, ty);
        IrValue *acc_res = acc0;
        if (a_is_one) {
            acc_res = emit_int_bin_ty(&cb, "add", acc_res, sum_i, ty);
        } else if (a_in) {
            acc_res = emit_int_bin_ty(&cb, "add", acc_res,
                                      emit_int_bin_ty(&cb, "mul", a_in, sum_i, ty), ty);
        }
        if (b_in) {
            acc_res = emit_int_bin_ty(&cb, "add", acc_res,
                                      emit_int_bin_ty(&cb, "mul", b_in, m_cnt, ty), ty);
        }
        IrValue *acc_out = int_field
            ? irb_inst(&cb, IR_STRUCT_OP, &acc_res, 1,
                       &(IrAttrs){.ty = slot_ty}, NULL, 0)->results[0]
            : acc_res;
        IrValue *sops[2] = {acc_out, acc_addr};
        (void)irb_inst(&cb, IR_STORE_OP, sops, 2, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
        irb_br(&cb, exit_bb, NULL, 0);

        while (body->last) ir_remove(body->last);
        while (hdr->last) ir_remove(hdr->last);
        for (uint32_t k = 0; k < f->blocks.count; k++) {
            if (f->blocks.items[k] == hdr || f->blocks.items[k] == body) {
                for (uint32_t j = k + 1; j < f->blocks.count; j++)
                    f->blocks.items[j - 1] = f->blocks.items[j];
                f->blocks.count--;
                k--;
            }
        }
        ir_preds(f);
        return true;
    }
    return false;
}

/* Replaces a pure 2-block counting loop accumulating an affine function of the
 * loop index (wrapping 64-bit arithmetic, zero side effects) with its exact
 * closed-form sum modulo 2^64. */
static bool try_fold_linear_acc_loop(IrModule *m, IrFunc *f, Arena *arena) {
    (void)arena;
    if (!m || !f || f->is_declaration || f->refused || f->stage != IR_CANONICAL) return false;
    if (has_debug_vars(m) && f->scopes.count) return false;
    ir_preds(f);
    if (try_fold_stack_linear_acc_loop(m, f)) return true;

    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *hdr = f->blocks.items[b];
        if (!hdr || hdr->params.count != 2 || hdr->preds.count != 2) continue;
        if (!hdr->last || hdr->last->op != IR_COND_BR_OP || hdr->last->at.succ_count != 2) continue;

        IrValue *p0 = hdr->params.items[0];
        IrValue *p1 = hdr->params.items[1];
        if (p0->is_addr || p1->is_addr || p0->own != IR_NONE || p1->own != IR_NONE) continue;
        if (p0->ty != p1->ty) continue;
        const Dcl *int_field = NULL;
        const Ty *ty = NULL;
        if (!get_int_struct_field(m, p0->ty, &int_field, &ty)) continue;
        const Ty *param_ty = p0->ty;

        IrBlock *t_bb = hdr->last->at.succs[0].block;
        IrBlock *f_bb = hdr->last->at.succs[1].block;
        if (t_bb == hdr || f_bb == hdr || t_bb == f_bb) continue;

        /* Identify (preheader, body, exit) where body branches exclusively back to hdr. */
        IrBlock *body = NULL, *exit_bb = NULL, *pre = NULL;
        bool body_on_true = false;
        if (t_bb->last && t_bb->last->op == IR_BR_OP && t_bb->last->at.succ_count == 1 &&
            t_bb->last->at.succs[0].block == hdr && t_bb->preds.count == 1 && t_bb->params.count == 0) {
            body = t_bb; exit_bb = f_bb; body_on_true = true;
        } else if (f_bb->last && f_bb->last->op == IR_BR_OP && f_bb->last->at.succ_count == 1 &&
                   f_bb->last->at.succs[0].block == hdr && f_bb->preds.count == 1 && f_bb->params.count == 0) {
            body = f_bb; exit_bb = t_bb; body_on_true = false;
        } else {
            continue;
        }
        if (hdr->preds.items[0] == body) pre = hdr->preds.items[1];
        else if (hdr->preds.items[1] == body) pre = hdr->preds.items[0];
        else continue;
        if (!pre || !pre->last || pre->last->op != IR_BR_OP || pre->last->at.succ_count != 1 ||
            pre->last->at.succs[0].block != hdr || pre->last->operand_count != 2) continue;
        if (body->last->operand_count != 2) continue;

        /* Verify every instruction in hdr and body is pure (no traps/calls/memory). */
        bool pure = true;
        for (const IrInst *ci = hdr->first; ci && pure; ci = ci->next) {
            if (!is_pure_loop_inst(ci)) pure = false;
        }
        for (const IrInst *ci = body->first; ci && pure; ci = ci->next) {
            if (!is_pure_loop_inst(ci)) pure = false;
        }
        if (!pure) continue;

        /* Match header comparison `idx < n` (or `n > idx`) with loop-invariant n. */
        const IrInst *cmp = hdr->last->operands[0]->def;
        if (!cmp || !cmp->result_count || cmp->operand_count != 2) continue;
        const IrValue *c0 = peel_scalar_wrappers(cmp->operands[0]);
        const IrValue *c1 = peel_scalar_wrappers(cmp->operands[1]);
        uint32_t idx_pi = UINT32_MAX;
        IrValue *bound_n = NULL;
        if (body_on_true && is_cmp_named(cmp, "cmp_slt", ty)) {
            if (c0 == p0 && is_val_outside_loop(c1, hdr, body)) { idx_pi = 0; bound_n = (IrValue *)c1; }
            else if (c0 == p1 && is_val_outside_loop(c1, hdr, body)) { idx_pi = 1; bound_n = (IrValue *)c1; }
        } else if (body_on_true && is_cmp_named(cmp, "cmp_sgt", ty)) {
            if (c1 == p0 && is_val_outside_loop(c0, hdr, body)) { idx_pi = 0; bound_n = (IrValue *)c0; }
            else if (c1 == p1 && is_val_outside_loop(c0, hdr, body)) { idx_pi = 1; bound_n = (IrValue *)c0; }
        } else if (!body_on_true && is_cmp_named(cmp, "cmp_sge", ty)) {
            if (c0 == p0 && is_val_outside_loop(c1, hdr, body)) { idx_pi = 0; bound_n = (IrValue *)c1; }
            else if (c0 == p1 && is_val_outside_loop(c1, hdr, body)) { idx_pi = 1; bound_n = (IrValue *)c1; }
        } else if (!body_on_true && is_cmp_named(cmp, "cmp_sle", ty)) {
            if (c1 == p0 && is_val_outside_loop(c0, hdr, body)) { idx_pi = 0; bound_n = (IrValue *)c0; }
            else if (c1 == p1 && is_val_outside_loop(c0, hdr, body)) { idx_pi = 1; bound_n = (IrValue *)c0; }
        }
        if (idx_pi == UINT32_MAX || !bound_n) continue;
        uint32_t acc_pi = 1u - idx_pi;
        IrValue *idx_v = hdr->params.items[idx_pi];
        IrValue *acc_v = hdr->params.items[acc_pi];
        const IrValue *idx_next = peel_scalar_wrappers(body->last->operands[idx_pi]);
        const IrValue *acc_next = peel_scalar_wrappers(body->last->operands[acc_pi]);
        IrValue *i0_raw = pre->last->operands[idx_pi];
        IrValue *acc0_raw = pre->last->operands[acc_pi];

        /* Match `idx_next = add(idx, 1)` (or `add(1, idx)`). */
        if (!idx_next || !idx_next->def || !is_bi_named(idx_next->def, "add", ty) ||
            idx_next->def->operand_count != 2) continue;
        uint64_t step_v = 0;
        bool step_ok = false;
        const IrValue *in0 = peel_scalar_wrappers(idx_next->def->operands[0]);
        const IrValue *in1 = peel_scalar_wrappers(idx_next->def->operands[1]);
        if (in0 == idx_v && is_int_lit_val(in1, &step_v) && step_v == 1) step_ok = true;
        else if (in1 == idx_v && is_int_lit_val(in0, &step_v) && step_v == 1) step_ok = true;
        if (!step_ok) continue;

        /* Match `acc_next = add(acc, A * idx + B)` (wrapping mod 2^64). */
        if (!acc_next || !acc_next->def || !is_bi_named(acc_next->def, "add", ty) ||
            acc_next->def->operand_count != 2) continue;
        const IrValue *an0 = peel_scalar_wrappers(acc_next->def->operands[0]);
        const IrValue *an1 = peel_scalar_wrappers(acc_next->def->operands[1]);
        const IrValue *term = NULL;
        if (an0 == acc_v) term = an1;
        else if (an1 == acc_v) term = an0;
        else continue;

        IrValue *a_val = NULL, *b_val = NULL;
        bool a_is_one = false;
        if (!match_affine_term(term, idx_v, ty, hdr, body, &a_val, &a_is_one, &b_val)) continue;

        /* Refuse if idx_v or any instruction defined in hdr/body escapes outside the loop. */
        bool escapes = false;
        for (uint32_t ob = 0; ob < f->blocks.count && !escapes; ob++) {
            IrBlock *o = f->blocks.items[ob];
            if (o == hdr || o == body) continue;
            for (const IrInst *ci = o->first; ci && !escapes; ci = ci->next) {
                for (uint32_t k = 0; k < ci->operand_count; k++) {
                    const IrValue *op = ci->operands[k];
                    if (op == idx_v || (op->def && (op->def->block == hdr || op->def->block == body))) {
                        escapes = true;
                        break;
                    }
                }
            }
        }
        if (escapes) continue;
        if (is_value_scope_pinned(m, f, acc_v) || is_value_scope_pinned(m, f, idx_v)) continue;

        /* Require single-predecessor exit block (or no block params). */
        if (exit_bb->preds.count != 1 || exit_bb->params.count != 0) continue;

        /* Rewrite pre -> closed-form blocks -> exit_bb(acc_final). */
        IrB cb = {.m = m, .f = f, .block = pre, .loc = pre->last->loc, .scope = pre->last->scope};
        IrBlock *bb_zero = irb_block(&cb);
        IrBlock *bb_calc = irb_block(&cb);
        IrBlock *bb_even = irb_block(&cb);
        IrBlock *bb_odd = irb_block(&cb);
        IrBlock *bb_fin = irb_block(&cb);

        IrValue *tri_p = irb_param(&cb, bb_fin, ty, false, IR_NONE);
        IrValue *exit_acc = irb_param(&cb, exit_bb, param_ty, false, IR_NONE);

        /* Only replace uses of acc_v outside hdr/body. */
        for (uint32_t ob = 0; ob < f->blocks.count; ob++) {
            IrBlock *o = f->blocks.items[ob];
            if (o == hdr || o == body) continue;
            for (IrInst *ci = o->first; ci; ci = ci->next) {
                for (uint32_t k = 0; k < ci->operand_count; k++) {
                    if (ci->operands[k] == acc_v) {
                        acc_v->uses--;
                        exit_acc->uses++;
                        ci->operands[k] = exit_acc;
                    }
                }
            }
        }

        /* Replace pre->last with `if i0 < n { bb_calc } else { bb_zero }`. */
        ir_remove(pre->last);

        irb_at(&cb, pre);
        IrValue *i0 = (int_field && i0_raw->ty != ty)
            ? irb_inst(&cb, IR_STRUCT_EXTRACT_OP, &i0_raw, 1,
                       &(IrAttrs){.decl = int_field}, NULL, 0)->results[0]
            : i0_raw;
        IrValue *acc0 = (int_field && acc0_raw->ty != ty)
            ? irb_inst(&cb, IR_STRUCT_EXTRACT_OP, &acc0_raw, 1,
                       &(IrAttrs){.decl = int_field}, NULL, 0)->results[0]
            : acc0_raw;
        IrValue *n_val = clone_extract_to_pre(&cb, bound_n, hdr, body);
        if (int_field && n_val->ty != ty) {
            n_val = irb_inst(&cb, IR_STRUCT_EXTRACT_OP, &n_val, 1,
                             &(IrAttrs){.decl = int_field}, NULL, 0)->results[0];
        }
        IrValue *a_in = a_val ? clone_extract_to_pre(&cb, a_val, hdr, body) : NULL;
        if (a_in && int_field && a_in->ty != ty) {
            a_in = irb_inst(&cb, IR_STRUCT_EXTRACT_OP, &a_in, 1,
                            &(IrAttrs){.decl = int_field}, NULL, 0)->results[0];
        }
        IrValue *b_in = b_val ? clone_extract_to_pre(&cb, b_val, hdr, body) : NULL;
        if (b_in && int_field && b_in->ty != ty) {
            b_in = irb_inst(&cb, IR_STRUCT_EXTRACT_OP, &b_in, 1,
                            &(IrAttrs){.decl = int_field}, NULL, 0)->results[0];
        }
        const Ty *i1_ty = ty_builtin(m->cx, "Int1");
        const char *suf = sv_eq_cstr(ty->as.builtin, "Word") ? "Word" : "Int64";
        char cname[48];
        snprintf(cname, sizeof cname, "cmp_slt_%s", suf);
        IrValue *cops[2] = {i0, n_val};
        IrValue *cond0 = irb_inst(&cb, IR_BUILTIN_OP, cops, 2,
                                  &(IrAttrs){.text = arena_copy_sv(m->cx->arena, sv_from_cstr(cname))},
                                  &i1_ty, 1)->results[0];
        irb_cond_br(&cb, cond0, bb_calc, bb_zero);

        irb_at(&cb, bb_zero);
        irb_br(&cb, exit_bb, &acc0_raw, 1);

        /* Compute tri = m * (m - 1) / 2 mod 2^64 safely for all m >= 1. */
        irb_at(&cb, bb_calc);
        IrValue *one = emit_int_lit_ty(&cb, ty, 1);
        IrValue *zero = emit_int_lit_ty(&cb, ty, 0);
        IrValue *m_cnt = emit_int_bin_ty(&cb, "sub", n_val, i0, ty);
        IrValue *m_m1 = emit_int_bin_ty(&cb, "sub", m_cnt, one, ty);
        IrValue *m_lsb = emit_int_bin_ty(&cb, "and", m_cnt, one, ty);
        const char *eq_name = sv_eq_cstr(ty->as.builtin, "Word") ? "cmp_eq_Word" : "cmp_eq_Int64";
        IrValue *eq_ops[2] = {m_lsb, zero};
        IrValue *is_even = irb_inst(&cb, IR_BUILTIN_OP, eq_ops, 2,
                                    &(IrAttrs){.text = sv_from_cstr(eq_name)},
                                    &i1_ty, 1)->results[0];
        irb_cond_br(&cb, is_even, bb_even, bb_odd);

        irb_at(&cb, bb_even);
        IrValue *half_m = emit_int_bin_ty(&cb, "lshr", m_cnt, one, ty);
        IrValue *tri_e = emit_int_bin_ty(&cb, "mul", half_m, m_m1, ty);
        irb_br(&cb, bb_fin, &tri_e, 1);

        irb_at(&cb, bb_odd);
        IrValue *half_m1 = emit_int_bin_ty(&cb, "lshr", m_m1, one, ty);
        IrValue *tri_o = emit_int_bin_ty(&cb, "mul", m_cnt, half_m1, ty);
        irb_br(&cb, bb_fin, &tri_o, 1);

        irb_at(&cb, bb_fin);
        uint64_t i0_const = 0;
        IrValue *sum_i = (is_int_lit_val(i0, &i0_const) && i0_const == 0)
            ? tri_p
            : emit_int_bin_ty(&cb, "add", emit_int_bin_ty(&cb, "mul", m_cnt, i0, ty), tri_p, ty);
        IrValue *acc_res = acc0;
        if (a_is_one) {
            acc_res = emit_int_bin_ty(&cb, "add", acc_res, sum_i, ty);
        } else if (a_in) {
            acc_res = emit_int_bin_ty(&cb, "add", acc_res,
                                      emit_int_bin_ty(&cb, "mul", a_in, sum_i, ty), ty);
        }
        if (b_in) {
            acc_res = emit_int_bin_ty(&cb, "add", acc_res,
                                      emit_int_bin_ty(&cb, "mul", b_in, m_cnt, ty), ty);
        }
        IrValue *acc_out = int_field
            ? irb_inst(&cb, IR_STRUCT_OP, &acc_res, 1,
                       &(IrAttrs){.ty = param_ty}, NULL, 0)->results[0]
            : acc_res;
        irb_br(&cb, exit_bb, &acc_out, 1);

        /* Detach hdr and body in reverse order so uses drop before defs. */
        while (body->last) ir_remove(body->last);
        while (hdr->last) ir_remove(hdr->last);
        for (uint32_t k = 0; k < f->blocks.count; k++) {
            if (f->blocks.items[k] == hdr || f->blocks.items[k] == body) {
                for (uint32_t j = k + 1; j < f->blocks.count; j++)
                    f->blocks.items[j - 1] = f->blocks.items[j];
                f->blocks.count--;
                k--;
            }
        }
        ir_preds(f);
        return true;
    }
    return false;
}

/* ---- Entry point ---- */

static bool ptr_in_vec(const IrInst *p, IrInst *const *items, uint32_t count) {
    for (uint32_t k = 0; k < count; k++) {
        if (items[k] == p) return true;
    }
    return false;
}

static bool fmt_arr_meta_ty(char *buf, size_t cap, size_t *pos, const Ty *ty, int depth) {
    if (!ty || depth > 3 || *pos + 4 >= cap) return false;
    if (ty->kind == TY_BUILTIN && ty->as.builtin.ptr && ty->as.builtin.len) {
        int n = snprintf(buf + *pos, cap - *pos, "b%.*s_",
                         (int)ty->as.builtin.len, ty->as.builtin.ptr);
        if (n <= 0 || *pos + (size_t)n >= cap) return false;
        *pos += (size_t)n;
        return true;
    }
    if (ty->kind == TY_NOMINAL && ty->as.nominal.arg_count == 0) {
        const Dcl *d = ty_decl(ty);
        if (!d || !d->name.ptr || !d->name.len) return false;
        int n = (d->parent && d->parent->name.ptr && d->parent->name.len)
            ? snprintf(buf + *pos, cap - *pos, "n%.*s_%.*s_",
                       (int)d->parent->name.len, d->parent->name.ptr,
                       (int)d->name.len, d->name.ptr)
            : snprintf(buf + *pos, cap - *pos, "n%.*s_",
                       (int)d->name.len, d->name.ptr);
        if (n <= 0 || *pos + (size_t)n >= cap) return false;
        *pos += (size_t)n;
        return true;
    }
    if (ty->kind == TY_TUPLE && ty->as.tuple.count >= 2 && ty->as.tuple.count <= 4) {
        int n = snprintf(buf + *pos, cap - *pos, "t%u_", ty->as.tuple.count);
        if (n <= 0 || *pos + (size_t)n >= cap) return false;
        *pos += (size_t)n;
        for (uint32_t k = 0; k < ty->as.tuple.count; k++) {
            if (!fmt_arr_meta_ty(buf, cap, pos, ty->as.tuple.elems[k].type, depth + 1))
                return false;
        }
        return true;
    }
    return false;
}

static IrGlobal *get_or_make_arr_meta_global(IrModule *m, const Ty *elem_ty) {
    char name[192];
    size_t pos = (size_t)snprintf(name, sizeof name, "__rapidc_arr_meta_");
    if (!fmt_arr_meta_ty(name, sizeof name, &pos, elem_ty, 0)) return NULL;
    return ir_cache_word(m, name);
}

static bool is_immediately_zeroed_uninit_array(const IrInst *call) {
    if (!call || call->result_count != 2 || !call->results[1]) return false;
    const IrValue *ptr = call->results[1];
    for (const IrInst *it = call->next; it; it = it->next) {
        if (ir_may_call(it) || it->op == IR_COND_FAIL_OP) return false;
        if (it->op == IR_STORE_OP && it->operand_count == 2 &&
            (it->at.flags & IR_F_TRIVIAL)) {
            uint64_t val = 0;
            if (is_int_lit_val(it->operands[0], &val) && val == 0) {
                const IrValue *da = it->operands[1];
                if (da && da->def && da->def->op == IR_POINTER_TO_ADDRESS_OP &&
                    da->def->operand_count == 1)
                    da = da->def->operands[0];
                if (da && da->def && da->def->op == IR_INDEX_RAW_POINTER_OP &&
                    da->def->operand_count == 2 && da->def->operands[0] == ptr) {
                    const IrValue *ov = da->def->operands[1];
                    if (ov && ov->def && ov->def->op == IR_INTEGER_LITERAL_OP &&
                        ov->def->at.text.ptr && ov->def->at.text.len == 3 &&
                        memcmp(ov->def->at.text.ptr, "-16", 3) == 0) {
                        return true;
                    }
                }
            }
        }
    }
    return false;
}

static IrFunc *get_or_make_swift_alloc_object(IrModule *m) {
    static const char *const sym = "swift_allocObject";
    IrFunc *fn = ir_find_func(m, sym);
    if (fn) return fn;
    const Ty *raw_ty = ty_builtin(m->cx, "RawPointer");
    const Ty *word_ty = ty_builtin(m->cx, "Word");
    if (!raw_ty || !word_ty) return NULL;
    IrSlotTy params[3] = {
        {.ty = raw_ty, .conv = IR_IN_TRIVIAL},
        {.ty = word_ty, .conv = IR_IN_TRIVIAL},
        {.ty = word_ty, .conv = IR_IN_TRIVIAL},
    };
    IrSlotTy res = {.ty = raw_ty, .conv = IR_OUT_TRIVIAL};
    IrSig s = {
        .rep = IR_REP_THIN,
        .params = params, .param_count = 3,
        .results = &res, .result_count = 1,
    };
    const IrSig *sig = ir_sig(m->cx, &s);
    if (!sig) return NULL;
    return ir_func(m, sym, IR_EXTERNAL, sig, NULL);
}

/* Cache _ContiguousArrayStorage<T> metadata from the first non-empty call to
 * _allocateUninitializedArray and allocate subsequent trivial buffers via
 * swift_allocObject directly, avoiding generic metadata cache lookup overhead. */
static bool try_specialize_alloc_uninit_array(IrModule *m, IrFunc *f, IrInst *call, Arena *arena,
                                              IrInst **slow_call_out) {
    if (!call || call->op != IR_APPLY_OP || call->operand_count != 2 || call->result_count != 2)
        return false;
    if (f->generics != NULL) return false;
    if (call->results[0]->ty && is_trivial_ty(m, call->results[0]->ty, NULL)) return false;
    const IrValue *cv = call->operands[0];
    if (!cv || !cv->def || cv->def->op != IR_FUNCTION_REF_OP || !cv->def->at.func ||
        !cv->def->at.func->symbol || strcmp(cv->def->at.func->symbol, k_sym_alloc_uninit_array) != 0)
        return false;
    const Substs *subs = call->at.subs;
    if (!subs || !subs->sig || subs->sig->param_count != 1) return false;
    const Ty *elem_ty = subs->types[0];
    const Ty *arr_ty = call->results[0]->ty;
    const Ty *ptr_ty = call->results[1]->ty;
    if (!elem_ty || !arr_ty || !ptr_ty) return false;
    const Ty *check_el = NULL;
    if (!is_swift_array(arr_ty, &check_el) || check_el != elem_ty) return false;
    bool is_triv = is_trivial_fixed_ty(m, elem_ty, NULL);
    bool zeroes_cnt = is_immediately_zeroed_uninit_array(call);
    if (!is_triv && !zeroes_cnt) return false;
    if (!can_extract_array_raw_bits(m, arr_ty)) return false;
    if (is_value_scope_pinned(m, f, call->results[0]) ||
        is_value_scope_pinned(m, f, call->results[1]))
        return false;
    const TlInfo *info = tl_info(m->cx, elem_ty, NULL);
    if (!info || !info->fixed || info->stride == 0 || info->stride > 64 || info->align > 16)
        return false;

    IrGlobal *meta_g = get_or_make_arr_meta_global(m, elem_ty);
    IrFunc *alloc_fn = get_or_make_swift_alloc_object(m);
    if (!meta_g || !alloc_fn) return false;

    const Ty *word_ty = ty_builtin(m->cx, "Word");
    const Ty *raw_ty = ty_builtin(m->cx, "RawPointer");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    if (!word_ty || !raw_ty || !i1_ty) return false;

    IrValue *cnt_w = call->operands[1];
    /* Skip literal count == 0: empty singleton needs no allocation, and later
     * array passes may pre-size literal 0 into a positive capacity. */
    uint64_t cnt_lit = 0;
    bool cnt_is_const_ok = false;
    if (is_int_lit_val(cnt_w, &cnt_lit)) {
        if (cnt_lit == 0 || cnt_lit > UINT64_C(0x10000000)) return false;
        cnt_is_const_ok = true;
    }

    IrBlock *entry_bb = call->block;
    IrB cb = {.m = m, .f = f, .block = entry_bb, .loc = call->loc, .scope = call->scope};
    IrBlock *bb_chk_meta = cnt_is_const_ok ? entry_bb : irb_block(&cb);
    IrBlock *bb_fast = irb_block(&cb);
    IrBlock *bb_slow = irb_block(&cb);
    IrBlock *bb_slow_store = irb_block(&cb);
    IrBlock *bb_join = irb_block(&cb);

    IrValue *j_arr = irb_param(&cb, bb_join, arr_ty, false, IR_OWNED);
    IrValue *j_ptr = irb_param(&cb, bb_join, ptr_ty, false, IR_NONE);
    replace_value_and_scopes(f, arena, call->results[0], j_arr);
    replace_value_and_scopes(f, arena, call->results[1], j_ptr);
    split_block_after(f, call, bb_join);

    /* Ensure 0 < count <= (1 << 28). */
    irb_at(&cb, entry_bb);
    IrValue *zero = emit_word_lit(&cb, 0);
    IrValue *ok_cnt = NULL;
    if (!cnt_is_const_ok) {
        IrValue *ok_pos = emit_word_bin(&cb, "cmp_ugt_Word", cnt_w, zero, i1_ty);
        IrValue *ok_max = emit_word_bin(&cb, "cmp_ule_Word", cnt_w, emit_word_lit(&cb, UINT64_C(0x10000000)), i1_ty);
        ok_cnt = emit_word_bin(&cb, "and_Int1", ok_pos, ok_max, i1_ty);
        irb_cond_br(&cb, ok_cnt, bb_chk_meta, bb_slow);
        irb_at(&cb, bb_chk_meta);
    }

    IrValue *meta_ad = irb_global_addr(&cb, meta_g, false);
    IrValue *meta_w = irb_inst(&cb, IR_LOAD_OP, &meta_ad, 1,
                               &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *has_meta = emit_word_bin(&cb, "cmp_ne_Word", meta_w, zero, i1_ty);
    irb_cond_br(&cb, has_meta, bb_fast, bb_slow);

    /* bb_fast: swift_allocObject(meta, 32 + count * stride, align_mask). */
    irb_at(&cb, bb_fast);
    IrValue *meta_rp = irb_inst(&cb, IR_BUILTIN_OP, &meta_w, 1,
                                &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")},
                                &raw_ty, 1)->results[0];
    IrValue *elem_bytes = (info->stride == 1)
        ? cnt_w
        : emit_word_bin(&cb, "mul_Word", cnt_w, emit_word_lit(&cb, info->stride), word_ty);
    IrValue *total_bytes = emit_word_bin(&cb, "add_Word", elem_bytes, emit_word_lit(&cb, 32), word_ty);
    uint64_t align_mask = (info->align > 8) ? (uint64_t)(info->align - 1u) : 7u;
    IrValue *afref = irb_func_ref(&cb, alloc_fn);
    IrValue *obj_rp = irb_inst(&cb, IR_APPLY_OP,
                               (IrValue *[]){afref, meta_rp, total_bytes, emit_word_lit(&cb, align_mask)},
                               4, NULL, NULL, 0)->results[0];
    IrValue *obj_w = irb_inst(&cb, IR_BUILTIN_OP, &obj_rp, 1,
                              &(IrAttrs){.text = sv_from_cstr("ptrtoint_Word")},
                              &word_ty, 1)->results[0];
    IrValue *cnt_a = emit_dict_field_addr(&cb, obj_rp, 16, word_ty);
    IrValue *init_cnt = zeroes_cnt ? zero : cnt_w;
    (void)irb_inst(&cb, IR_STORE_OP, (IrValue *[]){init_cnt, cnt_a}, 2,
                   &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
    IrValue *cap_flags = emit_word_bin(&cb, "shl_Word", cnt_w, emit_word_lit(&cb, 1), word_ty);
    IrValue *cap_a = emit_dict_field_addr(&cb, obj_rp, 24, word_ty);
    (void)irb_inst(&cb, IR_STORE_OP, (IrValue *[]){cap_flags, cap_a}, 2,
                   &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
    IrValue *slot = irb_inst(&cb, IR_ALLOC_STACK_OP, NULL, 0,
                             &(IrAttrs){.ty = arr_ty}, NULL, 0)->results[0];
    IrValue *slot_raw = emit_bridge_raw_addr(&cb, slot);
    if (!slot_raw) { f->refused = true; return false; }
    IrValue *slot_rp = irb_inst(&cb, IR_ADDRESS_TO_POINTER_OP, &slot_raw, 1, NULL, NULL, 0)->results[0];
    IrValue *slot_wa = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &slot_rp, 1,
                                &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
    (void)irb_inst(&cb, IR_STORE_OP, (IrValue *[]){obj_w, slot_wa}, 2,
                   &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
    uint32_t f_arr_flag = is_trivial_ty(m, arr_ty, f->generics) ? IR_F_TRIVIAL : IR_F_TAKE;
    IrValue *f_arr = irb_inst(&cb, IR_LOAD_OP, &slot, 1,
                              &(IrAttrs){.flags = f_arr_flag}, NULL, 0)->results[0];
    (void)irb_inst(&cb, IR_DEALLOC_STACK_OP, &slot, 1, NULL, NULL, 0);
    IrValue *data_w = emit_word_bin(&cb, "add_Word", obj_w, emit_word_lit(&cb, 32), word_ty);
    IrValue *data_rp = irb_inst(&cb, IR_BUILTIN_OP, &data_w, 1,
                                &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")},
                                &ptr_ty, 1)->results[0];
    irb_br(&cb, bb_join, (IrValue *[]){f_arr, data_rp}, 2);

    /* bb_slow: call original _allocateUninitializedArray and cache isa if non-empty native. */
    irb_at(&cb, bb_slow);
    IrInst *sc = NULL;
    if (!clone_call_into_block(&cb, call, &sc) || sc->result_count != 2) {
        f->refused = true;
        return false;
    }
    if (slow_call_out) *slow_call_out = sc;
    IrValue *s_arr = sc->results[0];
    IrValue *s_ptr = sc->results[1];
    IrValue *s_bits = emit_array_raw_bits(&cb, s_arr);
    if (!s_bits) { f->refused = true; return false; }
    IrValue *s_nonnat = emit_dict_nonnative_check(&cb, s_bits);
    IrValue *s_nat = emit_word_bin(&cb, "xor_Int1", s_nonnat,
                                   irb_inst(&cb, IR_INTEGER_LITERAL_OP, NULL, 0,
                                            &(IrAttrs){.ty = i1_ty, .text = sv_from_cstr("1")},
                                            NULL, 0)->results[0], i1_ty);
    IrValue *s_cache = cnt_is_const_ok
        ? s_nat
        : emit_word_bin(&cb, "and_Int1", ok_cnt, s_nat, i1_ty);
    IrBlock *bb_slow_join = irb_block(&cb);
    irb_cond_br(&cb, s_cache, bb_slow_store, bb_slow_join);

    irb_at(&cb, bb_slow_store);
    IrValue *s_obj_w = emit_word_bin(&cb, "and_Word", s_bits,
                                     emit_word_lit(&cb, SPEC_BRIDGE_ADDR_MASK), word_ty);
    IrValue *s_obj_rp = irb_inst(&cb, IR_BUILTIN_OP, &s_obj_w, 1,
                                 &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")},
                                 &raw_ty, 1)->results[0];
    IrValue *s_isa_a = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &s_obj_rp, 1,
                                &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
    IrValue *s_isa = irb_inst(&cb, IR_LOAD_OP, &s_isa_a, 1,
                              &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *g_ad2 = irb_global_addr(&cb, meta_g, false);
    (void)irb_inst(&cb, IR_STORE_OP, (IrValue *[]){s_isa, g_ad2}, 2,
                   &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
    irb_br(&cb, bb_slow_join, NULL, 0);

    irb_at(&cb, bb_slow_join);
    irb_br(&cb, bb_join, (IrValue *[]){s_arr, s_ptr}, 2);

    for (uint32_t n = 0; n < call->operand_count; n++) call->operands[n]->uses--;
    ir_preds(f);
    return true;
}

static IrFunc *get_or_make_libc_memset(IrModule *m) {
    static const char *const sym = "memset";
    IrFunc *fn = ir_find_func(m, sym);
    if (fn) return fn;
    const Ty *raw_ty = ty_builtin(m->cx, "RawPointer");
    const Ty *i32_ty = ty_builtin(m->cx, "Int32");
    const Ty *word_ty = ty_builtin(m->cx, "Word");
    if (!raw_ty || !i32_ty || !word_ty) return NULL;
    IrSlotTy params[3] = {
        {.ty = raw_ty, .conv = IR_IN_TRIVIAL},
        {.ty = i32_ty, .conv = IR_IN_TRIVIAL},
        {.ty = word_ty, .conv = IR_IN_TRIVIAL},
    };
    IrSlotTy res = {.ty = raw_ty, .conv = IR_OUT_TRIVIAL};
    IrSig s = {
        .rep = IR_REP_THIN,
        .params = params, .param_count = 3,
        .results = &res, .result_count = 1,
    };
    const IrSig *sig = ir_sig(m->cx, &s);
    if (!sig) return NULL;
    return ir_func(m, sym, IR_EXTERNAL, sig, NULL);
}

/* Parse a Swift.Int value's raw Builtin.Int64 field declaration. */
static const Dcl *find_swift_int_value_field(OneCx *cx, const Ty *int_ty) {
    if (!is_swift_nominal(int_ty, "Int")) return NULL;
    const Dcl *d = ty_decl(int_ty);
    if (!d || d->kind != DCL_STRUCT) return NULL;
    DclList fields = {0};
    if (!dcl_fields(cx, d, &fields) || fields.count != 1) return NULL;
    const Ty *ft = ty_of_member(cx, int_ty, fields.items[0], NULL);
    if (!ft || ft->kind != TY_BUILTIN || !sv_eq_cstr(ft->as.builtin, "Int64")) return NULL;
    return fields.items[0];
}

/* Check if a literal integer string represents a known 64-bit bit pattern. */
static bool parse_i64_lit_bits(const IrValue *v, uint64_t *bits_out) {
    if (!v || !v->def || v->def->op != IR_INTEGER_LITERAL_OP) return false;
    StrView tx = v->def->at.text;
    if (!tx.ptr || tx.len == 0 || tx.len >= 32) return false;
    char buf[32];
    memcpy(buf, tx.ptr, tx.len);
    buf[tx.len] = '\0';
    char *end = NULL;
    if (buf[0] == '-') {
        long long sv = strtoll(buf, &end, 0);
        if (!end || *end != '\0') return false;
        *bits_out = (uint64_t)sv;
        return true;
    }
    unsigned long long uv = strtoull(buf, &end, 0);
    if (!end || *end != '\0') return false;
    *bits_out = (uint64_t)uv;
    return true;
}

static bool parse_literal_init_bits(const IrValue *v, const Ty *elem_ty,
                                    uint64_t *bits_out, bool *is_float_zero_out) {
    if (is_float_zero_out) *is_float_zero_out = false;
    const IrValue *inner = v;
    for (int d = 0; d < 2 && inner && inner->def && inner->def->op == IR_STRUCT_OP &&
                    inner->def->operand_count == 1; d++) {
        inner = inner->def->operands[0];
    }
    if (!inner || !inner->def) return false;
    if (inner->def->op == IR_APPLY_OP && inner->def->operand_count >= 2 &&
        inner->def->operands[0] && inner->def->operands[0]->def &&
        inner->def->operands[0]->def->op == IR_FUNCTION_REF_OP &&
        inner->def->operands[0]->def->at.func &&
        inner->def->operands[0]->def->at.func->symbol) {
        const char *sym = inner->def->operands[0]->def->at.func->symbol;
        if (strstr(sym, "builtinIntegerLiteral") ||
            strstr(sym, "builtinBooleanLiteral")) {
            if (!parse_i64_lit_bits(inner->def->operands[1], bits_out)) return false;
            if (is_swift_bool(elem_ty) ||
                (elem_ty && elem_ty->kind == TY_BUILTIN && sv_eq_cstr(elem_ty->as.builtin, "Int1")))
                *bits_out &= 1u;
            return true;
        }
        if (strstr(sym, "builtinFloatLiteral")) {
            const IrValue *fv = inner->def->operands[1];
            if (fv && fv->def && fv->def->op == IR_FLOAT_LITERAL_OP) {
                StrView tx = fv->def->at.text;
                if (tx.ptr && tx.len > 0 && tx.len < 32) {
                    char buf[32];
                    memcpy(buf, tx.ptr, tx.len);
                    buf[tx.len] = '\0';
                    char *end = NULL;
                    double dv = strtod(buf, &end);
                    if (end && *end == '\0') {
                        uint64_t fb = 0;
                        memcpy(&fb, &dv, sizeof fb);
                        if (fb == 0) {
                            *bits_out = 0;
                            if (is_float_zero_out) *is_float_zero_out = true;
                            return true;
                        }
                    }
                }
            }
            return false;
        }
        return false;
    }
    if (inner->def->op == IR_INTEGER_LITERAL_OP) {
        if (!parse_i64_lit_bits(inner, bits_out)) return false;
        if (is_swift_bool(elem_ty) ||
            (elem_ty && elem_ty->kind == TY_BUILTIN && sv_eq_cstr(elem_ty->as.builtin, "Int1")))
            *bits_out &= 1u;
        return true;
    }
    if (inner->def->op == IR_FLOAT_LITERAL_OP) {
        StrView tx = inner->def->at.text;
        if (!tx.ptr || tx.len == 0 || tx.len >= 32) return false;
        char buf[32];
        memcpy(buf, tx.ptr, tx.len);
        buf[tx.len] = '\0';
        char *end = NULL;
        double dv = strtod(buf, &end);
        if (!end || *end != '\0') return false;
        uint64_t fbits = 0;
        memcpy(&fbits, &dv, sizeof fbits);
        if (fbits == 0) {
            *bits_out = 0;
            if (is_float_zero_out) *is_float_zero_out = true;
            return true;
        }
    }
    return false;
}

static bool is_const_swift_int_val(const IrValue *cnt_s, uint64_t *out) {
    if (!cnt_s || !cnt_s->def) return false;
    if (cnt_s->def->op == IR_STRUCT_OP && cnt_s->def->operand_count == 1)
        return parse_i64_lit_bits(cnt_s->def->operands[0], out);
    return parse_literal_init_bits(cnt_s, NULL, out, NULL);
}

/* Walk back in `call->block` to inspect the most recent trivial store to `val_ad`
 * (stopping at any call or non-disjoint store). If it writes a compile-time
 * constant whose `stride` bytes are all identical (e.g. Bool true/false,
 * UInt8/Int8 any byte, Int/Int64/Int32/Double 0 or -1), return true and set
 * `*byte_out`. */
static bool repeating_val_is_uniform_byte(const IrInst *call, const IrValue *val_ad,
                                          const Ty *elem_ty, uint32_t stride,
                                          uint8_t *byte_out) {
    if (stride == 0 || stride > 64) return false;
    const IrValue *src = NULL;
    for (const IrInst *it = call->prev; it; it = it->prev) {
        if (ir_may_call(it)) {
            /* Skip pure scalar literal constructors between store and call. */
            if (it->op == IR_APPLY_OP && it->operand_count >= 2 &&
                it->operands[0] && it->operands[0]->def &&
                it->operands[0]->def->op == IR_FUNCTION_REF_OP &&
                it->operands[0]->def->at.func &&
                it->operands[0]->def->at.func->symbol) {
                const char *sym = it->operands[0]->def->at.func->symbol;
                if (strstr(sym, "builtinIntegerLiteral") ||
                    strstr(sym, "builtinBooleanLiteral") ||
                    strstr(sym, "builtinFloatLiteral"))
                    continue;
            }
            return false;
        }
        if (it->op == IR_STORE_OP && it->operand_count == 2) {
            if (it->operands[1] == val_ad && (it->at.flags & IR_F_TRIVIAL)) {
                src = it->operands[0];
                break;
            }
            /* Any unknown store might alias `val_ad` unless it targets another alloc_stack. */
            const IrValue *dst = it->operands[1];
            if (!dst || !dst->def || dst->def->op != IR_ALLOC_STACK_OP ||
                !val_ad->def || val_ad->def->op != IR_ALLOC_STACK_OP)
                return false;
        }
    }
    if (!src) return false;
    uint64_t bits = 0;
    bool is_fzero = false;
    if (!parse_literal_init_bits(src, elem_ty, &bits, &is_fzero)) return false;
    if (is_fzero) {
        *byte_out = 0;
        return true;
    }
    if (stride > 8u) return false;
    uint8_t b0 = (uint8_t)(bits & 0xFFu);
    for (uint32_t k = 1; k < stride; k++) {
        if (((uint8_t)((bits >> (k * 8u)) & 0xFFu)) != b0) return false;
    }
    *byte_out = b0;
    return true;
}

/* Extract a runtime 1-byte fill value as Builtin.Int32 for `memset` when `stride == 1`. */
static IrValue *emit_extract_byte_as_i32(IrB *cb, const IrValue *elem_val) {
    const Ty *i32_ty = ty_builtin(cb->m->cx, "Int32");
    if (!i32_ty || !elem_val) return NULL;
    IrValue *cur = (IrValue *)elem_val;
    for (int depth = 0; depth < 3; depth++) {
        if (cur->ty && cur->ty->kind == TY_BUILTIN) {
            if (sv_eq_cstr(cur->ty->as.builtin, "Int1")) {
                return irb_inst(cb, IR_BUILTIN_OP, &cur, 1,
                                &(IrAttrs){.text = sv_from_cstr("zext_Int1_Int32")},
                                &i32_ty, 1)->results[0];
            }
            if (sv_eq_cstr(cur->ty->as.builtin, "Int8")) {
                return irb_inst(cb, IR_BUILTIN_OP, &cur, 1,
                                &(IrAttrs){.text = sv_from_cstr("zext_Int8_Int32")},
                                &i32_ty, 1)->results[0];
            }
            return NULL;
        }
        const Dcl *decl = cur->ty ? ty_decl(cur->ty) : NULL;
        if (!decl || decl->kind != DCL_STRUCT) return NULL;
        DclList fields = {0};
        if (!dcl_fields(cb->m->cx, decl, &fields) || fields.count != 1) return NULL;
        IrInst *ex = irb_inst(cb, IR_STRUCT_EXTRACT_OP, &cur, 1,
                              &(IrAttrs){.decl = fields.items[0]}, NULL, 0);
        if (!ex || ex->result_count != 1) return NULL;
        cur = ex->results[0];
    }
    return NULL;
}

static IrFunc *get_or_make_repeating_helper(IrModule *m, const IrInst *orig_call,
                                             const Ty *elem_ty, const Ty *arr_ty,
                                             const Ty *cnt_ty, const Ty *meta_ty,
                                             const Dcl *int_vf, uint32_t stride,
                                             uint32_t align) {
    char name[224];
    size_t pos = (size_t)snprintf(name, sizeof name, "__rapidc_arr_rep_");
    if (!fmt_arr_meta_ty(name, sizeof name, &pos, elem_ty, 0)) return NULL;
    if (pos + 2 >= sizeof name) return NULL;
    name[pos++] = 'u';
    name[pos] = '\0';

    IrFunc *existing = ir_find_func(m, name);
    if (existing) return existing;

    IrGlobal *meta_g = get_or_make_arr_meta_global(m, elem_ty);
    IrFunc *alloc_fn = get_or_make_swift_alloc_object(m);
    IrFunc *memset_fn = get_or_make_libc_memset(m);
    if (!meta_g || !alloc_fn || !memset_fn) return NULL;

    const Ty *word_ty = ty_builtin(m->cx, "Word");
    const Ty *i32_ty = ty_builtin(m->cx, "Int32");
    const Ty *raw_ty = ty_builtin(m->cx, "RawPointer");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    if (!word_ty || !i32_ty || !raw_ty || !i1_ty) return NULL;

    /* One compact shared helper per element type:
     *   mode_byte >= 0: memset(data, mode_byte, count * stride)
     *   mode_byte <  0: compact scalar fill loop (for multi-byte non-uniform values)
     * Handles stride-1 runtime fill too by passing zext(val) directly as mode_byte. */
    IrFunc *orig_callee = orig_call->operands[0]->def->at.func;
    IrSlotTy params[4] = {
        {.ty = elem_ty, .conv = IR_INDIRECT_IN_GUARANTEED},
        {.ty = cnt_ty, .conv = IR_IN_TRIVIAL},
        {.ty = meta_ty, .conv = IR_IN_TRIVIAL},
        {.ty = i32_ty, .conv = IR_IN_TRIVIAL},
    };
    IrSlotTy res = {.ty = arr_ty, .conv = IR_OUT_OWNED};
    IrSig hs = {
        .rep = IR_REP_THIN,
        .params = params, .param_count = 4,
        .results = &res, .result_count = 1,
    };
    const IrSig *hsig = ir_sig(m->cx, &hs);
    if (!hsig) return NULL;
    IrFunc *h = ir_func(m, name, IR_PRIVATE, hsig, NULL);
    if (!h) return NULL;
    h->is_declaration = false;
    h->stage = IR_CANONICAL;

    IrB cb = {.m = m, .f = h, .loc = orig_call->loc};
    IrBlock *entry_bb = irb_block(&cb);
    IrValue *val_ad = irb_param(&cb, entry_bb, elem_ty, true, IR_NONE);
    IrValue *cnt_s = irb_param(&cb, entry_bb, cnt_ty, false, IR_NONE);
    IrValue *meta_arg = irb_param(&cb, entry_bb, meta_ty, false, IR_NONE);
    IrValue *mode_byte = irb_param(&cb, entry_bb, i32_ty, false, IR_NONE);
    IrBlock *bb_chk_meta = irb_block(&cb);
    IrBlock *bb_fast = irb_block(&cb);
    IrBlock *bb_memset = irb_block(&cb);
    IrBlock *bb_loop_pre = (stride == 1u) ? NULL : irb_block(&cb);
    IrBlock *bb_lp_hdr = (stride == 1u) ? NULL : irb_block(&cb);
    IrBlock *bb_lp_body = (stride == 1u) ? NULL : irb_block(&cb);
    IrBlock *bb_wrap = irb_block(&cb);
    IrBlock *bb_slow = irb_block(&cb);
    IrBlock *bb_slow_store = irb_block(&cb);
    IrBlock *bb_slow_join = irb_block(&cb);
    IrBlock *bb_join = irb_block(&cb);
    IrValue *j_arr = irb_param(&cb, bb_join, arr_ty, false, IR_OWNED);

    /* entry_bb: extract count and ensure 0 < count <= (1 << 28). */
    irb_at(&cb, entry_bb);
    IrValue *cnt_i64 = irb_inst(&cb, IR_STRUCT_EXTRACT_OP, &cnt_s, 1,
                                &(IrAttrs){.decl = int_vf}, NULL, 0)->results[0];
    IrValue *cnt_w = irb_inst(&cb, IR_BUILTIN_OP, &cnt_i64, 1,
                              &(IrAttrs){.text = sv_from_cstr("zextOrBitCast_Int64_Word")},
                              &word_ty, 1)->results[0];
    IrValue *zero = emit_word_lit(&cb, 0);
    IrValue *ok_pos = emit_word_bin(&cb, "cmp_sgt_Word", cnt_w, zero, i1_ty);
    IrValue *ok_max = emit_word_bin(&cb, "cmp_ule_Word", cnt_w,
                                    emit_word_lit(&cb, UINT64_C(0x10000000)), i1_ty);
    IrValue *ok_cnt = emit_word_bin(&cb, "and_Int1", ok_pos, ok_max, i1_ty);
    irb_cond_br(&cb, ok_cnt, bb_chk_meta, bb_slow);

    irb_at(&cb, bb_chk_meta);
    IrValue *meta_ad = irb_global_addr(&cb, meta_g, false);
    IrValue *meta_w = irb_inst(&cb, IR_LOAD_OP, &meta_ad, 1,
                               &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *has_meta = emit_word_bin(&cb, "cmp_ne_Word", meta_w, zero, i1_ty);
    irb_cond_br(&cb, has_meta, bb_fast, bb_slow);

    /* bb_fast: swift_allocObject + header. */
    irb_at(&cb, bb_fast);
    IrValue *meta_rp = irb_inst(&cb, IR_BUILTIN_OP, &meta_w, 1,
                                &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")},
                                &raw_ty, 1)->results[0];
    IrValue *elem_bytes = (stride == 1u)
        ? cnt_w
        : emit_word_bin(&cb, "mul_Word", cnt_w, emit_word_lit(&cb, stride), word_ty);
    IrValue *total_bytes = emit_word_bin(&cb, "add_Word", elem_bytes, emit_word_lit(&cb, 32), word_ty);
    uint64_t align_mask = (align > 8u) ? (uint64_t)(align - 1u) : 7u;
    IrValue *afref = irb_func_ref(&cb, alloc_fn);
    IrValue *obj_rp = irb_inst(&cb, IR_APPLY_OP,
                               (IrValue *[]){afref, meta_rp, total_bytes, emit_word_lit(&cb, align_mask)},
                               4, NULL, NULL, 0)->results[0];
    IrValue *obj_w = irb_inst(&cb, IR_BUILTIN_OP, &obj_rp, 1,
                              &(IrAttrs){.text = sv_from_cstr("ptrtoint_Word")},
                              &word_ty, 1)->results[0];
    IrValue *cnt_a = emit_dict_field_addr(&cb, obj_rp, 16, word_ty);
    (void)irb_inst(&cb, IR_STORE_OP, (IrValue *[]){cnt_w, cnt_a}, 2,
                   &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
    IrValue *cap_flags = emit_word_bin(&cb, "shl_Word", cnt_w, emit_word_lit(&cb, 1), word_ty);
    IrValue *cap_a = emit_dict_field_addr(&cb, obj_rp, 24, word_ty);
    (void)irb_inst(&cb, IR_STORE_OP, (IrValue *[]){cap_flags, cap_a}, 2,
                   &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
    IrValue *data_w = emit_word_bin(&cb, "add_Word", obj_w, emit_word_lit(&cb, 32), word_ty);
    IrValue *data_rp = irb_inst(&cb, IR_BUILTIN_OP, &data_w, 1,
                                &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")},
                                &raw_ty, 1)->results[0];

    if (stride == 1u) {
        irb_br(&cb, bb_memset, NULL, 0);
    } else {
        IrValue *is_ms = irb_inst(&cb, IR_BUILTIN_OP,
                                  (IrValue *[]){mode_byte, irb_int(&cb, i32_ty, 0)}, 2,
                                  &(IrAttrs){.text = sv_from_cstr("cmp_sge_Int32")},
                                  &i1_ty, 1)->results[0];
        irb_cond_br(&cb, is_ms, bb_memset, bb_loop_pre);
    }

    irb_at(&cb, bb_memset);
    IrValue *mfref = irb_func_ref(&cb, memset_fn);
    (void)irb_inst(&cb, IR_APPLY_OP,
                   (IrValue *[]){mfref, data_rp, mode_byte, elem_bytes},
                   4, NULL, NULL, 0);
    irb_br(&cb, bb_wrap, NULL, 0);

    if (stride != 1u) {
        irb_at(&cb, bb_loop_pre);
        IrValue *elem_val = irb_inst(&cb, IR_LOAD_OP, &val_ad, 1,
                                     &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
        IrValue *stride_w = emit_word_lit(&cb, stride);
        IrValue *one_w = emit_word_lit(&cb, 1);
        IrValue *idx = irb_param(&cb, bb_lp_hdr, word_ty, false, IR_NONE);
        irb_br(&cb, bb_lp_hdr, &zero, 1);

        irb_at(&cb, bb_lp_hdr);
        IrValue *cond = emit_word_bin(&cb, "cmp_ult_Word", idx, cnt_w, i1_ty);
        irb_cond_br(&cb, cond, bb_lp_body, bb_wrap);

        irb_at(&cb, bb_lp_body);
        IrValue *off = emit_word_bin(&cb, "mul_Word", idx, stride_w, word_ty);
        IrValue *rp_k = irb_inst(&cb, IR_INDEX_RAW_POINTER_OP,
                                 (IrValue *[]){data_rp, off}, 2, NULL, NULL, 0)->results[0];
        IrValue *ad_k = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &rp_k, 1,
                                 &(IrAttrs){.ty = elem_ty}, NULL, 0)->results[0];
        (void)irb_inst(&cb, IR_STORE_OP, (IrValue *[]){elem_val, ad_k}, 2,
                       &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
        IrValue *next = emit_word_bin(&cb, "add_Word", idx, one_w, word_ty);
        irb_br(&cb, bb_lp_hdr, &next, 1);
    }

    irb_at(&cb, bb_wrap);
    IrValue *slot = irb_inst(&cb, IR_ALLOC_STACK_OP, NULL, 0,
                             &(IrAttrs){.ty = arr_ty}, NULL, 0)->results[0];
    IrValue *slot_raw = emit_bridge_raw_addr(&cb, slot);
    if (!slot_raw) return NULL;
    IrValue *slot_rp = irb_inst(&cb, IR_ADDRESS_TO_POINTER_OP, &slot_raw, 1, NULL, NULL, 0)->results[0];
    IrValue *slot_wa = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &slot_rp, 1,
                                &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
    (void)irb_inst(&cb, IR_STORE_OP, (IrValue *[]){obj_w, slot_wa}, 2,
                   &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
    IrValue *f_arr = irb_inst(&cb, IR_LOAD_OP, &slot, 1,
                              &(IrAttrs){.flags = IR_F_TAKE}, NULL, 0)->results[0];
    (void)irb_inst(&cb, IR_DEALLOC_STACK_OP, &slot, 1, NULL, NULL, 0);
    irb_br(&cb, bb_join, &f_arr, 1);

    /* bb_slow: call original repeating:count: and cache isa if 0 < count <= max and native. */
    irb_at(&cb, bb_slow);
    IrValue *ofref = irb_func_ref(&cb, orig_callee);
    IrInst *sc = irb_inst(&cb, IR_APPLY_OP,
                          (IrValue *[]){ofref, val_ad, cnt_s, meta_arg},
                          4, &(IrAttrs){.flags = IR_F_IMPLICIT, .subs = orig_call->at.subs}, NULL, 0);
    IrValue *s_arr = sc->results[0];
    IrValue *s_bits = emit_array_raw_bits(&cb, s_arr);
    if (!s_bits) return NULL;
    IrValue *s_nonnat = emit_dict_nonnative_check(&cb, s_bits);
    IrValue *s_nat = emit_word_bin(&cb, "xor_Int1", s_nonnat,
                                   irb_inst(&cb, IR_INTEGER_LITERAL_OP, NULL, 0,
                                            &(IrAttrs){.ty = i1_ty, .text = sv_from_cstr("1")},
                                            NULL, 0)->results[0], i1_ty);
    IrValue *s_cache = emit_word_bin(&cb, "and_Int1", ok_cnt, s_nat, i1_ty);
    irb_cond_br(&cb, s_cache, bb_slow_store, bb_slow_join);

    irb_at(&cb, bb_slow_store);
    IrValue *s_obj_w = emit_word_bin(&cb, "and_Word", s_bits,
                                     emit_word_lit(&cb, SPEC_BRIDGE_ADDR_MASK), word_ty);
    IrValue *s_obj_rp = irb_inst(&cb, IR_BUILTIN_OP, &s_obj_w, 1,
                                 &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")},
                                 &raw_ty, 1)->results[0];
    IrValue *s_isa_a = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &s_obj_rp, 1,
                                &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
    IrValue *s_isa = irb_inst(&cb, IR_LOAD_OP, &s_isa_a, 1,
                              &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *g_ad2 = irb_global_addr(&cb, meta_g, false);
    (void)irb_inst(&cb, IR_STORE_OP, (IrValue *[]){s_isa, g_ad2}, 2,
                   &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
    irb_br(&cb, bb_slow_join, NULL, 0);

    irb_at(&cb, bb_slow_join);
    irb_br(&cb, bb_join, &s_arr, 1);

    irb_at(&cb, bb_join);
    irb_return(&cb, j_arr);

    ir_preds(h);
    if (!ir_verify_func(m, h)) return NULL;
    return h;
}

/* Fast-path `Array(repeating:count:)` ($sSa9repeating5countSayxGx_SitcfC) for
 * concrete trivial fixed-layout element types and runtime count by rewriting
 * each call site to a single shared private per-type helper using
 * swift_allocObject + memset (uniform-byte constant or stride-1 runtime value)
 * or a compact scalar fill loop, preserving empty-array singletons and
 * count < 0 traps. */
static bool try_specialize_repeating_array(IrModule *m, IrFunc *f, IrInst *call, Arena *arena,
                                           IrInst **slow_call_out) {
    (void)slow_call_out;
    if (!call || call->op != IR_APPLY_OP || call->operand_count != 4 || call->result_count != 1)
        return false;
    if (call->at.flags & IR_F_IMPLICIT) return false;
    if (f->generics != NULL) return false;
    const IrValue *cv = call->operands[0];
    if (!cv || !cv->def || cv->def->op != IR_FUNCTION_REF_OP || !cv->def->at.func ||
        !cv->def->at.func->symbol || strcmp(cv->def->at.func->symbol, k_sym_array_repeating) != 0)
        return false;
    if (!call->next) return false;

    IrValue *val_ad = call->operands[1];
    IrValue *cnt_s = call->operands[2];
    IrValue *meta_arg = call->operands[3];
    IrValue *res_arr = call->results[0];
    if (!val_ad || !val_ad->is_addr || !cnt_s || cnt_s->is_addr || !meta_arg ||
        !res_arr || res_arr->is_addr || res_arr->own != IR_OWNED)
        return false;

    const Ty *elem_ty = val_ad->ty;
    const Ty *arr_ty = res_arr->ty;
    const Ty *check_el = NULL;
    if (!is_swift_array(arr_ty, &check_el) || check_el != elem_ty) return false;
    if (!is_trivial_fixed_ty(m, elem_ty, NULL)) return false;
    if (is_trivial_ty(m, arr_ty, NULL)) return false;
    if (!can_extract_array_raw_bits(m, arr_ty)) return false;
    if (is_value_scope_pinned(m, f, res_arr)) return false;

    const Dcl *int_vf = find_swift_int_value_field(m->cx, cnt_s->ty);
    if (!int_vf) return false;
    const TlInfo *info = tl_info(m->cx, elem_ty, NULL);
    if (!info || !info->fixed || info->stride == 0 || info->stride > 64 || info->align > 16)
        return false;

    /* Avoid emitting a helper and __DATA isa-cache global for tiny constant-sized
     * arrays (<= 64 elements); swift_allocObject savings are negligible there. */
    uint64_t cnt_lit = 0;
    if (is_const_swift_int_val(cnt_s, &cnt_lit) && cnt_lit <= 64u)
        return false;

    const Ty *i32_ty = ty_builtin(m->cx, "Int32");
    if (!i32_ty) return false;

    uint8_t fill_byte = 0;
    bool use_const_memset = repeating_val_is_uniform_byte(call, val_ad, elem_ty,
                                                          info->stride, &fill_byte);
    if (!use_const_memset && info->stride == 1u) {
        /* Only take stride-1 runtime memset if we can extract the byte cleanly. */
        const Dcl *ed = elem_ty->kind == TY_NOMINAL ? ty_decl(elem_ty) : NULL;
        DclList ef = {0};
        if (!ed || !dcl_fields(m->cx, ed, &ef) || ef.count != 1) return false;
        const Ty *bt = ty_of_member(m->cx, elem_ty, ef.items[0], NULL);
        if (!bt || bt->kind != TY_BUILTIN ||
            (!sv_eq_cstr(bt->as.builtin, "Int1") && !sv_eq_cstr(bt->as.builtin, "Int8")))
            return false;
    }

    IrFunc *h = get_or_make_repeating_helper(m, call, elem_ty, arr_ty, cnt_s->ty, meta_arg->ty,
                                             int_vf, info->stride, info->align);
    if (!h) return false;

    /* Insert hfref + mode_byte immediately before `call` and rewrite call in place. */
    IrBlock *bb = call->block;
    IrInst *tail_first = call;
    IrInst *tail_last = bb->last;
    IrInst *before_call = call->prev;
    bb->last = before_call;
    if (before_call) before_call->next = NULL;
    else bb->first = NULL;
    tail_first->prev = NULL;

    IrB cb = {.m = m, .f = f, .block = bb, .loc = call->loc, .scope = call->scope};
    IrValue *hfref = irb_func_ref(&cb, h);
    IrValue *mb = NULL;
    if (use_const_memset) {
        mb = irb_int(&cb, i32_ty, (int64_t)fill_byte);
    } else if (info->stride == 1u) {
        IrValue *ev = irb_inst(&cb, IR_LOAD_OP, &val_ad, 1,
                               &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
        mb = emit_extract_byte_as_i32(&cb, ev);
        if (!mb) mb = irb_int(&cb, i32_ty, -1);
    } else {
        mb = irb_int(&cb, i32_ty, -1);
    }
    IrValue *new_call = irb_inst(&cb, IR_APPLY_OP,
                                 (IrValue *[]){hfref, val_ad, cnt_s, meta_arg, mb},
                                 5, &(IrAttrs){.flags = IR_F_IMPLICIT}, NULL, 0)->results[0];

    tail_first->prev = bb->last;
    if (bb->last) bb->last->next = tail_first;
    else bb->first = tail_first;
    bb->last = tail_last;

    replace_value_and_scopes(f, arena, res_arr, new_call);
    ir_remove(call);
    return true;
}

static bool is_concrete_std_int_spec(OneCx *cx, const Ty *ty, const GenSig *gen,
                                     const char **bi_name_out, bool *is_signed_out,
                                     const Dcl **val_field_out) {
    if (!cx || !ty || !ty_is(ty, TY_NOMINAL)) return false;
    const Dcl *d = ty_decl(ty);
    if (!d || d->kind != DCL_STRUCT || !d->parent || !sv_eq_cstr(d->parent->name, "Swift"))
        return false;
    const char *bi = NULL;
    bool is_signed = false;
    if (sv_eq_cstr(d->name, "Int") || sv_eq_cstr(d->name, "Int64"))      { bi = "Int64"; is_signed = true; }
    else if (sv_eq_cstr(d->name, "UInt") || sv_eq_cstr(d->name, "UInt64")) { bi = "Int64"; is_signed = false; }
    else if (sv_eq_cstr(d->name, "Int32"))  { bi = "Int32"; is_signed = true; }
    else if (sv_eq_cstr(d->name, "UInt32")) { bi = "Int32"; is_signed = false; }
    else if (sv_eq_cstr(d->name, "Int16"))  { bi = "Int16"; is_signed = true; }
    else if (sv_eq_cstr(d->name, "UInt16")) { bi = "Int16"; is_signed = false; }
    else if (sv_eq_cstr(d->name, "Int8"))   { bi = "Int8";  is_signed = true; }
    else if (sv_eq_cstr(d->name, "UInt8"))  { bi = "Int8";  is_signed = false; }
    else return false;
    DclList fl;
    if (!dcl_fields(cx, d, &fl) || fl.count != 1) return false;
    const Ty *bi_ty = ty_builtin(cx, bi);
    if (!bi_ty || ty_of_member(cx, ty, fl.items[0], gen) != bi_ty) return false;
    if (bi_name_out) *bi_name_out = bi;
    if (is_signed_out) *is_signed_out = is_signed;
    if (val_field_out) *val_field_out = fl.items[0];
    return true;
}

static bool find_int_range_fields(OneCx *cx, const GenSig *gen, const Ty *range_ty,
                                  const Ty **elem_out, const Dcl **lo_fld_out,
                                  const Dcl **hi_fld_out, uint32_t *lo_idx_out,
                                  uint32_t *hi_idx_out, bool *is_closed_out) {
    bool is_closed = false;
    if (is_swift_nominal(range_ty, "Range")) is_closed = false;
    else if (is_swift_nominal(range_ty, "ClosedRange")) is_closed = true;
    else return false;
    if (range_ty->as.nominal.arg_count != 1) return false;
    const Ty *elem_ty = range_ty->as.nominal.args[0];
    const Dcl *rdecl = ty_decl(range_ty);
    if (!rdecl || rdecl->kind != DCL_STRUCT) return false;
    DclList rf;
    if (!dcl_fields(cx, rdecl, &rf) || rf.count != 2) return false;
    const Dcl *lo_fld = NULL, *hi_fld = NULL;
    uint32_t lo_idx = 0, hi_idx = 0;
    for (uint32_t k = 0; k < 2; k++) {
        const Dcl *fld = rf.items[k];
        if (!fld) return false;
        if (ty_of_member(cx, range_ty, fld, gen) != elem_ty) return false;
        if (sv_eq_cstr(fld->name, "lowerBound")) { lo_fld = fld; lo_idx = k; }
        else if (sv_eq_cstr(fld->name, "upperBound")) { hi_fld = fld; hi_idx = k; }
    }
    if (!lo_fld || !hi_fld) return false;
    if (elem_out) *elem_out = elem_ty;
    if (lo_fld_out) *lo_fld_out = lo_fld;
    if (hi_fld_out) *hi_fld_out = hi_fld;
    if (lo_idx_out) *lo_idx_out = lo_idx;
    if (hi_idx_out) *hi_idx_out = hi_idx;
    if (is_closed_out) *is_closed_out = is_closed;
    return true;
}

/* Declaration-only fallback. A materialized template uses the general
 * specializer, including the bound's comparison witnesses. */
static bool try_lower_range_ctor(IrModule *m, IrFunc *f, IrInst *call) {
    if (!m || !f || !call || call->op != IR_APPLY_OP || call->result_count != 0) return false;
    uint32_t own = ir_own_operands(call);
    if (own < 4 || own > 5) return false;
    const IrValue *cv = call->operands[0];
    if (!cv || !cv->def || cv->def->op != IR_FUNCTION_REF_OP ||
        !cv->def->at.func || !cv->def->at.func->is_declaration || !cv->def->at.func->symbol)
        return false;
    const char *sym = cv->def->at.func->symbol;
    bool want_closed = false;
    if (strcmp(sym, "$sSLsE3zzloiySnyxGx_xtFZ") == 0) want_closed = false;
    else if (strcmp(sym, "$sSLsE3zzzoiySNyxGx_xtFZ") == 0) want_closed = true;
    else return false;

    IrValue *out_a = call->operands[1];
    IrValue *lo_a = call->operands[2];
    IrValue *hi_a = call->operands[3];
    if (!out_a->is_addr || !lo_a->is_addr || !hi_a->is_addr || lo_a->ty != hi_a->ty)
        return false;
    const Ty *elem_ty = NULL;
    const Dcl *lo_fld = NULL, *hi_fld = NULL, *val_fld = NULL;
    uint32_t lo_idx = 0, hi_idx = 0;
    bool is_closed = false;
    if (!find_int_range_fields(m->cx, f->generics, out_a->ty, &elem_ty,
                               &lo_fld, &hi_fld, &lo_idx, &hi_idx, &is_closed))
        return false;
    if (is_closed != want_closed || elem_ty != lo_a->ty) return false;

    const char *bi_name = NULL;
    bool is_signed = false;
    if (!is_concrete_std_int_spec(m->cx, elem_ty, f->generics, &bi_name, &is_signed, &val_fld))
        return false;
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    if (!i1_ty) return false;

    IrInst *lo_ld = ir_insert_before(call, IR_LOAD_OP, &lo_a, 1,
                                     &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
    IrInst *hi_ld = lo_ld ? ir_insert_before(call, IR_LOAD_OP, &hi_a, 1,
                                             &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0) : NULL;
    if (!hi_ld || !lo_ld->result_count || !hi_ld->result_count) return false;
    IrInst *lo_ex = ir_insert_before(call, IR_STRUCT_EXTRACT_OP, lo_ld->results, 1,
                                     &(IrAttrs){.decl = val_fld}, NULL, 0);
    IrInst *hi_ex = lo_ex ? ir_insert_before(call, IR_STRUCT_EXTRACT_OP, hi_ld->results, 1,
                                             &(IrAttrs){.decl = val_fld}, NULL, 0) : NULL;
    if (!hi_ex || !lo_ex->result_count || !hi_ex->result_count) return false;

    char cname[48];
    snprintf(cname, sizeof cname, "%s_%s", is_signed ? "cmp_sgt" : "cmp_ugt", bi_name);
    IrValue *cops[2] = {lo_ex->results[0], hi_ex->results[0]};
    IrInst *bad = ir_insert_before(call, IR_BUILTIN_OP, cops, 2,
                                   &(IrAttrs){.text = sv_from_cstr(cname)}, &i1_ty, 1);
    if (!bad || !bad->result_count) return false;
    (void)ir_insert_before(call, IR_COND_FAIL_OP, bad->results, 1,
                           &(IrAttrs){.text = sv_from_cstr("Range requires lowerBound <= upperBound")},
                           NULL, 0);

    IrValue *r_ops[2];
    r_ops[lo_idx] = lo_ld->results[0];
    r_ops[hi_idx] = hi_ld->results[0];
    IrInst *r_val = ir_insert_before(call, IR_STRUCT_OP, r_ops, 2,
                                     &(IrAttrs){.ty = out_a->ty}, NULL, 0);
    if (!r_val || !r_val->result_count) return false;
    IrValue *sops[2] = {r_val->results[0], out_a};
    (void)ir_insert_before(call, IR_STORE_OP, sops, 2,
                           &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
    ir_remove(call);
    return true;
}

static bool is_range_make_iter_callee(const IrInst *def) {
    if (!def) return false;
    if (def->op == IR_WITNESS_METHOD_OP)
        return def->at.decl && sv_eq_cstr(def->at.decl->name, "makeIterator");
    if (def->op == IR_FUNCTION_REF_OP && def->at.func && def->at.func->decl)
        return sv_eq_cstr(def->at.func->decl->name, "makeIterator");
    return false;
}

static bool get_optional_cases_of(IrModule *m, const Ty *opt_ty,
                                  const Dcl **some_out, const Dcl **none_out) {
    const Dcl *opt = ty_decl(opt_ty);
    DclList all;
    if (!opt || !dcl_cases(m->cx, opt, &all) || all.count != 2) return false;
    const Dcl *s = NULL, *n = NULL;
    for (uint32_t i = 0; i < 2; i++) {
        const DclParam *ps = NULL;
        uint32_t pc = 0;
        if (!dcl_params(m->cx, all.items[i], &ps, &pc)) return false;
        if (pc) s = all.items[i];
        else n = all.items[i];
    }
    if (!s || !n) return false;
    if (some_out) *some_out = s;
    if (none_out) *none_out = n;
    return true;
}

static bool try_specialize_range_iter(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m || !f || !f->blocks.count) return false;
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    if (!i1_ty) return false;

    bool any = false;
    for (uint32_t round = 0; round < 16u; round++) {
        bool did_one = false;
        for (uint32_t b = 0; b < f->blocks.count && !did_one; b++) {
            IrBlock *bb = f->blocks.items[b];
            for (IrInst *it_alloc = bb->first; it_alloc; it_alloc = it_alloc->next) {
                if (it_alloc->op != IR_ALLOC_STACK_OP || it_alloc->result_count != 1) continue;
                IrValue *it_v = it_alloc->results[0];
                const Ty *it_ty = it_v->ty;
                if (!is_swift_nominal(it_ty, "IndexingIterator") ||
                    it_ty->as.nominal.arg_count != 1)
                    continue;
                const Ty *range_ty = it_ty->as.nominal.args[0];
                const Ty *elem_ty = NULL;
                const Dcl *lo_fld = NULL, *hi_fld = NULL, *val_fld = NULL;
                uint32_t lo_idx = 0, hi_idx = 0;
                bool is_closed = false;
                if (!find_int_range_fields(m->cx, f->generics, range_ty, &elem_ty,
                                           &lo_fld, &hi_fld, &lo_idx, &hi_idx, &is_closed))
                    continue;
                (void)lo_idx;
                (void)hi_idx;
                const char *bi_name = NULL;
                bool is_signed = false;
                if (!is_concrete_std_int_spec(m->cx, elem_ty, f->generics,
                                              &bi_name, &is_signed, &val_fld))
                    continue;
                const Ty *bi_ty = ty_builtin(m->cx, bi_name);
                if (!bi_ty || !is_trivial_ty(m, it_ty, f->generics)) continue;

                IrInst *mk_call = NULL, *nx_call = NULL;
                ONE_VEC(IrInst *) destroys = {0};
                ONE_VEC(IrInst *) deallocs = {0};
                bool ok = true;
                for (uint32_t ub = 0; ub < f->blocks.count && ok; ub++) {
                    for (IrInst *u = f->blocks.items[ub]->first; u; u = u->next) {
                        for (uint32_t n = 0; n < u->operand_count; n++) {
                            if (u->operands[n] != it_v) continue;
                            if (u->op == IR_APPLY_OP && u->operand_count == 3 && n == 1 &&
                                u->operands[0]->def && is_range_make_iter_callee(u->operands[0]->def)) {
                                if (mk_call) { ok = false; break; }
                                mk_call = u;
                            } else if (u->op == IR_APPLY_OP && u->operand_count == 3 && n == 2 &&
                                       u->operands[0]->def &&
                                       is_indexing_iter_next_callee(u->operands[0]->def)) {
                                if (nx_call) { ok = false; break; }
                                nx_call = u;
                            } else if (u->op == IR_DESTROY_ADDR_OP && n == 0) {
                                *ONE_PUSH(arena, &destroys) = u;
                            } else if (u->op == IR_DEALLOC_STACK_OP && n == 0) {
                                *ONE_PUSH(arena, &deallocs) = u;
                            } else {
                                ok = false;
                                break;
                            }
                        }
                    }
                }
                if (!ok || !mk_call || !nx_call || !deallocs.count) continue;
                if (mk_call->result_count != 0 || nx_call->result_count != 0) continue;
                if (it_alloc->block != mk_call->block || !it_alloc->next) continue;
                if (mk_call->block == nx_call->block) continue;

                IrValue *range_src = mk_call->operands[2];
                IrValue *opt_out = nx_call->operands[1];
                const Ty *wrapped_ty = NULL;
                if (!range_src->is_addr || range_src->ty != range_ty) continue;
                if (!opt_out->is_addr || !is_swift_optional(opt_out->ty, &wrapped_ty) ||
                    wrapped_ty != elem_ty)
                    continue;

                /* Match the canonical loop-header pattern right after next(%opt_out, %it)
                 * (either inline in nx_call->block or in its sole zero-param successor):
                 *   %opt = load [trivial] %opt_out
                 *   [dealloc_stack %opt_out]
                 *   switch_enum %opt, case #Optional.some: some_bb[(%x)], case #Optional.none: none_bb
                 * Fusing it directly eliminates the Optional<T> alloc/store/load/switch
                 * completely and avoids splitting %opt_out across dealloc_stack. */
                ir_preds(f);
                IrBlock *sw_bb = NULL;
                IrInst *nx_br = NULL;
                IrInst *ld = NULL;
                if (nx_call->next && nx_call->next->op == IR_BR_OP &&
                    nx_call->next->at.succ_count == 1 && nx_call->next->operand_count == 0) {
                    IrBlock *cand = nx_call->next->at.succs[0].block;
                    if (cand && cand != nx_call->block && cand->preds.count == 1 &&
                        cand->params.count == 0 && cand->first) {
                        sw_bb = cand;
                        nx_br = nx_call->next;
                        ld = cand->first;
                    }
                } else {
                    sw_bb = nx_call->block;
                    ld = nx_call->next;
                }
                if (!ld || ld->op != IR_LOAD_OP || !(ld->at.flags & IR_F_TRIVIAL) ||
                    ld->operand_count != 1 || ld->operands[0] != opt_out ||
                    ld->result_count != 1 || ld->results[0]->uses != 1)
                    continue;
                IrInst *da = (ld->next && ld->next->op == IR_DEALLOC_STACK_OP &&
                              ld->next->operand_count == 1 && ld->next->operands[0] == opt_out)
                                 ? ld->next
                                 : NULL;
                IrInst *sw = da ? da->next : ld->next;
                if (!sw || sw->op != IR_SWITCH_ENUM_OP || sw->operand_count != 1 ||
                    sw->operands[0] != ld->results[0] || sw->at.succ_count != 2 || sw->next != NULL)
                    continue;
                if (!opt_out->def || opt_out->def->op != IR_ALLOC_STACK_OP ||
                    opt_out->def->block != nx_call->block ||
                    opt_out->uses != (da ? 3u : 2u))
                    continue;
                IrBlock *some_bb = NULL, *none_bb = NULL;
                const Dcl *some_case = NULL, *none_case = NULL;
                if (!get_optional_cases_of(m, opt_out->ty, &some_case, &none_case)) continue;
                for (uint32_t k = 0; k < 2; k++) {
                    if (sw->at.cases[k].is_default) continue;
                    if (sw->at.cases[k].decl == some_case) some_bb = sw->at.succs[k].block;
                    else if (sw->at.cases[k].decl == none_case) none_bb = sw->at.succs[k].block;
                }
                for (uint32_t k = 0; k < 2; k++) {
                    if (!sw->at.cases[k].is_default) continue;
                    if (!some_bb) some_bb = sw->at.succs[k].block;
                    else if (!none_bb) none_bb = sw->at.succs[k].block;
                }
                if (!some_bb || !none_bb) continue;
                uint32_t some_cnt = some_bb->params.count;
                uint32_t none_cnt = none_bb->params.count;
                if (some_cnt > 1 || none_cnt != 0) continue;
                if (some_bb == sw_bb || none_bb == sw_bb ||
                    some_bb == nx_call->block || none_bb == nx_call->block)
                    continue;

                IrDom *dom = ir_dom(f, arena);
                if (!dom || !ir_dominates(dom, mk_call->block, nx_call->block)) continue;
                bool d_ok = true;
                for (uint32_t k = 0; k < destroys.count; k++) {
                    if (!ir_dominates(dom, mk_call->block, destroys.items[k]->block)) {
                        d_ok = false;
                        break;
                    }
                }
                if (!d_ok) continue;

                IrInst *after_it = it_alloc->next;
                IrValue *s_cur = ir_insert_before(after_it, IR_ALLOC_STACK_OP, NULL, 0,
                                                  &(IrAttrs){.ty = bi_ty}, NULL, 0)->results[0];
                IrValue *s_end = ir_insert_before(after_it, IR_ALLOC_STACK_OP, NULL, 0,
                                                  &(IrAttrs){.ty = bi_ty}, NULL, 0)->results[0];
                IrValue *s_done = is_closed
                    ? ir_insert_before(after_it, IR_ALLOC_STACK_OP, NULL, 0,
                                       &(IrAttrs){.ty = i1_ty}, NULL, 0)->results[0]
                    : NULL;
                for (uint32_t k = 0; k < deallocs.count; k++) {
                    IrInst *it_da = deallocs.items[k];
                    if (s_done) ir_insert_before(it_da, IR_DEALLOC_STACK_OP, &s_done, 1, NULL, NULL, 0);
                    ir_insert_before(it_da, IR_DEALLOC_STACK_OP, &s_end, 1, NULL, NULL, 0);
                    ir_insert_before(it_da, IR_DEALLOC_STACK_OP, &s_cur, 1, NULL, NULL, 0);
                }

                char cmp_lt[48], cmp_gt[48], cmp_eq[48], add_nm[48];
                snprintf(cmp_lt, sizeof cmp_lt, "%s_%s", is_signed ? "cmp_slt" : "cmp_ult", bi_name);
                snprintf(cmp_gt, sizeof cmp_gt, "%s_%s", is_signed ? "cmp_sgt" : "cmp_ugt", bi_name);
                snprintf(cmp_eq, sizeof cmp_eq, "cmp_eq_%s", bi_name);
                snprintf(add_nm, sizeof add_nm, "add_%s", bi_name);

                /* Rewrite next(%opt_out, %it) + load + [dealloc] + switch_enum directly. */
                {
                    IrBlock *n_bb = nx_call->block;
                    IrB cb = {.m = m, .f = f, .block = n_bb, .loc = nx_call->loc, .scope = nx_call->scope};
                    IrInst *opt_alloc = opt_out->def;
                    ir_remove(sw);
                    if (da) ir_remove(da);
                    ir_remove(ld);
                    if (nx_br) ir_remove(nx_br);
                    ir_remove(nx_call);
                    ir_remove(opt_alloc);
                    if (sw_bb != n_bb) {
                        for (uint32_t k = 0; k < f->blocks.count; k++) {
                            if (f->blocks.items[k] == sw_bb) {
                                for (uint32_t j = k + 1; j < f->blocks.count; j++)
                                    f->blocks.items[j - 1] = f->blocks.items[j];
                                f->blocks.count--;
                                break;
                            }
                        }
                    }

                    if (!is_closed) {
                        IrBlock *n_some = irb_block(&cb);
                        irb_at(&cb, n_bb);
                        IrValue *cur = irb_inst(&cb, IR_LOAD_OP, &s_cur, 1,
                                                &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
                        IrValue *end = irb_inst(&cb, IR_LOAD_OP, &s_end, 1,
                                                &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
                        IrValue *has_more = irb_inst(&cb, IR_BUILTIN_OP, (IrValue *[]){cur, end}, 2,
                                                     &(IrAttrs){.text = sv_from_cstr(cmp_lt)},
                                                     &i1_ty, 1)->results[0];
                        irb_cond_br(&cb, has_more, n_some, none_bb);

                        irb_at(&cb, n_some);
                        IrValue *one = irb_inst(&cb, IR_INTEGER_LITERAL_OP, NULL, 0,
                                                &(IrAttrs){.ty = bi_ty, .text = sv_from_cstr("1")},
                                                NULL, 0)->results[0];
                        IrValue *nxt = irb_inst(&cb, IR_BUILTIN_OP, (IrValue *[]){cur, one}, 2,
                                                &(IrAttrs){.text = sv_from_cstr(add_nm)},
                                                &bi_ty, 1)->results[0];
                        irb_inst(&cb, IR_STORE_OP, (IrValue *[]){nxt, s_cur}, 2,
                                 &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                        if (some_cnt == 1) {
                            IrValue *cur_s = irb_inst(&cb, IR_STRUCT_OP, &cur, 1,
                                                      &(IrAttrs){.ty = elem_ty}, NULL, 0)->results[0];
                            irb_br(&cb, some_bb, &cur_s, 1);
                        } else {
                            irb_br(&cb, some_bb, NULL, 0);
                        }
                    } else {
                        IrBlock *n_check = irb_block(&cb);

                        irb_at(&cb, n_bb);
                        IrValue *done = irb_inst(&cb, IR_LOAD_OP, &s_done, 1,
                                                 &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
                        irb_cond_br(&cb, done, none_bb, n_check);

                        /* Only reachable when done == 0, so is_last == (cur == end) is the exact
                         * next done flag. Wrapping add(cur, 1) is safe even at MAX because done == 1
                         * prevents s_cur from ever being read again. */
                        irb_at(&cb, n_check);
                        IrValue *cur = irb_inst(&cb, IR_LOAD_OP, &s_cur, 1,
                                                &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
                        IrValue *end = irb_inst(&cb, IR_LOAD_OP, &s_end, 1,
                                                &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
                        IrValue *is_last = irb_inst(&cb, IR_BUILTIN_OP, (IrValue *[]){cur, end}, 2,
                                                    &(IrAttrs){.text = sv_from_cstr(cmp_eq)},
                                                    &i1_ty, 1)->results[0];
                        irb_inst(&cb, IR_STORE_OP, (IrValue *[]){is_last, s_done}, 2,
                                 &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                        IrValue *one = irb_inst(&cb, IR_INTEGER_LITERAL_OP, NULL, 0,
                                                &(IrAttrs){.ty = bi_ty, .text = sv_from_cstr("1")},
                                                NULL, 0)->results[0];
                        IrValue *nxt = irb_inst(&cb, IR_BUILTIN_OP, (IrValue *[]){cur, one}, 2,
                                                &(IrAttrs){.text = sv_from_cstr(add_nm)},
                                                &bi_ty, 1)->results[0];
                        irb_inst(&cb, IR_STORE_OP, (IrValue *[]){nxt, s_cur}, 2,
                                 &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                        if (some_cnt == 1) {
                            IrValue *cur_s = irb_inst(&cb, IR_STRUCT_OP, &cur, 1,
                                                      &(IrAttrs){.ty = elem_ty}, NULL, 0)->results[0];
                            irb_br(&cb, some_bb, &cur_s, 1);
                        } else {
                            irb_br(&cb, some_bb, NULL, 0);
                        }
                    }
                }

                /* Rewrite makeIterator(%it, %range_src) in place. */
                IrValue *lo_a = ir_insert_before(mk_call, IR_STRUCT_ELEMENT_ADDR_OP, &range_src, 1,
                                                 &(IrAttrs){.decl = lo_fld}, NULL, 0)->results[0];
                IrValue *hi_a = ir_insert_before(mk_call, IR_STRUCT_ELEMENT_ADDR_OP, &range_src, 1,
                                                 &(IrAttrs){.decl = hi_fld}, NULL, 0)->results[0];
                IrValue *lo_s = ir_insert_before(mk_call, IR_LOAD_OP, &lo_a, 1,
                                                 &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
                IrValue *hi_s = ir_insert_before(mk_call, IR_LOAD_OP, &hi_a, 1,
                                                 &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
                IrValue *lo_b = ir_insert_before(mk_call, IR_STRUCT_EXTRACT_OP, &lo_s, 1,
                                                 &(IrAttrs){.decl = val_fld}, NULL, 0)->results[0];
                IrValue *hi_b = ir_insert_before(mk_call, IR_STRUCT_EXTRACT_OP, &hi_s, 1,
                                                 &(IrAttrs){.decl = val_fld}, NULL, 0)->results[0];
                ir_insert_before(mk_call, IR_STORE_OP, (IrValue *[]){lo_b, s_cur}, 2,
                                 &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                ir_insert_before(mk_call, IR_STORE_OP, (IrValue *[]){hi_b, s_end}, 2,
                                 &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                if (s_done) {
                    IrValue *empty = ir_insert_before(mk_call, IR_BUILTIN_OP, (IrValue *[]){lo_b, hi_b}, 2,
                                                      &(IrAttrs){.text = sv_from_cstr(cmp_gt)},
                                                      &i1_ty, 1)->results[0];
                    ir_insert_before(mk_call, IR_STORE_OP, (IrValue *[]){empty, s_done}, 2,
                                     &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                }
                ir_remove(mk_call);
                for (uint32_t k = 0; k < destroys.count; k++) ir_remove(destroys.items[k]);
                ir_preds(f);
                did_one = true;
                any = true;
                break;
            }
        }
        if (!did_one) break;
    }
    return any;
}

static bool is_concrete_std_fp_spec(OneCx *cx, const Ty *ty, const GenSig *gen,
                                    const char **bi_name_out, const Dcl **val_field_out) {
    if (!cx || !ty || !ty_is(ty, TY_NOMINAL)) return false;
    const Dcl *d = ty_decl(ty);
    if (!d || d->kind != DCL_STRUCT || !d->parent || !sv_eq_cstr(d->parent->name, "Swift"))
        return false;
    const char *bi = NULL;
    if (sv_eq_cstr(d->name, "Double")) bi = "FPIEEE64";
    else if (sv_eq_cstr(d->name, "Float")) bi = "FPIEEE32";
    else return false;
    DclList fl;
    if (!dcl_fields(cx, d, &fl) || fl.count != 1) return false;
    const Ty *bi_ty = ty_builtin(cx, bi);
    if (!bi_ty || ty_of_member(cx, ty, fl.items[0], gen) != bi_ty) return false;
    if (bi_name_out) *bi_name_out = bi;
    if (val_field_out) *val_field_out = fl.items[0];
    return true;
}

/* Lower Swift.min(_:_:) and Swift.max(_:_:) for concrete ints and Float/Double.
 * Exact Swift tie-breaking and IEEE-754 NaN / signed-zero semantics:
 *   min(x, y) := (y < x) ? y : x
 *   max(x, y) := (y >= x) ? y : x */
static bool try_lower_minmax(IrModule *m, IrFunc *f, IrInst *call) {
    if (!m || !f || !call || call->op != IR_APPLY_OP || call->result_count != 0) return false;
    uint32_t own = ir_own_operands(call);
    if (own != 4) return false;
    const IrValue *cv = call->operands[0];
    if (!cv || !cv->def || cv->def->op != IR_FUNCTION_REF_OP ||
        !cv->def->at.func || !cv->def->at.func->is_declaration || !cv->def->at.func->symbol)
        return false;
    const char *sym = cv->def->at.func->symbol;
    bool is_min = false;
    if (strcmp(sym, "$ss3minyxx_xtSLRzlF") == 0) is_min = true;
    else if (strcmp(sym, "$ss3maxyxx_xtSLRzlF") == 0) is_min = false;
    else return false;

    IrValue *out_a = call->operands[1];
    IrValue *x_a = call->operands[2];
    IrValue *y_a = call->operands[3];
    if (!out_a->is_addr || !x_a->is_addr || !y_a->is_addr) return false;
    const Ty *elem_ty = out_a->ty;
    if (x_a->ty != elem_ty || y_a->ty != elem_ty) return false;

    const char *bi_name = NULL;
    bool is_signed = false;
    bool is_fp = false;
    const Dcl *val_fld = NULL;
    if (is_concrete_std_fp_spec(m->cx, elem_ty, f->generics, &bi_name, &val_fld)) {
        is_fp = true;
    } else if (!is_concrete_std_int_spec(m->cx, elem_ty, f->generics, &bi_name, &is_signed, &val_fld)) {
        return false;
    }
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    if (!i1_ty) return false;

    /* Load both operands before storing to out_a so out_a == x_a / y_a stays exact. */
    IrInst *x_ld = ir_insert_before(call, IR_LOAD_OP, &x_a, 1,
                                    &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
    IrInst *y_ld = x_ld ? ir_insert_before(call, IR_LOAD_OP, &y_a, 1,
                                           &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0) : NULL;
    if (!y_ld || !x_ld->result_count || !y_ld->result_count) return false;
    IrInst *x_ex = ir_insert_before(call, IR_STRUCT_EXTRACT_OP, x_ld->results, 1,
                                    &(IrAttrs){.decl = val_fld}, NULL, 0);
    IrInst *y_ex = x_ex ? ir_insert_before(call, IR_STRUCT_EXTRACT_OP, y_ld->results, 1,
                                           &(IrAttrs){.decl = val_fld}, NULL, 0) : NULL;
    if (!y_ex || !x_ex->result_count || !y_ex->result_count) return false;

    char cname[48];
    const char *pred = is_fp ? (is_min ? "fcmp_olt" : "fcmp_oge")
                             : (is_min ? (is_signed ? "cmp_slt" : "cmp_ult")
                                       : (is_signed ? "cmp_sge" : "cmp_uge"));
    snprintf(cname, sizeof cname, "%s_%s", pred, bi_name);
    IrValue *cops[2] = {y_ex->results[0], x_ex->results[0]};
    IrInst *take_y = ir_insert_before(call, IR_BUILTIN_OP, cops, 2,
                                      &(IrAttrs){.text = sv_from_cstr(cname)}, &i1_ty, 1);
    if (!take_y || !take_y->result_count) return false;

    IrBlock *head_bb = call->block;
    IrB cb = {.m = m, .f = f, .block = head_bb, .loc = call->loc, .scope = call->scope};
    IrBlock *cont_bb = irb_block(&cb);
    IrBlock *pick_y_bb = irb_block(&cb);
    IrBlock *pick_x_bb = irb_block(&cb);
    IrValue *res_p = irb_param(&cb, cont_bb, elem_ty, false, IR_NONE);
    split_block_after(f, call, cont_bb);

    if (cont_bb->first) {
        IrValue *sops[2] = {res_p, out_a};
        (void)ir_insert_before(cont_bb->first, IR_STORE_OP, sops, 2,
                               &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
    } else {
        irb_at(&cb, cont_bb);
        IrValue *sops[2] = {res_p, out_a};
        (void)irb_inst(&cb, IR_STORE_OP, sops, 2, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
    }

    irb_at(&cb, head_bb);
    irb_cond_br(&cb, take_y->results[0], pick_y_bb, pick_x_bb);
    irb_at(&cb, pick_y_bb);
    irb_br(&cb, cont_bb, y_ld->results, 1);
    irb_at(&cb, pick_x_bb);
    irb_br(&cb, cont_bb, x_ld->results, 1);

    for (uint32_t n = 0; n < call->operand_count; n++) call->operands[n]->uses--;
    ir_preds(f);
    return true;
}

static bool is_array_indices_callee(const IrInst *cdef) {
    if (!cdef) return false;
    if (cdef->op == IR_FUNCTION_REF_OP && cdef->at.func && cdef->at.func->symbol) {
        const char *sym = cdef->at.func->symbol;
        return strcmp(sym, "$sSksSx5IndexRpzSnyABG7IndicesRtzSiAA_6StrideRTzrlE7indicesACvg") == 0 ||
               strcmp(sym, "$sSl7indices7IndicesQzvg") == 0 ||
               strcmp(sym, "$sSa7indicesSnySiGvg") == 0;
    }
    if (cdef->op == IR_WITNESS_METHOD_OP && cdef->at.decl &&
        sv_eq_cstr(cdef->at.decl->name, "indices")) {
        const Dcl *p = cdef->at.decl->parent;
        if (p && p->kind == DCL_VAR && sv_eq_cstr(p->name, "indices")) p = p->parent;
        return p && p->parent && sv_eq_cstr(p->parent->name, "Swift") &&
               (sv_eq_cstr(p->name, "Collection") || sv_eq_cstr(p->name, "RandomAccessCollection"));
    }
    return false;
}

static IrFunc *get_or_make_array_count(IrModule *m, const Ty *arr_ty, const Ty *int_ty) {
    static const char *const k_sym_arr_count = "$sSa5countSivg";
    IrFunc *fn = ir_find_func(m, k_sym_arr_count);
    if (fn && fn->sig && fn->sig->param_count == 1 && fn->sig->result_count == 1 &&
        fn->sig->generics && fn->sig->generics->param_count == 1) {
        return fn;
    }
    const Dcl *arr_dcl = ty_decl(arr_ty);
    if (!arr_dcl || !int_ty) return NULL;
    uint32_t dc = 1;
    GenParam gp = {0};
    const GenSig *gsig = ty_sig(m->cx, &dc, 1, &gp, NULL, 0);
    if (!gsig) return NULL;
    const Ty *p0 = ty_param(m->cx, 0, 0, false);
    const Ty *arr_p = ty_nominal(m->cx, arr_dcl, &p0, 1);
    IrSlotTy param = {.ty = arr_p, .conv = IR_IN_GUARANTEED};
    IrSlotTy result = {.ty = int_ty, .conv = IR_OUT_TRIVIAL};
    IrSig s = {
        .rep = IR_REP_METHOD, .generics = gsig,
        .params = &param, .param_count = 1,
        .results = &result, .result_count = 1,
    };
    const IrSig *sig = ir_sig(m->cx, &s);
    if (!sig) return NULL;
    return ir_func(m, k_sym_arr_count, IR_EXTERNAL, sig, NULL);
}

/* Lower Array<T>.indices to Range<Int>(0, count) on native storage (bridged slow path calls Array.count). */
static bool try_lower_array_indices(IrModule *m, IrFunc *f, IrInst *call, IrInst **slow_call_out) {
    if (!m || !f || !call || call->op != IR_APPLY_OP) return false;
    uint32_t own = ir_own_operands(call);
    if (own != call->operand_count) return false;
    const IrValue *cv = call->operands[0];
    if (!cv || !cv->def || !is_array_indices_callee(cv->def)) return false;

    bool is_indirect = false;
    IrValue *out_a = NULL;
    IrValue *arr_v = NULL;
    const Ty *range_ty = NULL;
    if (call->result_count == 0 && own == 3) {
        is_indirect = true;
        out_a = call->operands[1];
        arr_v = call->operands[2];
        if (!out_a->is_addr) return false;
        range_ty = out_a->ty;
    } else if (call->result_count == 1 && own == 2) {
        if (call->results[0]->is_addr || call->results[0]->own != IR_NONE) return false;
        if (is_value_scope_pinned(m, f, call->results[0])) return false;
        arr_v = call->operands[1];
        range_ty = call->results[0]->ty;
    } else {
        return false;
    }

    const Ty *elem_ty = NULL;
    if (!is_swift_array(arr_v->ty, &elem_ty)) return false;
    if (!arr_v->is_addr && !can_extract_array_raw_bits(m, arr_v->ty)) return false;

    const Ty *idx_ty = NULL;
    const Dcl *lo_fld = NULL, *hi_fld = NULL, *val_fld = NULL;
    uint32_t lo_idx = 0, hi_idx = 0;
    bool is_closed = false;
    if (!find_int_range_fields(m->cx, f->generics, range_ty, &idx_ty,
                               &lo_fld, &hi_fld, &lo_idx, &hi_idx, &is_closed))
        return false;
    if (is_closed || !is_swift_nominal(idx_ty, "Int")) return false;
    const char *bi_name = NULL;
    bool is_signed = false;
    if (!is_concrete_std_int_spec(m->cx, idx_ty, f->generics, &bi_name, &is_signed, &val_fld))
        return false;
    const Ty *word_ty = ty_builtin(m->cx, "Word");
    const Ty *raw_ty = ty_builtin(m->cx, "RawPointer");
    const Ty *i64_ty = ty_builtin(m->cx, "Int64");
    if (!word_ty || !raw_ty || !i64_ty || strcmp(bi_name, "Int64") != 0) return false;

    IrFunc *cnt_fn = get_or_make_array_count(m, arr_v->ty, idx_ty);
    if (!cnt_fn || !cnt_fn->sig || !cnt_fn->sig->generics) return false;
    const Substs *cnt_subs = ty_substs(m->cx, cnt_fn->sig->generics, &elem_ty, f->generics);
    if (!cnt_subs) return false;

    IrBlock *head_bb = call->block;
    IrB cb = {.m = m, .f = f, .block = head_bb, .loc = call->loc, .scope = call->scope};
    IrBlock *fast_bb = irb_block(&cb);
    IrBlock *slow_bb = irb_block(&cb);
    IrBlock *cont_bb = irb_block(&cb);
    IrValue *join_res = is_indirect ? NULL : irb_param(&cb, cont_bb, range_ty, false, IR_NONE);
    if (!is_indirect) {
        IrValue *orig_res = call->results[0];
        uint32_t vc = f->value_count;
        IrValue **by = ONE_NEW_N(m->cx->arena, IrValue *, vc ? vc : 1);
        by[orig_res->id] = join_res;
        ir_replace_uses(f, by);
    }
    split_block_after(f, call, cont_bb);

    irb_at(&cb, head_bb);
    IrValue *bits = NULL;
    if (arr_v->is_addr) {
        IrValue *ap = irb_inst(&cb, IR_ADDRESS_TO_POINTER_OP, &arr_v, 1, NULL, NULL, 0)->results[0];
        IrValue *wa = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &ap, 1,
                               &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
        bits = irb_inst(&cb, IR_LOAD_OP, &wa, 1, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    } else {
        bits = emit_array_raw_bits(&cb, arr_v);
    }
    if (!bits) return false;
    IrValue *nonnative = emit_is_nonnative_check(&cb, bits);
    irb_cond_br(&cb, nonnative, slow_bb, fast_bb);

    irb_at(&cb, fast_bb);
    IrValue *addr_w = emit_word_bin(&cb, "and_Word", bits,
                                    emit_word_lit(&cb, SPEC_BRIDGE_ADDR_MASK), word_ty);
    IrValue *base_p = irb_inst(&cb, IR_BUILTIN_OP, &addr_w, 1,
                               &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")},
                               &raw_ty, 1)->results[0];
    IrValue *cnt_rp = irb_inst(&cb, IR_INDEX_RAW_POINTER_OP,
                               (IrValue *[]){base_p, emit_word_lit(&cb, (uint64_t)SPEC_ARRAY_COUNT_OFFSET)},
                               2, NULL, NULL, 0)->results[0];
    IrValue *cnt_a = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &cnt_rp, 1,
                              &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
    IrValue *cnt_w = irb_inst(&cb, IR_LOAD_OP, &cnt_a, 1,
                              &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *cnt_i64 = irb_inst(&cb, IR_BUILTIN_OP, &cnt_w, 1,
                                &(IrAttrs){.text = sv_from_cstr("zextOrBitCast_Word_Int64")},
                                &i64_ty, 1)->results[0];
    IrValue *zero_i64 = irb_inst(&cb, IR_INTEGER_LITERAL_OP, NULL, 0,
                                 &(IrAttrs){.ty = i64_ty, .text = sv_from_cstr("0")},
                                 NULL, 0)->results[0];
    IrValue *lo_v = irb_inst(&cb, IR_STRUCT_OP, &zero_i64, 1,
                             &(IrAttrs){.ty = idx_ty}, NULL, 0)->results[0];
    IrValue *hi_v = irb_inst(&cb, IR_STRUCT_OP, &cnt_i64, 1,
                             &(IrAttrs){.ty = idx_ty}, NULL, 0)->results[0];
    IrValue *r_ops[2];
    r_ops[lo_idx] = lo_v;
    r_ops[hi_idx] = hi_v;
    IrValue *fast_r = irb_inst(&cb, IR_STRUCT_OP, r_ops, 2,
                               &(IrAttrs){.ty = range_ty}, NULL, 0)->results[0];
    if (is_indirect) {
        irb_inst(&cb, IR_STORE_OP, (IrValue *[]){fast_r, out_a}, 2,
                 &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
        irb_br(&cb, cont_bb, NULL, 0);
    } else {
        irb_br(&cb, cont_bb, &fast_r, 1);
    }

    irb_at(&cb, slow_bb);
    IrValue *slow_arr = arr_v;
    bool need_destroy = false;
    if (arr_v->is_addr) {
        bool arr_trivial = is_trivial_ty(m, arr_v->ty, f->generics);
        slow_arr = irb_inst(&cb, IR_LOAD_OP, &arr_v, 1,
                            &(IrAttrs){.flags = arr_trivial ? IR_F_TRIVIAL : IR_F_COPY},
                            NULL, 0)->results[0];
        need_destroy = !arr_trivial;
    }
    IrValue *cnt_ref = irb_func_ref(&cb, cnt_fn);
    IrInst *slow_nc = irb_inst(&cb, IR_APPLY_OP, (IrValue *[]){cnt_ref, slow_arr}, 2,
                               &(IrAttrs){.subs = cnt_subs}, NULL, 0);
    if (!slow_nc || slow_nc->result_count != 1) return false;
    if (need_destroy) irb_inst(&cb, IR_DESTROY_VALUE_OP, &slow_arr, 1, NULL, NULL, 0);
    IrValue *s_zero_i64 = irb_inst(&cb, IR_INTEGER_LITERAL_OP, NULL, 0,
                                   &(IrAttrs){.ty = i64_ty, .text = sv_from_cstr("0")},
                                   NULL, 0)->results[0];
    IrValue *s_lo_v = irb_inst(&cb, IR_STRUCT_OP, &s_zero_i64, 1,
                               &(IrAttrs){.ty = idx_ty}, NULL, 0)->results[0];
    IrValue *s_ops[2];
    s_ops[lo_idx] = s_lo_v;
    s_ops[hi_idx] = slow_nc->results[0];
    IrValue *slow_r = irb_inst(&cb, IR_STRUCT_OP, s_ops, 2,
                               &(IrAttrs){.ty = range_ty}, NULL, 0)->results[0];
    if (slow_call_out) *slow_call_out = slow_nc;
    if (is_indirect) {
        irb_inst(&cb, IR_STORE_OP, (IrValue *[]){slow_r, out_a}, 2,
                 &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
        irb_br(&cb, cont_bb, NULL, 0);
    } else {
        irb_br(&cb, cont_bb, &slow_r, 1);
    }

    for (uint32_t n = 0; n < call->operand_count; n++) call->operands[n]->uses--;
    ir_preds(f);
    return true;
}

static bool find_int_stride_fields(OneCx *cx, const GenSig *gen, const Ty *stride_ty,
                                   const Ty **elem_out, const Ty **step_out,
                                   const Dcl **start_fld_out,
                                   const Dcl **end_fld_out, const Dcl **step_fld_out,
                                   uint32_t *start_idx_out, uint32_t *end_idx_out,
                                   uint32_t *step_idx_out, bool *is_through_out) {
    bool is_through = false;
    if (is_swift_nominal(stride_ty, "StrideTo")) is_through = false;
    else if (is_swift_nominal(stride_ty, "StrideThrough")) is_through = true;
    else return false;
    if (stride_ty->as.nominal.arg_count != 1) return false;
    const Ty *elem_ty = stride_ty->as.nominal.args[0];
    const Dcl *sdecl = ty_decl(stride_ty);
    if (!sdecl || sdecl->kind != DCL_STRUCT) return false;
    DclList sf;
    if (!dcl_fields(cx, sdecl, &sf) || sf.count != 3) return false;
    const Dcl *start_fld = NULL, *end_fld = NULL, *step_fld = NULL;
    const Ty *step_ty = NULL;
    uint32_t start_idx = 0, end_idx = 0, step_idx = 0;
    for (uint32_t k = 0; k < 3; k++) {
        const Dcl *fld = sf.items[k];
        if (!fld) return false;
        const Ty *ft = ty_of_member(cx, stride_ty, fld, gen);
        if (sv_eq_cstr(fld->name, "_start")) {
            if (ft != elem_ty) return false;
            start_fld = fld; start_idx = k;
        } else if (sv_eq_cstr(fld->name, "_end")) {
            if (ft != elem_ty) return false;
            end_fld = fld; end_idx = k;
        } else if (sv_eq_cstr(fld->name, "_stride")) {
            bool ok_step = (ft == elem_ty) ||
                           (is_swift_nominal(elem_ty, "Int64") && is_swift_nominal(ft, "Int"));
            if (!ok_step) return false;
            step_fld = fld; step_idx = k; step_ty = ft;
        } else {
            return false;
        }
    }
    if (!start_fld || !end_fld || !step_fld || !step_ty) return false;
    if (elem_out) *elem_out = elem_ty;
    if (step_out) *step_out = step_ty;
    if (start_fld_out) *start_fld_out = start_fld;
    if (end_fld_out) *end_fld_out = end_fld;
    if (step_fld_out) *step_fld_out = step_fld;
    if (start_idx_out) *start_idx_out = start_idx;
    if (end_idx_out) *end_idx_out = end_idx;
    if (step_idx_out) *step_idx_out = step_idx;
    if (is_through_out) *is_through_out = is_through;
    return true;
}

static bool try_lower_stride_ctor(IrModule *m, IrFunc *f, IrInst *call) {
    if (!m || !f || !call || call->op != IR_APPLY_OP || call->result_count != 0) return false;
    uint32_t own = ir_own_operands(call);
    if (own != 5 && own != 6) return false;
    const IrValue *cv = call->operands[0];
    if (!cv || !cv->def || cv->def->op != IR_FUNCTION_REF_OP ||
        !cv->def->at.func || !cv->def->at.func->symbol)
        return false;
    const char *sym = cv->def->at.func->symbol;
    bool want_through = false;
    if (strcmp(sym, "$ss6stride4from2to2bys8StrideToVyxGx_x0E0QztSxRzlF") == 0) want_through = false;
    else if (strcmp(sym, "$ss6stride4from7through2bys13StrideThroughVyxGx_x0E0QztSxRzlF") == 0) want_through = true;
    else return false;

    IrValue *out_a = call->operands[1];
    IrValue *start_a = call->operands[2];
    IrValue *end_a = call->operands[3];
    IrValue *step_a = call->operands[4];
    if (!out_a->is_addr || !start_a->is_addr || !end_a->is_addr || !step_a->is_addr) return false;
    const Ty *elem_ty = NULL, *step_ty = NULL;
    const Dcl *start_fld = NULL, *end_fld = NULL, *step_fld = NULL, *val_fld = NULL, *step_val_fld = NULL;
    uint32_t start_idx = 0, end_idx = 0, step_idx = 0;
    bool is_through = false;
    if (!find_int_stride_fields(m->cx, f->generics, out_a->ty, &elem_ty, &step_ty,
                                &start_fld, &end_fld, &step_fld,
                                &start_idx, &end_idx, &step_idx, &is_through))
        return false;
    if (is_through != want_through || start_a->ty != elem_ty ||
        end_a->ty != elem_ty || step_a->ty != step_ty)
        return false;
    const char *bi_name = NULL, *step_bi_name = NULL;
    bool is_signed = false, step_signed = false;
    if (!is_concrete_std_int_spec(m->cx, elem_ty, f->generics, &bi_name, &is_signed, &val_fld) ||
        !is_signed)
        return false;
    if (!is_concrete_std_int_spec(m->cx, step_ty, f->generics, &step_bi_name, &step_signed, &step_val_fld) ||
        !step_signed || strcmp(bi_name, step_bi_name) != 0)
        return false;
    const Ty *bi_ty = ty_builtin(m->cx, bi_name);
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    if (!bi_ty || !i1_ty) return false;

    IrInst *st_ld = ir_insert_before(call, IR_LOAD_OP, &start_a, 1,
                                     &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
    IrInst *en_ld = st_ld ? ir_insert_before(call, IR_LOAD_OP, &end_a, 1,
                                             &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0) : NULL;
    IrInst *by_ld = en_ld ? ir_insert_before(call, IR_LOAD_OP, &step_a, 1,
                                             &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0) : NULL;
    if (!by_ld || !st_ld->result_count || !en_ld->result_count || !by_ld->result_count) return false;
    IrInst *by_ex = ir_insert_before(call, IR_STRUCT_EXTRACT_OP, by_ld->results, 1,
                                     &(IrAttrs){.decl = step_val_fld}, NULL, 0);
    IrInst *zero = by_ex ? ir_insert_before(call, IR_INTEGER_LITERAL_OP, NULL, 0,
                                            &(IrAttrs){.ty = bi_ty, .text = sv_from_cstr("0")},
                                            NULL, 0) : NULL;
    if (!zero || !by_ex->result_count || !zero->result_count) return false;
    char cname[48];
    snprintf(cname, sizeof cname, "cmp_eq_%s", bi_name);
    IrValue *zops[2] = {by_ex->results[0], zero->results[0]};
    IrInst *is_zero = ir_insert_before(call, IR_BUILTIN_OP, zops, 2,
                                       &(IrAttrs){.text = sv_from_cstr(cname)}, &i1_ty, 1);
    if (!is_zero || !is_zero->result_count) return false;
    (void)ir_insert_before(call, IR_COND_FAIL_OP, is_zero->results, 1,
                           &(IrAttrs){.text = sv_from_cstr("Stride size must not be zero")},
                           NULL, 0);

    IrValue *s_ops[3];
    s_ops[start_idx] = st_ld->results[0];
    s_ops[end_idx] = en_ld->results[0];
    s_ops[step_idx] = by_ld->results[0];
    IrInst *s_val = ir_insert_before(call, IR_STRUCT_OP, s_ops, 3,
                                     &(IrAttrs){.ty = out_a->ty}, NULL, 0);
    if (!s_val || !s_val->result_count) return false;
    IrValue *wops[2] = {s_val->results[0], out_a};
    (void)ir_insert_before(call, IR_STORE_OP, wops, 2,
                           &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
    ir_remove(call);
    return true;
}

static bool is_stride_next_callee(const IrInst *def, bool is_through) {
    if (!def) return false;
    if (def->op == IR_FUNCTION_REF_OP && def->at.func) {
        if (def->at.func->symbol) {
            if (is_through && strcmp(def->at.func->symbol, "$ss21StrideThroughIteratorV4nextxSgyF") == 0)
                return true;
            if (!is_through && strcmp(def->at.func->symbol, "$ss16StrideToIteratorV4nextxSgyF") == 0)
                return true;
        }
        return def->at.func->decl && sv_eq_cstr(def->at.func->decl->name, "next");
    }
    if (def->op == IR_WITNESS_METHOD_OP && def->at.decl)
        return sv_eq_cstr(def->at.decl->name, "next");
    return false;
}

static bool is_stride_make_iter_callee(const IrInst *def, bool is_through) {
    if (!def) return false;
    if (def->op == IR_FUNCTION_REF_OP && def->at.func) {
        if (def->at.func->symbol) {
            if (is_through && strcmp(def->at.func->symbol, "$ss13StrideThroughV12makeIterators0abD0VyxGyF") == 0)
                return true;
            if (!is_through && strcmp(def->at.func->symbol, "$ss8StrideToV12makeIterators0abD0VyxGyF") == 0)
                return true;
        }
        return def->at.func->decl && sv_eq_cstr(def->at.func->decl->name, "makeIterator");
    }
    if (def->op == IR_WITNESS_METHOD_OP && def->at.decl)
        return sv_eq_cstr(def->at.decl->name, "makeIterator");
    return false;
}

static bool try_specialize_stride_iter(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m || !f || !f->blocks.count) return false;
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    if (!i1_ty) return false;

    bool any = false;
    for (uint32_t round = 0; round < 16u; round++) {
        bool did_one = false;
        for (uint32_t b = 0; b < f->blocks.count && !did_one; b++) {
            IrBlock *bb = f->blocks.items[b];
            for (IrInst *it_alloc = bb->first; it_alloc; it_alloc = it_alloc->next) {
                if (it_alloc->op != IR_ALLOC_STACK_OP || it_alloc->result_count != 1) continue;
                IrValue *it_v = it_alloc->results[0];
                const Ty *it_ty = it_v->ty;
                bool is_through = false;
                if (is_swift_nominal(it_ty, "StrideToIterator")) is_through = false;
                else if (is_swift_nominal(it_ty, "StrideThroughIterator")) is_through = true;
                else continue;
                if (it_ty->as.nominal.arg_count != 1) continue;
                const Ty *elem_ty = it_ty->as.nominal.args[0];
                const char *bi_name = NULL;
                bool is_signed = false;
                const Dcl *val_fld = NULL;
                if (!is_concrete_std_int_spec(m->cx, elem_ty, f->generics,
                                              &bi_name, &is_signed, &val_fld) || !is_signed)
                    continue;
                const Ty *bi_ty = ty_builtin(m->cx, bi_name);
                if (!bi_ty || !is_trivial_ty(m, it_ty, f->generics)) continue;

                IrInst *mk_call = NULL, *nx_call = NULL;
                ONE_VEC(IrInst *) destroys = {0};
                ONE_VEC(IrInst *) deallocs = {0};
                bool ok = true;
                for (uint32_t ub = 0; ub < f->blocks.count && ok; ub++) {
                    for (IrInst *u = f->blocks.items[ub]->first; u; u = u->next) {
                        for (uint32_t n = 0; n < u->operand_count; n++) {
                            if (u->operands[n] != it_v) continue;
                            if (u->op == IR_APPLY_OP && u->operand_count == 3 && n == 1 &&
                                u->operands[0]->def &&
                                is_stride_make_iter_callee(u->operands[0]->def, is_through)) {
                                if (mk_call) { ok = false; break; }
                                mk_call = u;
                            } else if (u->op == IR_APPLY_OP && u->operand_count == 3 && n == 2 &&
                                       u->operands[0]->def &&
                                       is_stride_next_callee(u->operands[0]->def, is_through)) {
                                if (nx_call) { ok = false; break; }
                                nx_call = u;
                            } else if (u->op == IR_DESTROY_ADDR_OP && n == 0) {
                                *ONE_PUSH(arena, &destroys) = u;
                            } else if (u->op == IR_DEALLOC_STACK_OP && n == 0) {
                                *ONE_PUSH(arena, &deallocs) = u;
                            } else {
                                ok = false;
                                break;
                            }
                        }
                    }
                }
                if (!ok || !mk_call || !nx_call || !deallocs.count) continue;
                if (mk_call->result_count != 0 || nx_call->result_count != 0) continue;
                if (it_alloc->block != mk_call->block || !it_alloc->next) continue;
                if (mk_call->block == nx_call->block) continue;

                IrValue *stride_src = mk_call->operands[2];
                IrValue *opt_out = nx_call->operands[1];
                const Ty *wrapped_ty = NULL;
                const Ty *s_elem = NULL, *s_step_ty = NULL;
                const Dcl *start_fld = NULL, *end_fld = NULL, *step_fld = NULL;
                const Dcl *step_val_fld = NULL;
                const char *step_bi_name = NULL;
                bool step_signed = false;
                uint32_t start_idx = 0, end_idx = 0, step_idx = 0;
                bool src_through = false;
                if (!stride_src->is_addr ||
                    !find_int_stride_fields(m->cx, f->generics, stride_src->ty, &s_elem, &s_step_ty,
                                            &start_fld, &end_fld, &step_fld,
                                            &start_idx, &end_idx, &step_idx, &src_through))
                    continue;
                if (!is_concrete_std_int_spec(m->cx, s_step_ty, f->generics,
                                              &step_bi_name, &step_signed, &step_val_fld) ||
                    !step_signed || strcmp(bi_name, step_bi_name) != 0)
                    continue;
                (void)start_idx; (void)end_idx; (void)step_idx;
                if (src_through != is_through || s_elem != elem_ty) continue;
                if (!opt_out->is_addr || !is_swift_optional(opt_out->ty, &wrapped_ty) ||
                    wrapped_ty != elem_ty)
                    continue;

                ir_preds(f);
                IrBlock *sw_bb = NULL;
                IrInst *nx_br = NULL;
                IrInst *ld = NULL;
                if (nx_call->next && nx_call->next->op == IR_BR_OP &&
                    nx_call->next->at.succ_count == 1 && nx_call->next->operand_count == 0) {
                    IrBlock *cand = nx_call->next->at.succs[0].block;
                    if (cand && cand != nx_call->block && cand->preds.count == 1 &&
                        cand->params.count == 0 && cand->first) {
                        sw_bb = cand;
                        nx_br = nx_call->next;
                        ld = cand->first;
                    }
                } else {
                    sw_bb = nx_call->block;
                    ld = nx_call->next;
                }
                if (!ld || ld->op != IR_LOAD_OP || !(ld->at.flags & IR_F_TRIVIAL) ||
                    ld->operand_count != 1 || ld->operands[0] != opt_out ||
                    ld->result_count != 1 || ld->results[0]->uses != 1)
                    continue;
                IrInst *da = (ld->next && ld->next->op == IR_DEALLOC_STACK_OP &&
                              ld->next->operand_count == 1 && ld->next->operands[0] == opt_out)
                                 ? ld->next : NULL;
                IrInst *sw = da ? da->next : ld->next;
                if (!sw || sw->op != IR_SWITCH_ENUM_OP || sw->operand_count != 1 ||
                    sw->operands[0] != ld->results[0] || sw->at.succ_count != 2 || sw->next != NULL)
                    continue;
                if (!opt_out->def || opt_out->def->op != IR_ALLOC_STACK_OP ||
                    opt_out->def->block != nx_call->block ||
                    opt_out->uses != (da ? 3u : 2u))
                    continue;
                IrBlock *some_bb = NULL, *none_bb = NULL;
                const Dcl *some_case = NULL, *none_case = NULL;
                if (!get_optional_cases_of(m, opt_out->ty, &some_case, &none_case)) continue;
                for (uint32_t k = 0; k < 2; k++) {
                    if (sw->at.cases[k].is_default) continue;
                    if (sw->at.cases[k].decl == some_case) some_bb = sw->at.succs[k].block;
                    else if (sw->at.cases[k].decl == none_case) none_bb = sw->at.succs[k].block;
                }
                for (uint32_t k = 0; k < 2; k++) {
                    if (!sw->at.cases[k].is_default) continue;
                    if (!some_bb) some_bb = sw->at.succs[k].block;
                    else if (!none_bb) none_bb = sw->at.succs[k].block;
                }
                if (!some_bb || !none_bb) continue;
                uint32_t some_cnt = some_bb->params.count;
                if (some_cnt > 1 || none_bb->params.count != 0) continue;
                if (some_bb == sw_bb || none_bb == sw_bb ||
                    some_bb == nx_call->block || none_bb == nx_call->block)
                    continue;

                IrDom *dom = ir_dom(f, arena);
                if (!dom || !ir_dominates(dom, mk_call->block, nx_call->block)) continue;
                bool d_ok = true;
                for (uint32_t k = 0; k < destroys.count; k++) {
                    if (!ir_dominates(dom, mk_call->block, destroys.items[k]->block)) {
                        d_ok = false;
                        break;
                    }
                }
                if (!d_ok) continue;

                IrInst *after_it = it_alloc->next;
                IrValue *s_cur = ir_insert_before(after_it, IR_ALLOC_STACK_OP, NULL, 0,
                                                  &(IrAttrs){.ty = bi_ty}, NULL, 0)->results[0];
                IrValue *s_end = ir_insert_before(after_it, IR_ALLOC_STACK_OP, NULL, 0,
                                                  &(IrAttrs){.ty = bi_ty}, NULL, 0)->results[0];
                IrValue *s_step = ir_insert_before(after_it, IR_ALLOC_STACK_OP, NULL, 0,
                                                   &(IrAttrs){.ty = bi_ty}, NULL, 0)->results[0];
                IrValue *s_done = ir_insert_before(after_it, IR_ALLOC_STACK_OP, NULL, 0,
                                                   &(IrAttrs){.ty = i1_ty}, NULL, 0)->results[0];
                for (uint32_t k = 0; k < deallocs.count; k++) {
                    IrInst *it_da = deallocs.items[k];
                    ir_insert_before(it_da, IR_DEALLOC_STACK_OP, &s_done, 1, NULL, NULL, 0);
                    ir_insert_before(it_da, IR_DEALLOC_STACK_OP, &s_step, 1, NULL, NULL, 0);
                    ir_insert_before(it_da, IR_DEALLOC_STACK_OP, &s_end, 1, NULL, NULL, 0);
                    ir_insert_before(it_da, IR_DEALLOC_STACK_OP, &s_cur, 1, NULL, NULL, 0);
                }

                char cmp_eq[48], cmp_sgt[48], cmp_pos_past[48], cmp_neg_past[48], sadd_nm[48];
                snprintf(cmp_eq, sizeof cmp_eq, "cmp_eq_%s", bi_name);
                snprintf(cmp_sgt, sizeof cmp_sgt, "cmp_sgt_%s", bi_name);
                snprintf(cmp_pos_past, sizeof cmp_pos_past, "%s_%s", is_through ? "cmp_sgt" : "cmp_sge", bi_name);
                snprintf(cmp_neg_past, sizeof cmp_neg_past, "%s_%s", is_through ? "cmp_slt" : "cmp_sle", bi_name);
                snprintf(sadd_nm, sizeof sadd_nm, "sadd_with_overflow_%s", bi_name);

                /* Rewrite next(%opt_out, %it) + load + [dealloc] + switch_enum. */
                {
                    IrBlock *n_bb = nx_call->block;
                    IrB cb = {.m = m, .f = f, .block = n_bb, .loc = nx_call->loc, .scope = nx_call->scope};
                    IrInst *opt_alloc = opt_out->def;
                    ir_remove(sw);
                    if (da) ir_remove(da);
                    ir_remove(ld);
                    if (nx_br) ir_remove(nx_br);
                    ir_remove(nx_call);
                    ir_remove(opt_alloc);
                    if (sw_bb != n_bb) {
                        for (uint32_t k = 0; k < f->blocks.count; k++) {
                            if (f->blocks.items[k] == sw_bb) {
                                for (uint32_t j = k + 1; j < f->blocks.count; j++)
                                    f->blocks.items[j - 1] = f->blocks.items[j];
                                f->blocks.count--;
                                break;
                            }
                        }
                    }

                    IrBlock *n_step = irb_block(&cb);
                    irb_at(&cb, n_bb);
                    IrValue *done = irb_inst(&cb, IR_LOAD_OP, &s_done, 1,
                                             &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
                    irb_cond_br(&cb, done, none_bb, n_step);

                    irb_at(&cb, n_step);
                    IrValue *cur = irb_inst(&cb, IR_LOAD_OP, &s_cur, 1,
                                            &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
                    IrValue *end = irb_inst(&cb, IR_LOAD_OP, &s_end, 1,
                                            &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
                    IrValue *step = irb_inst(&cb, IR_LOAD_OP, &s_step, 1,
                                             &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
                    IrValue *zero = irb_inst(&cb, IR_INTEGER_LITERAL_OP, NULL, 0,
                                             &(IrAttrs){.ty = bi_ty, .text = sv_from_cstr("0")},
                                             NULL, 0)->results[0];
                    IrValue *f0 = irb_inst(&cb, IR_INTEGER_LITERAL_OP, NULL, 0,
                                           &(IrAttrs){.ty = i1_ty, .text = sv_from_cstr("0")},
                                           NULL, 0)->results[0];
                    IrValue *t1 = irb_inst(&cb, IR_INTEGER_LITERAL_OP, NULL, 0,
                                           &(IrAttrs){.ty = i1_ty, .text = sv_from_cstr("1")},
                                           NULL, 0)->results[0];
                    TyElem elems[2] = {{.type = bi_ty}, {.type = i1_ty}};
                    const Ty *tup_ty = ty_tuple(m->cx, elems, 2);
                    IrValue *tup = irb_inst(&cb, IR_BUILTIN_OP, (IrValue *[]){cur, step, f0}, 3,
                                            &(IrAttrs){.text = sv_from_cstr(sadd_nm)},
                                            &tup_ty, 1)->results[0];
                    IrValue *nxt = irb_inst(&cb, IR_TUPLE_EXTRACT_OP, &tup, 1,
                                            &(IrAttrs){.index = 0}, NULL, 0)->results[0];
                    IrValue *ov = irb_inst(&cb, IR_TUPLE_EXTRACT_OP, &tup, 1,
                                           &(IrAttrs){.index = 1}, NULL, 0)->results[0];
                    IrValue *step_pos = irb_inst(&cb, IR_BUILTIN_OP, (IrValue *[]){step, zero}, 2,
                                                 &(IrAttrs){.text = sv_from_cstr(cmp_sgt)},
                                                 &i1_ty, 1)->results[0];
                    IrValue *step_neg = irb_inst(&cb, IR_BUILTIN_OP, (IrValue *[]){step_pos, t1}, 2,
                                                 &(IrAttrs){.text = sv_from_cstr("xor_Int1")},
                                                 &i1_ty, 1)->results[0];
                    IrValue *pos_past = irb_inst(&cb, IR_BUILTIN_OP, (IrValue *[]){nxt, end}, 2,
                                                 &(IrAttrs){.text = sv_from_cstr(cmp_pos_past)},
                                                 &i1_ty, 1)->results[0];
                    IrValue *neg_past = irb_inst(&cb, IR_BUILTIN_OP, (IrValue *[]){nxt, end}, 2,
                                                 &(IrAttrs){.text = sv_from_cstr(cmp_neg_past)},
                                                 &i1_ty, 1)->results[0];
                    IrValue *p_hit = irb_inst(&cb, IR_BUILTIN_OP, (IrValue *[]){step_pos, pos_past}, 2,
                                              &(IrAttrs){.text = sv_from_cstr("and_Int1")},
                                              &i1_ty, 1)->results[0];
                    IrValue *n_hit = irb_inst(&cb, IR_BUILTIN_OP, (IrValue *[]){step_neg, neg_past}, 2,
                                              &(IrAttrs){.text = sv_from_cstr("and_Int1")},
                                              &i1_ty, 1)->results[0];
                    IrValue *past = irb_inst(&cb, IR_BUILTIN_OP, (IrValue *[]){p_hit, n_hit}, 2,
                                             &(IrAttrs){.text = sv_from_cstr("or_Int1")},
                                             &i1_ty, 1)->results[0];
                    IrValue *next_done = irb_inst(&cb, IR_BUILTIN_OP, (IrValue *[]){ov, past}, 2,
                                                  &(IrAttrs){.text = sv_from_cstr("or_Int1")},
                                                  &i1_ty, 1)->results[0];
                    irb_inst(&cb, IR_STORE_OP, (IrValue *[]){next_done, s_done}, 2,
                             &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                    irb_inst(&cb, IR_STORE_OP, (IrValue *[]){nxt, s_cur}, 2,
                             &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                    if (some_cnt == 1) {
                        IrValue *cur_s = irb_inst(&cb, IR_STRUCT_OP, &cur, 1,
                                                  &(IrAttrs){.ty = elem_ty}, NULL, 0)->results[0];
                        irb_br(&cb, some_bb, &cur_s, 1);
                    } else {
                        irb_br(&cb, some_bb, NULL, 0);
                    }
                }

                /* Rewrite makeIterator(%it, %stride_src) in place. */
                IrValue *st_a = ir_insert_before(mk_call, IR_STRUCT_ELEMENT_ADDR_OP, &stride_src, 1,
                                                 &(IrAttrs){.decl = start_fld}, NULL, 0)->results[0];
                IrValue *en_a = ir_insert_before(mk_call, IR_STRUCT_ELEMENT_ADDR_OP, &stride_src, 1,
                                                 &(IrAttrs){.decl = end_fld}, NULL, 0)->results[0];
                IrValue *by_a = ir_insert_before(mk_call, IR_STRUCT_ELEMENT_ADDR_OP, &stride_src, 1,
                                                 &(IrAttrs){.decl = step_fld}, NULL, 0)->results[0];
                IrValue *st_s = ir_insert_before(mk_call, IR_LOAD_OP, &st_a, 1,
                                                 &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
                IrValue *en_s = ir_insert_before(mk_call, IR_LOAD_OP, &en_a, 1,
                                                 &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
                IrValue *by_s = ir_insert_before(mk_call, IR_LOAD_OP, &by_a, 1,
                                                 &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
                IrValue *st_b = ir_insert_before(mk_call, IR_STRUCT_EXTRACT_OP, &st_s, 1,
                                                 &(IrAttrs){.decl = val_fld}, NULL, 0)->results[0];
                IrValue *en_b = ir_insert_before(mk_call, IR_STRUCT_EXTRACT_OP, &en_s, 1,
                                                 &(IrAttrs){.decl = val_fld}, NULL, 0)->results[0];
                IrValue *by_b = ir_insert_before(mk_call, IR_STRUCT_EXTRACT_OP, &by_s, 1,
                                                 &(IrAttrs){.decl = step_val_fld}, NULL, 0)->results[0];
                IrValue *z0 = ir_insert_before(mk_call, IR_INTEGER_LITERAL_OP, NULL, 0,
                                               &(IrAttrs){.ty = bi_ty, .text = sv_from_cstr("0")},
                                               NULL, 0)->results[0];
                IrValue *i1_1 = ir_insert_before(mk_call, IR_INTEGER_LITERAL_OP, NULL, 0,
                                                 &(IrAttrs){.ty = i1_ty, .text = sv_from_cstr("1")},
                                                 NULL, 0)->results[0];
                IrValue *is_zero = ir_insert_before(mk_call, IR_BUILTIN_OP, (IrValue *[]){by_b, z0}, 2,
                                                    &(IrAttrs){.text = sv_from_cstr(cmp_eq)},
                                                    &i1_ty, 1)->results[0];
                (void)ir_insert_before(mk_call, IR_COND_FAIL_OP, &is_zero, 1,
                                       &(IrAttrs){.text = sv_from_cstr("Stride size must not be zero")},
                                       NULL, 0);
                IrValue *step_pos = ir_insert_before(mk_call, IR_BUILTIN_OP, (IrValue *[]){by_b, z0}, 2,
                                                     &(IrAttrs){.text = sv_from_cstr(cmp_sgt)},
                                                     &i1_ty, 1)->results[0];
                IrValue *step_neg = ir_insert_before(mk_call, IR_BUILTIN_OP, (IrValue *[]){step_pos, i1_1}, 2,
                                                     &(IrAttrs){.text = sv_from_cstr("xor_Int1")},
                                                     &i1_ty, 1)->results[0];
                IrValue *p_empty = ir_insert_before(mk_call, IR_BUILTIN_OP, (IrValue *[]){st_b, en_b}, 2,
                                                    &(IrAttrs){.text = sv_from_cstr(cmp_pos_past)},
                                                    &i1_ty, 1)->results[0];
                IrValue *n_empty = ir_insert_before(mk_call, IR_BUILTIN_OP, (IrValue *[]){st_b, en_b}, 2,
                                                    &(IrAttrs){.text = sv_from_cstr(cmp_neg_past)},
                                                    &i1_ty, 1)->results[0];
                IrValue *ph = ir_insert_before(mk_call, IR_BUILTIN_OP, (IrValue *[]){step_pos, p_empty}, 2,
                                               &(IrAttrs){.text = sv_from_cstr("and_Int1")},
                                               &i1_ty, 1)->results[0];
                IrValue *nh = ir_insert_before(mk_call, IR_BUILTIN_OP, (IrValue *[]){step_neg, n_empty}, 2,
                                               &(IrAttrs){.text = sv_from_cstr("and_Int1")},
                                               &i1_ty, 1)->results[0];
                IrValue *empty = ir_insert_before(mk_call, IR_BUILTIN_OP, (IrValue *[]){ph, nh}, 2,
                                                  &(IrAttrs){.text = sv_from_cstr("or_Int1")},
                                                  &i1_ty, 1)->results[0];
                ir_insert_before(mk_call, IR_STORE_OP, (IrValue *[]){st_b, s_cur}, 2,
                                 &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                ir_insert_before(mk_call, IR_STORE_OP, (IrValue *[]){en_b, s_end}, 2,
                                 &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                ir_insert_before(mk_call, IR_STORE_OP, (IrValue *[]){by_b, s_step}, 2,
                                 &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                ir_insert_before(mk_call, IR_STORE_OP, (IrValue *[]){empty, s_done}, 2,
                                 &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                ir_remove(mk_call);
                for (uint32_t k = 0; k < destroys.count; k++) ir_remove(destroys.items[k]);
                ir_preds(f);
                did_one = true;
                any = true;
                break;
            }
        }
        if (!did_one) break;
    }
    return any;
}

static bool try_specialize_array_is_empty(IrModule *m, IrFunc *f, IrInst *call, Arena *arena,
                                          IrInst **slow_out) {
    if (!m || !f || !call || call->op != IR_APPLY_OP || call->result_count != 1) return false;
    uint32_t own = ir_own_operands(call);
    if (own != 2 || call->operand_count != own) return false;
    const IrValue *cv = call->operands[0];
    if (!cv || !cv->def || cv->def->op != IR_FUNCTION_REF_OP ||
        !cv->def->at.func || !cv->def->at.func->symbol)
        return false;
    if (strcmp(cv->def->at.func->symbol, "$sSlsE7isEmptySbvg") != 0) return false;

    IrValue *arr_a = call->operands[1];
    IrValue *orig_res = call->results[0];
    if (!arr_a || !arr_a->is_addr || !is_swift_array(arr_a->ty, NULL)) return false;
    if (!is_swift_bool(orig_res->ty) || is_value_scope_pinned(m, f, orig_res)) return false;

    const Ty *word_ty = ty_builtin(m->cx, "Word");
    const Ty *raw_ty = ty_builtin(m->cx, "RawPointer");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    if (!word_ty || !raw_ty || !i1_ty) return false;

    IrBlock *entry_bb = call->block;
    IrB cb = {.m = m, .f = f, .block = entry_bb, .loc = call->loc, .scope = call->scope};
    IrBlock *bb_fast = irb_block(&cb);
    IrBlock *bb_slow = irb_block(&cb);
    IrBlock *bb_cont = irb_block(&cb);

    split_block_after(f, call, bb_cont);
    IrValue *res_param = irb_param(&cb, bb_cont, orig_res->ty, false, IR_NONE);
    replace_value_and_scopes(f, arena, orig_res, res_param);

    irb_at(&cb, entry_bb);
    IrValue *raw_addr = emit_bridge_raw_addr(&cb, arr_a);
    if (!raw_addr) { f->refused = true; return false; }
    IrValue *bits = emit_load_bridge_bits_from_addr(&cb, raw_addr);
    IrValue *is_nonnative = emit_is_nonnative_check(&cb, bits);
    irb_cond_br(&cb, is_nonnative, bb_slow, bb_fast);

    irb_at(&cb, bb_fast);
    IrValue *addr_w = emit_word_bin(&cb, "and_Word", bits,
                                    emit_word_lit(&cb, SPEC_BRIDGE_ADDR_MASK), word_ty);
    IrValue *base_ptr = irb_inst(&cb, IR_BUILTIN_OP, &addr_w, 1,
                                 &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")},
                                 &raw_ty, 1)->results[0];
    IrValue *cnt_raw = irb_inst(&cb, IR_INDEX_RAW_POINTER_OP,
                                (IrValue *[]){base_ptr, emit_word_lit(&cb, (uint64_t)SPEC_ARRAY_COUNT_OFFSET)},
                                2, NULL, NULL, 0)->results[0];
    IrValue *cnt_addr = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &cnt_raw, 1,
                                 &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
    IrValue *cnt = irb_inst(&cb, IR_LOAD_OP, &cnt_addr, 1,
                            &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *eq0 = emit_word_bin(&cb, "cmp_eq_Word", cnt, emit_word_lit(&cb, 0), i1_ty);
    IrValue *fast_b = irb_inst(&cb, IR_STRUCT_OP, &eq0, 1,
                               &(IrAttrs){.ty = orig_res->ty}, NULL, 0)->results[0];
    irb_br(&cb, bb_cont, &fast_b, 1);

    irb_at(&cb, bb_slow);
    IrInst *slow = NULL;
    if (!clone_call_into_block(&cb, call, &slow) || !slow || slow->result_count != 1) {
        f->refused = true;
        return false;
    }
    irb_br(&cb, bb_cont, &slow->results[0], 1);

    for (uint32_t n = 0; n < call->operand_count; n++) call->operands[n]->uses--;
    ir_preds(f);
    if (slow_out) *slow_out = slow;
    return true;
}

static bool try_specialize_array_pop_last(IrModule *m, IrFunc *f, IrInst *call, Arena *arena,
                                          IrInst **slow_out) {
    if (!m || !f || !call || call->op != IR_APPLY_OP || call->result_count != 0) return false;
    uint32_t own = ir_own_operands(call);
    if (own != 3 || call->operand_count != own) return false;
    const IrValue *cv = call->operands[0];
    if (!cv || !cv->def || cv->def->op != IR_FUNCTION_REF_OP ||
        !cv->def->at.func || !cv->def->at.func->symbol)
        return false;
    if (strcmp(cv->def->at.func->symbol, "$sSmsSKRzrlE7popLast7ElementSTQzSgyF") != 0 &&
        strcmp(cv->def->at.func->symbol, "$sSa17_customRemoveLastxSgyF") != 0) return false;

    IrValue *out_a = call->operands[1];
    IrValue *arr_a = call->operands[2];
    const Ty *elem_ty = NULL;
    if (!out_a || !arr_a || !out_a->is_addr || !arr_a->is_addr) return false;
    if (!is_swift_array(arr_a->ty, &elem_ty) || !is_trivial_fixed_ty(m, elem_ty, NULL))
        return false;
    if (!is_swift_nominal(out_a->ty, "Optional") || out_a->ty->as.nominal.arg_count != 1 ||
        out_a->ty->as.nominal.args[0] != elem_ty)
        return false;
    const TlInfo *info = tl_info(m->cx, elem_ty, NULL);
    if (!info || !info->fixed || info->stride == 0) return false;
    const Dcl *some_case = NULL, *none_case = NULL;
    if (!get_optional_cases(m, &some_case, &none_case)) return false;
    IrFunc *uniq_fn = get_or_make_is_unique_native(m);
    if (!uniq_fn) return false;
    bool unaliased = is_local_unaliased_array_slot(f, arr_a, arena);

    const Ty *word_ty = ty_builtin(m->cx, "Word");
    const Ty *raw_ty = ty_builtin(m->cx, "RawPointer");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    if (!word_ty || !raw_ty || !i1_ty) return false;

    IrBlock *entry_bb = call->block;
    IrB cb = {.m = m, .f = f, .block = entry_bb, .loc = call->loc, .scope = call->scope};
    IrBlock *bb_nat = irb_block(&cb);
    IrBlock *bb_empty = irb_block(&cb);
    IrBlock *bb_nonempty = irb_block(&cb);
    IrBlock *bb_pop = irb_block(&cb);
    IrBlock *bb_slow = irb_block(&cb);
    IrBlock *bb_cont = irb_block(&cb);

    split_block_after(f, call, bb_cont);

    irb_at(&cb, entry_bb);
    IrValue *raw_addr = emit_bridge_raw_addr(&cb, arr_a);
    if (!raw_addr) { f->refused = true; return false; }
    IrValue *bits = emit_load_bridge_bits_from_addr(&cb, raw_addr);
    IrValue *is_nonnative = emit_is_nonnative_check(&cb, bits);
    irb_cond_br(&cb, is_nonnative, bb_slow, bb_nat);

    irb_at(&cb, bb_nat);
    IrValue *addr_w = emit_word_bin(&cb, "and_Word", bits,
                                    emit_word_lit(&cb, SPEC_BRIDGE_ADDR_MASK), word_ty);
    IrValue *base_ptr = irb_inst(&cb, IR_BUILTIN_OP, &addr_w, 1,
                                 &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")},
                                 &raw_ty, 1)->results[0];
    IrValue *cnt_raw = irb_inst(&cb, IR_INDEX_RAW_POINTER_OP,
                                (IrValue *[]){base_ptr, emit_word_lit(&cb, (uint64_t)SPEC_ARRAY_COUNT_OFFSET)},
                                2, NULL, NULL, 0)->results[0];
    IrValue *cnt_addr = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &cnt_raw, 1,
                                 &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
    IrValue *cnt = irb_inst(&cb, IR_LOAD_OP, &cnt_addr, 1,
                            &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *eq0 = emit_word_bin(&cb, "cmp_eq_Word", cnt, emit_word_lit(&cb, 0), i1_ty);
    irb_cond_br(&cb, eq0, bb_empty, bb_nonempty);

    irb_at(&cb, bb_empty);
    IrValue *none_v = irb_inst(&cb, IR_ENUM_OP, NULL, 0,
                               &(IrAttrs){.ty = out_a->ty, .decl = none_case},
                               NULL, 0)->results[0];
    irb_inst(&cb, IR_STORE_OP, (IrValue *[]){none_v, out_a}, 2,
             &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
    irb_br(&cb, bb_cont, NULL, 0);

    irb_at(&cb, bb_nonempty);
    if (unaliased) {
        irb_br(&cb, bb_pop, NULL, 0);
    } else {
        IrValue *uniq_fref = irb_func_ref(&cb, uniq_fn);
        IrValue *is_uniq = irb_inst(&cb, IR_APPLY_OP, (IrValue *[]){uniq_fref, base_ptr}, 2,
                                    NULL, NULL, 0)->results[0];
        irb_cond_br(&cb, is_uniq, bb_pop, bb_slow);
    }

    irb_at(&cb, bb_pop);
    IrValue *new_cnt = emit_word_bin(&cb, "sub_Word", cnt, emit_word_lit(&cb, 1), word_ty);
    irb_inst(&cb, IR_STORE_OP, (IrValue *[]){new_cnt, cnt_addr}, 2,
             &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
    IrValue *el_off = emit_word_bin(&cb, "add_Word",
                                    emit_word_bin(&cb, "mul_Word", new_cnt,
                                                  emit_word_lit(&cb, (uint64_t)info->stride),
                                                  word_ty),
                                    emit_word_lit(&cb, (uint64_t)SPEC_ARRAY_ELEMS_OFFSET),
                                    word_ty);
    IrValue *el_raw = irb_inst(&cb, IR_INDEX_RAW_POINTER_OP,
                               (IrValue *[]){base_ptr, el_off}, 2, NULL, NULL, 0)->results[0];
    IrValue *el_addr = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &el_raw, 1,
                                &(IrAttrs){.ty = elem_ty}, NULL, 0)->results[0];
    IrValue *el_val = irb_inst(&cb, IR_LOAD_OP, &el_addr, 1,
                               &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *some_v = irb_inst(&cb, IR_ENUM_OP, &el_val, 1,
                               &(IrAttrs){.ty = out_a->ty, .decl = some_case},
                               NULL, 0)->results[0];
    irb_inst(&cb, IR_STORE_OP, (IrValue *[]){some_v, out_a}, 2,
             &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
    irb_br(&cb, bb_cont, NULL, 0);

    irb_at(&cb, bb_slow);
    IrInst *slow = NULL;
    if (!clone_call_into_block(&cb, call, &slow) || !slow) {
        f->refused = true;
        return false;
    }
    slow->at.flags |= IR_F_IMPLICIT;
    irb_br(&cb, bb_cont, NULL, 0);

    for (uint32_t n = 0; n < call->operand_count; n++) call->operands[n]->uses--;
    ir_preds(f);
    if (slow_out) *slow_out = slow;
    return true;
}

static bool try_specialize_array_remove_last(IrModule *m, IrFunc *f, IrInst *call,
                                             Arena *arena, IrInst **slow_out) {
    if (!m || !f || !call || call->op != IR_APPLY_OP || call->result_count != 0) return false;
    uint32_t own = ir_own_operands(call);
    if (own != 3 || call->operand_count != own) return false;
    const IrValue *cv = call->operands[0];
    if (!cv || !cv->def || cv->def->op != IR_FUNCTION_REF_OP ||
        !cv->def->at.func || !cv->def->at.func->symbol)
        return false;
    if (strcmp(cv->def->at.func->symbol, "$sSmsSKRzrlE10removeLast7ElementSTQzyF") != 0)
        return false;

    IrValue *out_a = call->operands[1];
    IrValue *arr_a = call->operands[2];
    const Ty *elem_ty = NULL;
    if (!out_a || !arr_a || !out_a->is_addr || !arr_a->is_addr) return false;
    if (!is_swift_array(arr_a->ty, &elem_ty) || !is_trivial_fixed_ty(m, elem_ty, NULL))
        return false;
    if (out_a->ty != elem_ty) return false;
    const TlInfo *info = tl_info(m->cx, elem_ty, NULL);
    if (!info || !info->fixed || info->stride == 0) return false;
    IrFunc *uniq_fn = get_or_make_is_unique_native(m);
    if (!uniq_fn) return false;
    bool unaliased = is_local_unaliased_array_slot(f, arr_a, arena);

    const Ty *word_ty = ty_builtin(m->cx, "Word");
    const Ty *raw_ty = ty_builtin(m->cx, "RawPointer");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    if (!word_ty || !raw_ty || !i1_ty) return false;

    IrBlock *entry_bb = call->block;
    IrB cb = {.m = m, .f = f, .block = entry_bb, .loc = call->loc, .scope = call->scope};
    IrBlock *bb_nat = irb_block(&cb);
    IrBlock *bb_nonempty = irb_block(&cb);
    IrBlock *bb_pop = irb_block(&cb);
    IrBlock *bb_slow = irb_block(&cb);
    IrBlock *bb_cont = irb_block(&cb);

    split_block_after(f, call, bb_cont);

    irb_at(&cb, entry_bb);
    IrValue *raw_addr = emit_bridge_raw_addr(&cb, arr_a);
    if (!raw_addr) { f->refused = true; return false; }
    IrValue *bits = emit_load_bridge_bits_from_addr(&cb, raw_addr);
    IrValue *is_nonnative = emit_is_nonnative_check(&cb, bits);
    irb_cond_br(&cb, is_nonnative, bb_slow, bb_nat);

    irb_at(&cb, bb_nat);
    IrValue *addr_w = emit_word_bin(&cb, "and_Word", bits,
                                    emit_word_lit(&cb, SPEC_BRIDGE_ADDR_MASK), word_ty);
    IrValue *base_ptr = irb_inst(&cb, IR_BUILTIN_OP, &addr_w, 1,
                                 &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")},
                                 &raw_ty, 1)->results[0];
    IrValue *cnt_raw = irb_inst(&cb, IR_INDEX_RAW_POINTER_OP,
                                (IrValue *[]){base_ptr, emit_word_lit(&cb, (uint64_t)SPEC_ARRAY_COUNT_OFFSET)},
                                2, NULL, NULL, 0)->results[0];
    IrValue *cnt_addr = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &cnt_raw, 1,
                                 &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
    IrValue *cnt = irb_inst(&cb, IR_LOAD_OP, &cnt_addr, 1,
                            &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *eq0 = emit_word_bin(&cb, "cmp_eq_Word", cnt, emit_word_lit(&cb, 0), i1_ty);
    irb_cond_br(&cb, eq0, bb_slow, bb_nonempty);

    irb_at(&cb, bb_nonempty);
    if (unaliased) {
        irb_br(&cb, bb_pop, NULL, 0);
    } else {
        IrValue *uniq_fref = irb_func_ref(&cb, uniq_fn);
        IrValue *is_uniq = irb_inst(&cb, IR_APPLY_OP, (IrValue *[]){uniq_fref, base_ptr}, 2,
                                    NULL, NULL, 0)->results[0];
        irb_cond_br(&cb, is_uniq, bb_pop, bb_slow);
    }

    irb_at(&cb, bb_pop);
    IrValue *new_cnt = emit_word_bin(&cb, "sub_Word", cnt, emit_word_lit(&cb, 1), word_ty);
    irb_inst(&cb, IR_STORE_OP, (IrValue *[]){new_cnt, cnt_addr}, 2,
             &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
    IrValue *el_off = emit_word_bin(&cb, "add_Word",
                                    emit_word_bin(&cb, "mul_Word", new_cnt,
                                                  emit_word_lit(&cb, (uint64_t)info->stride),
                                                  word_ty),
                                    emit_word_lit(&cb, (uint64_t)SPEC_ARRAY_ELEMS_OFFSET),
                                    word_ty);
    IrValue *el_raw = irb_inst(&cb, IR_INDEX_RAW_POINTER_OP,
                               (IrValue *[]){base_ptr, el_off}, 2, NULL, NULL, 0)->results[0];
    IrValue *el_addr = irb_inst(&cb, IR_POINTER_TO_ADDRESS_OP, &el_raw, 1,
                                &(IrAttrs){.ty = elem_ty}, NULL, 0)->results[0];
    IrValue *el_val = irb_inst(&cb, IR_LOAD_OP, &el_addr, 1,
                               &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    irb_inst(&cb, IR_STORE_OP, (IrValue *[]){el_val, out_a}, 2,
             &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
    irb_br(&cb, bb_cont, NULL, 0);

    irb_at(&cb, bb_slow);
    IrInst *slow = NULL;
    if (!clone_call_into_block(&cb, call, &slow) || !slow) {
        f->refused = true;
        return false;
    }
    irb_br(&cb, bb_cont, NULL, 0);

    for (uint32_t n = 0; n < call->operand_count; n++) call->operands[n]->uses--;
    ir_preds(f);
    if (slow_out) *slow_out = slow;
    return true;
}

static const Ty *array_mutation_element(IrModule *m, IrInst *call, const char *name,
                                        const char *label, uint32_t type_count, IrConv arg) {
    if (call->operand_count != 3 || call->result_count || !call->next ||
        (call->at.flags & IR_F_IMPLICIT) || call->at.sig || !call->at.subs ||
        !call->at.subs->sig || call->at.subs->sig->param_count != type_count || !ir_opt_module_mode(m->cx))
        return NULL;
    const IrInst *ref = call->operands[0]->def;
    const IrFunc *fn = ref && ref->op == IR_FUNCTION_REF_OP ? ref->at.func : NULL;
    const Dcl *d = fn ? fn->decl : NULL;
    if (!d || !d->image || d->kind != DCL_FUNC || !sv_eq_cstr(d->name, name) ||
        fn->is_dynamic_replaceable || !fn->sig || fn->sig->rep != IR_REP_METHOD ||
        fn->sig->param_count != 2 || fn->sig->params[0].conv != arg ||
        fn->sig->params[1].conv != IR_INDIRECT_INOUT || fn->sig->result_count ||
        fn->sig->error || fn->sig->async || fn->sig->coro) return NULL;
    OneCx *cx = m->cx;
    IrValue *array = call->operands[2];
    const DclParam *params;
    uint32_t count;
    const Ty *elem;
    if (!array->is_addr || !is_swift_array(array->ty, &elem) || call->at.subs->types[0] != elem ||
        !dcl_is_known(cx, ty_decl(array->ty), DCL_K_ARRAY) ||
        dcl_nominal(cx, d) != ty_decl(array->ty) || d->image != ty_decl(array->ty)->image ||
        !dcl_params(cx, d, &params, &count) || count != 1 ||
        !sv_eq_cstr(params[0].label, label) || !can_extract_array_raw_bits(m, array->ty)) return NULL;
    return elem;
}

static bool finish_array_mutation(IrB *b, IrInst *call, IrInst **slow, IrBlock *fallback, IrBlock *join) {
    irb_br(b, join, NULL, 0);
    irb_at(b, fallback);
    if (!clone_call_into_block(b, call, slow)) { b->f->refused = true; return false; }
    (*slow)->at.flags |= IR_F_IMPLICIT;
    irb_br(b, join, NULL, 0);
    for (uint32_t n = 0; n < call->operand_count; ++n) call->operands[n]->uses--;
    ir_preds(b->f);
    return true;
}

static bool matches_array_slice_layout(OneCx *cx, const Ty *slice, const Ty *array, const Ty *elem) {
    const Ty *item;
    if (!is_swift_array_slice(slice, &item) || item != elem ||
        ty_decl(slice)->image != ty_decl(array)->image ||
        !(ty_decl(slice)->flags & DCL_F_FROZEN)) return false;
    const TlInfo *info = tl_info(cx, slice, NULL);
    return info && info->fixed && info->size == 32 && info->align == 8;
}

typedef struct ArraySliceFields {
    const Ty *buffer, *owner, *pointer, *index, *flags;
    const Dcl *lo, *hi, *value;
} ArraySliceFields;

static bool array_slice_fields(IrModule *m, ArraySliceFields *s, const Ty *slice,
                               const Ty *range, const Ty *elem) {
    OneCx *cx = m->cx;
    DclList fields;
    bool closed;
    const Ty *index, *bi;
    StrView name;
    if (!dcl_fields(cx, ty_decl(slice), &fields) || fields.count != 1) return false;
    s->buffer = tl_field_type(cx, slice, fields.items[0], NULL);
    if (!is_swift_nominal(s->buffer, "_SliceBuffer") || !(ty_decl(s->buffer)->flags & DCL_F_FROZEN) ||
        !dcl_fields(cx, ty_decl(s->buffer), &fields) || fields.count != 4 ||
        !sv_eq_cstr(fields.items[0]->name, "owner") ||
        !sv_eq_cstr(fields.items[1]->name, "subscriptBaseAddress") ||
        !sv_eq_cstr(fields.items[2]->name, "startIndex") ||
        !sv_eq_cstr(fields.items[3]->name, "endIndexAndFlags")) return false;
    s->owner = tl_field_type(cx, s->buffer, fields.items[0], NULL);
    s->pointer = tl_field_type(cx, s->buffer, fields.items[1], NULL);
    s->index = tl_field_type(cx, s->buffer, fields.items[2], NULL);
    s->flags = tl_field_type(cx, s->buffer, fields.items[3], NULL);
    if (range && (!find_int_range_fields(cx, NULL, range, &index, &s->lo, &s->hi, NULL, NULL, &closed) ||
                  closed || index != s->index)) return false;
    const Dcl *payload;
    return dcl_is_known(cx, ty_decl(s->index), DCL_K_INT) &&
           is_swift_prim_int_struct(m, s->index, &s->value, &bi, &name) && sv_eq_cstr(name, "Int64") &&
           ty_is(s->owner, TY_EXIST) && s->owner->as.exist.any_object &&
           !s->owner->as.exist.proto_count && !s->owner->as.exist.superclass &&
           dcl_is_known(cx, ty_decl(s->pointer), DCL_K_UNSAFE_MUTABLE_POINTER) &&
           s->pointer->as.nominal.arg_count == 1 && s->pointer->as.nominal.args[0] == elem &&
           dcl_fields(cx, ty_decl(s->pointer), &fields) && fields.count == 1 &&
           tl_field_type(cx, s->pointer, fields.items[0], NULL) == ty_builtin(cx, "RawPointer") &&
           dcl_is_known(cx, ty_decl(s->flags), DCL_K_UINT) &&
           is_swift_prim_int_struct(m, s->flags, &payload, &bi, &name) && sv_eq_cstr(name, "Int64");
}

/* Native slices keep the original allocation and a base relative to index
 * zero. The range getter borrows its array, while the initializer takes
 * ownership of the whole array. Only transfer an untagged reference. */
static bool try_specialize_slice_view(IrModule *m, IrFunc *f, IrInst *call, Arena *arena, IrInst **slow) {
    if (call->operand_count != 3 || call->result_count != 1 || !call->next ||
        (call->at.flags & IR_F_IMPLICIT) || call->at.sig || !call->at.subs ||
        !call->at.subs->sig || !ir_opt_module_mode(m->cx) || !is_swift_array_slice(call->results[0]->ty, NULL))
        return false;
    const IrInst *ref = call->operands[0]->def;
    const IrFunc *fn = ref && ref->op == IR_FUNCTION_REF_OP ? ref->at.func : NULL;
    const Dcl *d = fn ? fn->decl : NULL;
    if (!d || !d->image || fn->is_dynamic_replaceable ||
        !fn->sig || fn->sig->rep != IR_REP_METHOD || fn->sig->param_count != 2 ||
        fn->sig->result_count != 1 || fn->sig->results[0].conv != IR_OUT_OWNED ||
        fn->sig->async || fn->sig->error || fn->sig->coro) return false;
    OneCx *cx = m->cx;
    bool init = d->kind == DCL_INIT;
    IrValue *range = init ? NULL : call->operands[1], *array = call->operands[init ? 1 : 2];
    IrValue *result = call->results[0];
    if (init) {
        const Ty *meta = call->operands[2]->ty;
        if (!fn->symbol || strcmp(fn->symbol, "$ss10ArraySliceVyAByxGqd__c7ElementQyd__RszSTRd__lufC") ||
            call->at.subs->sig->param_count != 2 || call->at.subs->types[1] != array->ty ||
            !array->is_addr || !ty_is(meta, TY_METATYPE) || meta->as.inner != result->ty ||
            fn->sig->params[0].conv != IR_INDIRECT_IN || fn->sig->params[1].conv != IR_IN_TRIVIAL)
            return false;
    } else if (d->kind != DCL_ACCESSOR || d->acc != DCL_GET || !d->parent ||
               d->parent->kind != DCL_SUBSCRIPT || call->at.subs->sig->param_count != 1 ||
               range->is_addr || array->is_addr || fn->sig->params[0].conv != IR_IN_TRIVIAL ||
               fn->sig->params[1].conv != IR_IN_GUARANTEED) return false;
    const Ty *elem;
    ArraySliceFields s = {0};
    if (result->is_addr || result->own != IR_OWNED ||
        !is_swift_array(array->ty, &elem) || call->at.subs->types[0] != elem ||
        !dcl_is_known(cx, ty_decl(array->ty), DCL_K_ARRAY) ||
        dcl_nominal(cx, d) != ty_decl(init ? result->ty : array->ty) || d->image != ty_decl(array->ty)->image ||
        !is_trivial_fixed_ty(m, elem, NULL) || !can_extract_array_raw_bits(m, array->ty) ||
        !matches_array_slice_layout(cx, result->ty, array->ty, elem) ||
        !array_slice_fields(m, &s, result->ty, range ? range->ty : NULL, elem)) return false;

    IrB b = {.m = m, .f = f, .block = call->block, .loc = call->loc, .scope = call->scope};
    const Ty *word = ty_builtin(cx, "Word"), *i1 = ty_builtin(cx, "Int1");
    IrBlock *native = irb_block(&b), *build = init ? NULL : irb_block(&b);
    IrBlock *fallback = irb_block(&b), *join = irb_block(&b);
    IrValue *out = irb_param(&b, join, result->ty, false, IR_OWNED);
    replace_value_and_scopes(f, arena, result, out);
    split_block_after(f, call, join);
    IrValue *bits = init ? emit_load_bridge_bits_from_addr(&b, array) : emit_array_raw_bits(&b, array);
    if (!bits) { f->refused = true; return false; }
    IrValue *mask = emit_word_lit(&b, SPEC_BRIDGE_ADDR_MASK);
    IrValue *addr = emit_word_bin(&b, "and_Word", bits, mask, word);
    IrValue *plain = emit_word_bin(&b, "cmp_eq_Word", bits, addr, i1);
    IrValue *live = emit_word_bin(&b, "cmp_ne_Word", bits, emit_word_lit(&b, 0), i1);
    irb_cond_br(&b, emit_word_bin(&b, "and_Int1", plain, live, i1), native, fallback);
    irb_at(&b, native);
    IrValue *n, *elements;
    emit_array_base_and_count(&b, bits, elem, &n, &elements);
    IrValue *lo, *upper, *storage;
    if (init) {
        upper = irb_builtin(&b, "zextOrBitCast_Word_Int64", NULL, ty_builtin(cx, "Int64"), &n, 1);
        IrValue *zero = irb_int(&b, upper->ty, 0);
        lo = irb_struct(&b, s.index, &zero, 1);
        storage = irb_load(&b, array, IR_F_TAKE);
    } else {
        lo = irb_field(&b, range, s.lo);
        IrValue *hi = irb_field(&b, range, s.hi);
        IrValue *lower = irb_field(&b, lo, s.value);
        upper = irb_field(&b, hi, s.value);
        IrValue *count = irb_builtin(&b, "zextOrBitCast_Word_Int64", NULL, upper->ty, &n, 1);
        IrValue *ordered = emit_word_bin(&b, "cmp_ule_Int64", lower, upper, i1);
        IrValue *within = emit_word_bin(&b, "cmp_ule_Int64", upper, count, i1);
        irb_cond_br(&b, emit_word_bin(&b, "and_Int1", ordered, within, i1), build, fallback);
        irb_at(&b, build);
        storage = irb_copy(&b, array);
    }
    IrValue *owner = irb_cast(&b, IR_VALUE_CAST_OP, storage, s.owner);
    IrValue *raw = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &elements, 1, NULL, NULL, 0)->results[0];
    IrValue *base = irb_struct(&b, s.pointer, &raw, 1);
    IrValue *one = irb_int(&b, upper->ty, 1);
    IrValue *end = emit_word_bin(&b, "shl_Int64", upper, one, upper->ty);
    IrValue *tagged = emit_word_bin(&b, "or_Int64", end, one, upper->ty);
    IrValue *flags = irb_struct(&b, s.flags, &tagged, 1);
    IrValue *buffer = irb_struct(&b, s.buffer, (IrValue *[]){owner, base, lo, flags}, 4);
    IrValue *slice = irb_struct(&b, result->ty, &buffer, 1);
    irb_br(&b, join, &slice, 1);
    irb_at(&b, fallback);
    if (!clone_call_into_block(&b, call, slow)) { f->refused = true; return false; }
    (*slow)->at.flags |= IR_F_IMPLICIT;
    irb_br(&b, join, (*slow)->results, 1);
    for (uint32_t n = 0; n < call->operand_count; ++n) call->operands[n]->uses--;
    ir_preds(f);
    return true;
}

static const TlInfo *array_copy_layout(IrModule *m, const Ty *elem) {
    if (!is_trivial_fixed_ty(m, elem, NULL)) return NULL;
    const TlInfo *layout = tl_info(m->cx, elem, NULL);
    if (!layout->is.copyable || !layout->takable || layout->is.address_only ||
        layout->raw_layout || layout->addressable || !layout->size) return NULL;
    return layout;
}

/* The low bit of the upper bound denotes native storage. */
static IrValue *skip_slice_copy(IrB *b, IrValue *src, IrValue **start, IrValue **end) {
    const Ty *word = ty_builtin(b->m->cx, "Word"), *i1 = ty_builtin(b->m->cx, "Int1");
    IrValue *flags = emit_load_word_at_off(b, src, SPEC_SLICE_END_OFFSET);
    IrValue *one = emit_word_lit(b, 1);
    *start = emit_load_word_at_off(b, src, SPEC_SLICE_START_OFFSET);
    *end = emit_word_bin(b, "lshr_Word", flags, one, word);
    IrValue *tag = emit_word_bin(b, "and_Word", flags, one, word);
    IrValue *foreign = emit_word_bin(b, "cmp_ne_Word", tag, one, i1);
    IrValue *empty = emit_word_bin(b, "cmp_uge_Word", *start, *end, i1);
    return emit_word_bin(b, "or_Int1", foreign, empty, i1);
}

/* The stored base is relative to index zero, even for a subslice. */
static IrValue *slice_first_address(IrB *b, IrValue *base, const Ty *elem, IrValue *start) {
    IrValue *ptr = irb_builtin(b, "inttoptr_Word", NULL, ty_builtin(b->m->cx, "RawPointer"), &base, 1);
    return irb_index_addr(b, irb_cast(b, IR_POINTER_TO_ADDRESS_OP, ptr, elem), start);
}

static const Ty *array_range_setter(IrModule *m, IrInst *call, ArraySliceFields *fields) {
    if (call->operand_count != 4 || call->result_count || !call->next ||
        (call->at.flags & IR_F_IMPLICIT) || call->at.sig || !call->at.subs ||
        !call->at.subs->sig || call->at.subs->sig->param_count != 1 || !ir_opt_module_mode(m->cx))
        return NULL;
    const IrInst *ref = call->operands[0]->def;
    const IrFunc *fn = ref && ref->op == IR_FUNCTION_REF_OP ? ref->at.func : NULL;
    const Dcl *d = fn ? fn->decl : NULL;
    if (!d || !d->image || d->kind != DCL_ACCESSOR || d->acc != DCL_SET ||
        !d->parent || d->parent->kind != DCL_SUBSCRIPT || fn->is_dynamic_replaceable ||
        !fn->sig || fn->sig->rep != IR_REP_METHOD || fn->sig->param_count != 3 ||
        fn->sig->params[0].conv != IR_IN_OWNED || fn->sig->params[1].conv != IR_IN_TRIVIAL ||
        fn->sig->params[2].conv != IR_INDIRECT_INOUT || fn->sig->result_count ||
        fn->sig->async || fn->sig->error || fn->sig->coro) return NULL;
    OneCx *cx = m->cx;
    IrValue *src = call->operands[1], *range = call->operands[2], *dst = call->operands[3];
    const Ty *elem;
    if (src->is_addr || src->own != IR_OWNED || range->is_addr || !dst->is_addr ||
        !is_swift_array(dst->ty, &elem) || call->at.subs->types[0] != elem || !is_concrete_ty(elem) ||
        !dcl_is_known(cx, ty_decl(dst->ty), DCL_K_ARRAY) ||
        dcl_nominal(cx, d) != ty_decl(dst->ty) || d->image != ty_decl(dst->ty)->image ||
        !can_extract_array_raw_bits(m, dst->ty) || !matches_array_slice_layout(cx, src->ty, dst->ty, elem) ||
        !array_slice_fields(m, fields, src->ty, range->ty, elem)) return NULL;
    return elem;
}

/* An equal-length replacement leaves the count and tail unchanged. Both
 * comparisons are unsigned so that negative indices go to the setter. */
static IrValue *range_fits_copy(IrB *b, const ArraySliceFields *s, IrValue *range, IrValue *length,
                                IrValue *n, IrValue **offset) {
    const Ty *word = length->ty, *i1 = ty_builtin(b->m->cx, "Int1");
    IrValue *lo = irb_field(b, irb_field(b, range, s->lo), s->value);
    IrValue *hi = irb_field(b, irb_field(b, range, s->hi), s->value);
    *offset = irb_builtin(b, "zextOrBitCast_Int64_Word", NULL, word, &lo, 1);
    IrValue *end = irb_builtin(b, "zextOrBitCast_Int64_Word", NULL, word, &hi, 1);
    IrValue *ordered = emit_word_bin(b, "cmp_ule_Word", *offset, end, i1);
    IrValue *within = emit_word_bin(b, "cmp_ule_Word", end, length, i1);
    IrValue *count = emit_word_bin(b, "sub_Word", end, *offset, word);
    IrValue *same = emit_word_bin(b, "cmp_eq_Word", count, n, i1);
    return emit_word_bin(b, "and_Int1", emit_word_bin(b, "and_Int1", ordered, within, i1), same, i1);
}

/* The consumed source keeps its storage alive until after the copy.
 * Leave growth, sharing and foreign storage to the original operation. */
static bool try_specialize_contiguous_write(IrModule *m, IrFunc *f, IrInst *call, IrInst **slow) {
    bool replace = call->operand_count == 4;
    ArraySliceFields fields = {0};
    const Ty *elem = replace ? array_range_setter(m, call, &fields) :
        array_mutation_element(m, call, "append", "contentsOf", 2, IR_INDIRECT_IN);
    if (!elem) return false;
    OneCx *cx = m->cx;
    IrValue *src = call->operands[1], *dst = call->operands[call->operand_count - 1];
    const TlInfo *layout = array_copy_layout(m, elem);
    if (!layout) return false;
    bool slice = src->ty != dst->ty;
    if (!replace && (!src->is_addr || call->at.subs->types[1] != src->ty ||
                     (slice && !matches_array_slice_layout(cx, src->ty, dst->ty, elem)))) return false;

    IrB b = {.m = m, .f = f, .block = call->block, .loc = call->loc, .scope = call->scope};
    const Ty *word = ty_builtin(cx, "Word"), *i1 = ty_builtin(cx, "Int1");
    IrBlock *native = irb_block(&b), *copy = irb_block(&b);
    IrBlock *fallback = irb_block(&b), *join = irb_block(&b);
    split_block_after(f, call, join);
    IrValue *raw = emit_bridge_raw_addr(&b, dst);
    if (!raw) { f->refused = true; return false; }
    IrValue *bits = emit_load_bridge_bits_from_addr(&b, raw);
    IrValue *one = emit_word_lit(&b, 1), *start = NULL, *end = NULL;
    IrValue *header = src, *slot = NULL, *borrow = NULL, *base = NULL;
    if (replace) {
        /* The setter takes an owned value. Borrow its header for the same
         * checks as the indirect append input, then consume it on one path. */
        slot = irb_alloc_stack(&b, src->ty, NULL);
        borrow = irb_borrow(&b, src);
        header = irb_inst(&b, IR_STORE_BORROW_OP, (IrValue *[]){borrow, slot}, 2, NULL, NULL, 0)->results[0];
    }
    IrValue *owner = slice ? emit_load_word_at_off(&b, header, SPEC_SLICE_OWNER_OFFSET)
                           : emit_load_bridge_bits_from_addr(&b, src);
    IrValue *invalid = emit_is_nonnative_check(&b, bits);
    invalid = emit_word_bin(&b, "or_Int1", invalid, emit_is_nonnative_check(&b, owner), i1);
    IrValue *diff = emit_word_bin(&b, "xor_Word", bits, owner, word);
    IrValue *mask = emit_word_lit(&b, SPEC_BRIDGE_ADDR_MASK);
    IrValue *alias = emit_word_bin(&b, "cmp_eq_Word", emit_word_bin(&b, "and_Word", diff, mask, word),
                                   emit_word_lit(&b, 0), i1);
    invalid = emit_word_bin(&b, "or_Int1", invalid, alias, i1);
    if (slice) {
        IrValue *skip = skip_slice_copy(&b, header, &start, &end);
        invalid = emit_word_bin(&b, "or_Int1", invalid, skip, i1);
    }
    if (replace) {
        base = emit_load_word_at_off(&b, header, SPEC_SLICE_BASE_OFFSET);
        irb_end_borrow(&b, header);
        irb_end_borrow(&b, borrow);
        irb_dealloc_stack(&b, slot);
    }
    irb_cond_br(&b, invalid, fallback, native);

    irb_at(&b, native);
    IrValue *n, *from, *length, *elements;
    if (slice) {
        if (!replace) base = emit_load_word_at_off(&b, src, SPEC_SLICE_BASE_OFFSET);
        from = slice_first_address(&b, base, elem, start);
        n = emit_word_bin(&b, "sub_Word", end, start, word);
    } else {
        emit_array_base_and_count(&b, owner, elem, &n, &from);
    }
    IrValue *count_addr = emit_array_base_and_count(&b, bits, elem, &length, &elements);
    IrValue *offset = length, *fits;
    if (replace) {
        fits = range_fits_copy(&b, &fields, call->operands[2], length, n, &offset);
    } else {
        IrValue *flags = emit_load_word_at_off(&b, count_addr, SPEC_ARRAY_CAP_OFFSET - SPEC_ARRAY_COUNT_OFFSET);
        IrValue *capacity = emit_word_bin(&b, "lshr_Word", flags, one, word);
        IrValue *room = emit_word_bin(&b, "sub_Word", capacity, length, word);
        fits = emit_word_bin(&b, "cmp_ule_Word", n, room, i1);
    }
    IrValue *unique = irb_inst(&b, IR_IS_UNIQUE_OP, &raw, 1, NULL, NULL, 0)->results[0];
    irb_cond_br(&b, emit_word_bin(&b, "and_Int1", fits, unique, i1), copy, fallback);

    irb_at(&b, copy);
    IrValue *to = irb_index_addr(&b, elements, offset);
    IrValue *bytes = emit_word_bin(&b, "mul_Word", n, emit_word_lit(&b, layout->stride), word);
    IrValue *len = irb_builtin(&b, "zextOrBitCast_Word_Int64", NULL, ty_builtin(cx, "Int64"), &bytes, 1);
    from = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &from, 1, NULL, NULL, 0)->results[0];
    to = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &to, 1, NULL, NULL, 0)->results[0];
    irb_builtin(&b, "int_memmove_RawPointer_RawPointer_Int64", NULL, NULL,
                (IrValue *[]){to, from, len, irb_int(&b, i1, 0)}, 4);
    if (replace) {
        irb_destroy(&b, src);
    } else {
        irb_store(&b, emit_word_bin(&b, "add_Word", length, n, word), count_addr, IR_F_TRIVIAL);
        irb_destroy_addr(&b, src);
    }
    return finish_array_mutation(&b, call, slow, fallback, join);
}

/* Clearing a uniquely held text buffer can reuse its allocation. These
 * value types have a fixed stride but own their text. Destroy each live
 * element through its actual type before resetting the count. */
static bool try_specialize_text_array_clear(IrModule *m, IrFunc *f, IrInst *call, IrInst **slow) {
    const Ty *elem = array_mutation_element(m, call, "removeAll", "keepingCapacity", 1, IR_IN_TRIVIAL);
    if (!elem) return false;
    OneCx *cx = m->cx;
    IrValue *keep = call->operands[1], *array = call->operands[2];
    const Ty *bi;
    const Dcl *bit;
    StrView name;
    if (keep->is_addr ||
        !dcl_is_known(cx, ty_decl(keep->ty), DCL_K_BOOL) ||
        !is_swift_prim_int_struct(m, keep->ty, &bit, &bi, &name) || !sv_eq_cstr(name, "Int1") ||
        (!dcl_is_known(cx, ty_decl(elem), DCL_K_STRING) &&
         !dcl_is_known(cx, ty_decl(elem), DCL_K_SUBSTRING) &&
         !dcl_is_known(cx, ty_decl(elem), DCL_K_CHARACTER)) ||
        !(ty_decl(elem)->flags & DCL_F_FROZEN)) return false;
    const TlInfo *layout = tl_info(cx, elem, NULL);
    if (!layout || !layout->is.known || !layout->fixed || layout->is.trivial ||
        layout->is.address_only || !layout->stride || layout->align > 16) return false;

    IrB b = {.m = m, .f = f, .block = call->block, .loc = call->loc, .scope = call->scope};
    IrBlock *check = irb_block(&b), *native = irb_block(&b), *clear = irb_block(&b);
    IrBlock *head = irb_block(&b), *body = irb_block(&b), *done = irb_block(&b);
    IrBlock *fallback = irb_block(&b), *join = irb_block(&b);
    split_block_after(f, call, join);
    irb_cond_br(&b, irb_field(&b, keep, bit), check, fallback);
    irb_at(&b, check);
    IrValue *raw = emit_bridge_raw_addr(&b, array);
    if (!raw) { f->refused = true; return false; }
    IrValue *bits = emit_load_bridge_bits_from_addr(&b, raw);
    irb_cond_br(&b, emit_is_nonnative_check(&b, bits), fallback, native);
    irb_at(&b, native);
    IrValue *unique = irb_inst(&b, IR_IS_UNIQUE_OP, &raw, 1, NULL, NULL, 0)->results[0];
    irb_cond_br(&b, unique, clear, fallback);
    irb_at(&b, clear);
    IrValue *length, *elements;
    IrValue *count_addr = emit_array_base_and_count(&b, bits, elem, &length, &elements);
    IrValue *zero = emit_word_lit(&b, 0);
    IrValue *i = irb_param(&b, head, length->ty, false, IR_NONE);
    irb_br(&b, head, &zero, 1);
    irb_at(&b, head);
    irb_cond_br(&b, emit_word_bin(&b, "cmp_ult_Word", i, length, bi), body, done);
    irb_at(&b, body);
    IrValue *slot = irb_inst(&b, IR_INDEX_ADDR_OP, (IrValue *[]){elements, i}, 2, NULL, NULL, 0)->results[0];
    irb_destroy_addr(&b, slot);
    IrValue *next = emit_word_bin(&b, "add_Word", i, emit_word_lit(&b, 1), length->ty);
    irb_br(&b, head, &next, 1);
    irb_at(&b, done);
    irb_store(&b, zero, count_addr, IR_F_TRIVIAL);
    return finish_array_mutation(&b, call, slow, fallback, join);
}

typedef struct TextSpan {
    const Ty *part, *slice, *index, *bits;
    const Dcl *bounds, *lower, *upper, *base, *raw, *value;
    IrValue *text, *bytes, *start, *end;
    /* Additional state for character splitting. */
    const Dcl *separator, *limit, *omit;
    IrValue *first, *pair, *max, *keep_empty;
} TextSpan;

/* Validate the stored bounds before projecting a slice of text or bytes. */
static bool text_slice_fields(IrModule *m, TextSpan *s, const Ty **base) {
    OneCx *cx = m->cx;
    DclList fields;
    if (!dcl_fields(cx, ty_decl(s->part), &fields) || fields.count != 1) return false;
    s->bounds = fields.items[0];
    s->slice = tl_field_type(cx, s->part, s->bounds, NULL);
    if (!is_swift_nominal(s->slice, "Slice") || !(ty_decl(s->slice)->flags & DCL_F_FROZEN) ||
        !dcl_fields(cx, ty_decl(s->slice), &fields) || fields.count != 3) return false;
    s->lower = fields.items[0];
    s->upper = fields.items[1];
    s->base = fields.items[2];
    const Ty *text = tl_field_type(cx, s->slice, s->base, NULL);
    s->index = tl_field_type(cx, s->slice, s->lower, NULL);
    if (!text || !sv_eq_cstr(s->lower->name, "_startIndex") ||
        !sv_eq_cstr(s->upper->name, "_endIndex") ||
        tl_field_type(cx, s->slice, s->upper, NULL) != s->index ||
        !ty_decl(s->index) || !dcl_is_known(cx, dcl_nominal(cx, ty_decl(s->index)), DCL_K_STRING) ||
        !sv_eq_cstr(ty_decl(s->index)->name, "Index") ||
        !dcl_fields(cx, ty_decl(s->index), &fields) || fields.count != 1) return false;
    s->raw = fields.items[0];
    s->bits = tl_field_type(cx, s->index, s->raw, NULL);
    const Ty *bi;
    StrView name;
    *base = text;
    return (ty_decl(s->index)->flags & DCL_F_FROZEN) && sv_eq_cstr(s->raw->name, "_rawBits") &&
           dcl_is_known(cx, ty_decl(s->bits), DCL_K_UINT64) &&
           is_swift_prim_int_struct(m, s->bits, &s->value, &bi, &name) && sv_eq_cstr(name, "Int64");
}

/* Split on an ASCII character in native ASCII text. The only multibyte
 * grapheme in that alphabet is CR LF. A lone CR or LF separator, foreign
 * storage and slices without aligned indices all take the original body. */
static bool text_split_fields(IrModule *m, const Dcl *decl, const IrSig *sig, TextSpan *s) {
    OneCx *cx = m->cx;
    const Dcl *owner = dcl_nominal(cx, decl);
    const DclParam *params;
    uint32_t count;
    if (!dcl_is_known(cx, owner, DCL_K_COLLECTION) || owner->image != decl->image ||
        !dcl_params(cx, decl, &params, &count) || count != 3 ||
        !sv_eq_cstr(params[0].label, "separator") || !sv_eq_cstr(params[1].label, "maxSplits") ||
        !sv_eq_cstr(params[2].label, "omittingEmptySubsequences") ||
        sig->rep != IR_REP_METHOD || sig->param_count != 4 || sig->result_count != 1 ||
        sig->async || sig->error || sig->generics || sig->coro != IR_CORO_NONE ||
        sig->params[0].conv != IR_INDIRECT_IN_GUARANTEED || sig->params[1].conv != IR_IN_TRIVIAL ||
        sig->params[2].conv != IR_IN_TRIVIAL || sig->params[3].conv != IR_INDIRECT_IN ||
        sig->results[0].conv != IR_OUT_OWNED ||
        !dcl_is_known(cx, ty_decl(sig->params[0].ty), DCL_K_CHARACTER) ||
        !dcl_is_known(cx, ty_decl(sig->params[1].ty), DCL_K_INT) ||
        !dcl_is_known(cx, ty_decl(sig->params[2].ty), DCL_K_BOOL) ||
        !is_swift_array(sig->results[0].ty, &s->part) ||
        !dcl_is_known(cx, ty_decl(sig->results[0].ty), DCL_K_ARRAY) ||
        !dcl_is_known(cx, ty_decl(s->part), DCL_K_SUBSTRING) ||
        !(ty_decl(s->part)->flags & DCL_F_FROZEN) ||
        !(ty_decl(sig->params[0].ty)->flags & DCL_F_FROZEN)) return false;

    const Ty *text;
    DclList fields;
    if (!text_slice_fields(m, s, &text) || !dcl_is_known(cx, ty_decl(text), DCL_K_STRING) ||
        !(ty_decl(text)->flags & DCL_F_FROZEN) || !is_swift_string_16(m, text) ||
        (sig->params[3].ty != text && sig->params[3].ty != s->part) ||
        !dcl_fields(cx, ty_decl(sig->params[0].ty), &fields) || fields.count != 1) return false;
    s->separator = fields.items[0];
    const Ty *bi;
    StrView name;
    return tl_field_type(cx, sig->params[0].ty, s->separator, NULL) == text &&
           is_swift_prim_int_struct(m, sig->params[1].ty, &s->limit, &bi, &name) &&
           sv_eq_cstr(name, "Int64") &&
           is_swift_prim_int_struct(m, sig->params[2].ty, &s->omit, &bi, &name) &&
           sv_eq_cstr(name, "Int1");
}

static IrValue *text_split_index(IrB *b, const TextSpan *s, IrValue *pos) {
    /* Encode a character- and scalar-aligned UTF-8 position. */
    const Ty *i64 = pos->ty;
    IrValue *shift = emit_word_bin(b, "shl_Int64", pos, irb_int(b, i64, 16), i64);
    IrValue *raw = emit_word_bin(b, "or_Int64", shift, irb_int(b, i64, 7), i64);
    IrValue *bits = irb_struct(b, s->bits, &raw, 1);
    return irb_struct(b, s->index, &bits, 1);
}

static IrValue *text_split_byte(IrB *b, const TextSpan *s, IrValue *pos) {
    IrValue *p = irb_inst(b, IR_INDEX_RAW_POINTER_OP, (IrValue *[]){s->bytes, pos},
                          2, NULL, NULL, 0)->results[0];
    return irb_load(b, irb_cast(b, IR_POINTER_TO_ADDRESS_OP, p, s->first->ty), IR_F_TRIVIAL);
}

/* Emit the same scan twice, first to count, then to initialize the
 * exact-size array. Only non-omitted pieces count towards maxSplits. */
static IrValue *text_split_scan(IrB *b, const TextSpan *s, IrValue *dest) {
    const Ty *i64 = s->start->ty, *i1 = s->pair->ty;
    IrValue *zero = irb_int(b, i64, 0), *one = irb_int(b, i64, 1);
    IrBlock *head = irb_block(b), *test = irb_block(b), *step = irb_block(b);
    IrBlock *hit = irb_block(b), *check = irb_block(b), *second = irb_block(b);
    IrBlock *sep = irb_block(b), *tail = irb_block(b), *piece = irb_block(b);
    IrBlock *emit = irb_block(b), *omit = irb_block(b), *join = irb_block(b);
    IrBlock *restart = irb_block(b), *done = irb_block(b);
    irb_br(b, head, (IrValue *[]){s->start, s->start, zero}, 3);
    IrValue *pos = irb_param(b, head, i64, false, IR_NONE);
    IrValue *lo = irb_param(b, head, i64, false, IR_NONE);
    IrValue *count = irb_param(b, head, i64, false, IR_NONE);
    irb_at(b, head);
    IrValue *within = emit_word_bin(b, "cmp_ult_Int64", pos, s->end, i1);
    IrValue *more = emit_word_bin(b, "cmp_ult_Int64", count, s->max, i1);
    irb_cond_br(b, emit_word_bin(b, "and_Int1", within, more, i1), test, tail);

    irb_at(b, test);
    IrValue *next = emit_word_bin(b, "add_Int64", pos, one, i64);
    IrValue *byte = text_split_byte(b, s, pos);
    irb_cond_br(b, emit_word_bin(b, "cmp_eq_Int8", byte, s->first, i1), hit, step);
    irb_at(b, hit);
    irb_cond_br(b, s->pair, check, sep);
    irb_at(b, check);
    irb_cond_br(b, emit_word_bin(b, "cmp_ult_Int64", next, s->end, i1), second, step);
    irb_at(b, second);
    IrValue *lf = irb_int(b, byte->ty, 10);
    irb_cond_br(b, emit_word_bin(b, "cmp_eq_Int8", text_split_byte(b, s, next), lf, i1), sep, step);
    irb_at(b, step);
    irb_br(b, head, (IrValue *[]){next, lo, count}, 3);

    irb_at(b, sep);
    irb_br(b, piece, (IrValue *[]){pos, irb_int(b, i1, 0)}, 2);
    irb_at(b, tail);
    irb_br(b, piece, (IrValue *[]){s->end, irb_int(b, i1, 1)}, 2);
    IrValue *hi = irb_param(b, piece, i64, false, IR_NONE);
    IrValue *last = irb_param(b, piece, i1, false, IR_NONE);
    irb_at(b, piece);
    IrValue *nonempty = emit_word_bin(b, "cmp_ne_Int64", lo, hi, i1);
    irb_cond_br(b, emit_word_bin(b, "or_Int1", nonempty, s->keep_empty, i1), emit, omit);
    irb_at(b, emit);
    if (dest) {
        IrValue *a = text_split_index(b, s, lo);
        IrValue *z = text_split_index(b, s, hi);
        IrValue *copy = irb_load(b, s->text, IR_F_COPY);
        IrValue *slice = irb_struct(b, s->slice, (IrValue *[]){a, z, copy}, 3);
        IrValue *part = irb_struct(b, s->part, &slice, 1);
        irb_store(b, part, irb_index_addr(b, dest, count), IR_F_INIT);
    }
    IrValue *inc = emit_word_bin(b, "add_Int64", count, one, i64);
    irb_br(b, join, &inc, 1);
    irb_at(b, omit);
    irb_br(b, join, &count, 1);
    IrValue *total = irb_param(b, join, i64, false, IR_NONE);
    irb_at(b, join);
    irb_cond_br(b, last, done, restart);
    irb_at(b, restart);
    IrValue *extra = irb_builtin(b, "zext_Int1_Int64", NULL, i64, &s->pair, 1);
    IrValue *after = emit_word_bin(b, "add_Int64", emit_word_bin(b, "add_Int64", hi, one, i64), extra, i64);
    irb_br(b, head, (IrValue *[]){after, after, total}, 3);
    irb_at(b, done);
    return total;
}

static IrValue *text_split_word(IrB *b, const char *op, IrValue *value, uint64_t mask) {
    return emit_word_bin(b, op, value, emit_word_lit(b, mask), value->ty);
}

static IrValue *text_split_tag(IrB *b, IrValue *value, uint64_t tag) {
    return emit_word_bin(b, "cmp_eq_Word", value, emit_word_lit(b, tag), ty_builtin(b->m->cx, "Int1"));
}

static IrValue *text_split_bound(IrB *b, const TextSpan *s, IrValue *slice, const Dcl *field,
                                 bool characters, IrValue **valid) {
    IrValue *idx = irb_field(b, slice, field);
    IrValue *raw = irb_field(b, irb_field(b, idx, s->raw), s->value);
    IrValue *bits = irb_load(b, raw, IR_F_TRIVIAL);
    const Ty *ty = bits->ty;
    /* Byte views may start inside a scalar. Both forms require an encoded
     * byte offset with no pending transcoding position. */
    uint32_t required = characters ? 7u : 4u;
    IrValue *tag = emit_word_bin(b, "and_Int64", bits, irb_int(b, ty, 0xC000u | required), ty);
    IrValue *aligned = emit_word_bin(b, "cmp_eq_Int64", tag, irb_int(b, ty, required), (*valid)->ty);
    *valid = emit_word_bin(b, "and_Int1", *valid, aligned, (*valid)->ty);
    return emit_word_bin(b, "lshr_Int64", bits, irb_int(b, ty, 16), ty);
}

/* The original body can remain the fallback without duplicating its
 * calls, cleanup or indirect parameter conventions. */
static IrBlock *move_entry_to_fallback(IrB *b) {
    IrBlock *entry = b->block;
    IrBlock *slow = irb_block(b);
    slow->first = entry->first;
    slow->last = entry->last;
    ir_opt_set_tail_block(slow->first, slow);
    entry->first = entry->last = NULL;
    return slow;
}

/* A native array of contiguous trivial elements can initialize an entire
 * raw buffer prefix in one copy. The iterator still owns the original array.
 * Keep the sequence body for nil, short or overlapping destinations. */
static bool try_specialize_buffer_init(IrModule *m, IrFunc *f) {
    const IrFunc *origin = f->spec_origin;
    const Dcl *d = origin ? origin->decl : NULL;
    const IrSig *sig = f->sig;
    OneCx *cx = m->cx;
    if (!m->opt_high_level || !origin || !origin->inlinable_ext || !ir_opt_module_mode(cx) ||
        !d || !d->image || d->kind != DCL_FUNC || !sv_eq_cstr(d->name, "initializeMemory") ||
        !sig || sig->rep != IR_REP_METHOD || sig->error || sig->async || sig->generics ||
        sig->coro != IR_CORO_NONE || sig->param_count != 3 || sig->result_count != 2 ||
        sig->params[0].conv != IR_IN_TRIVIAL || sig->params[1].conv != IR_INDIRECT_IN_GUARANTEED ||
        sig->params[2].conv != IR_IN_TRIVIAL || sig->results[0].conv != IR_INDIRECT_OUT ||
        sig->results[1].conv != IR_OUT_TRIVIAL) return false;

    const Ty *src = sig->params[1].ty, *raw = sig->params[2].ty, *elem;
    const Ty *iter = sig->results[0].ty, *buf = sig->results[1].ty;
    const DclParam *params;
    uint32_t count;
    if (!is_swift_nominal(raw, "UnsafeMutableRawBufferPointer") ||
        dcl_nominal(cx, d) != ty_decl(raw) || ty_decl(raw)->image != d->image ||
        !dcl_params(cx, d, &params, &count) || count != 2 ||
        !sv_eq_cstr(params[0].label, "as") || !sv_eq_cstr(params[1].label, "from") ||
        !is_swift_array(src, &elem) || !dcl_is_known(cx, ty_decl(src), DCL_K_ARRAY) ||
        !can_extract_array_raw_bits(m, src) || !is_trivial_fixed_ty(m, elem, NULL) ||
        !ty_is(sig->params[0].ty, TY_METATYPE) || sig->params[0].ty->as.inner != elem ||
        !is_swift_nominal(iter, "IndexingIterator") || iter->as.nominal.arg_count != 1 ||
        iter->as.nominal.args[0] != src || !is_swift_nominal(buf, "UnsafeMutableBufferPointer") ||
        buf->as.nominal.arg_count != 1 || buf->as.nominal.args[0] != elem) return false;
    const TlInfo *layout = tl_info(cx, elem, NULL);
    if (!layout->is.copyable || !layout->takable || layout->size != layout->stride) return false;

    DclList r, it, out, rp, tp;
    const Ty *ptr, *typed;
    const Dcl *some, *none;
    if (!(ty_decl(raw)->flags & DCL_F_FROZEN) || !(ty_decl(iter)->flags & DCL_F_FROZEN) ||
        !(ty_decl(buf)->flags & DCL_F_FROZEN) ||
        !dcl_fields(cx, ty_decl(raw), &r) || r.count != 2 ||
        !sv_eq_cstr(r.items[0]->name, "_position") || !sv_eq_cstr(r.items[1]->name, "_end") ||
        !dcl_fields(cx, ty_decl(iter), &it) || it.count != 2 ||
        tl_field_type(cx, iter, it.items[0], NULL) != src ||
        !dcl_fields(cx, ty_decl(buf), &out) || out.count != 2 ||
        !get_optional_cases(m, &some, &none)) return false;
    const Ty *position = tl_field_type(cx, raw, r.items[0], NULL);
    const Ty *base = tl_field_type(cx, buf, out.items[0], NULL);
    const Ty *integer = tl_field_type(cx, buf, out.items[1], NULL);
    const Ty *pointer = ty_builtin(cx, "RawPointer");
    if (!dcl_is_known(cx, ty_decl(integer), DCL_K_INT) ||
        tl_field_type(cx, iter, it.items[1], NULL) != integer ||
        tl_field_type(cx, raw, r.items[1], NULL) != position ||
        !is_swift_optional(position, &ptr) || !is_swift_optional(base, &typed) ||
        !dcl_is_known(cx, ty_decl(ptr), DCL_K_UNSAFE_MUTABLE_RAW_POINTER) ||
        !dcl_is_known(cx, ty_decl(typed), DCL_K_UNSAFE_MUTABLE_POINTER) ||
        typed->as.nominal.arg_count != 1 || typed->as.nominal.args[0] != elem ||
        !dcl_fields(cx, ty_decl(ptr), &rp) || rp.count != 1 ||
        !dcl_fields(cx, ty_decl(typed), &tp) || tp.count != 1 ||
        tl_field_type(cx, ptr, rp.items[0], NULL) != pointer ||
        tl_field_type(cx, typed, tp.items[0], NULL) != pointer) return false;

    IrBlock *entry = f->blocks.items[0];
    if (!entry->first || entry->params.count != 4) return false;
    IrB builder = {.m = m, .f = f, .block = entry, .loc = entry->first->loc, .implicit = true};
    IrB *b = &builder;
    IrValue **args = entry->params.items;
    IrBlock *slow = move_entry_to_fallback(b), *native = irb_block(b);
    IrBlock *start = irb_block(b), *bounds = irb_block(b), *copy = irb_block(b);
    IrValue *bits = emit_load_bridge_bits_from_addr(b, emit_bridge_raw_addr(b, args[2]));
    irb_cond_br(b, emit_is_nonnative_check(b, bits), slow, native);

    IrCase cases[] = {{.decl = some}, {.decl = none}};
    IrValue *a = irb_param(b, start, ptr, false, IR_NONE);
    IrValue *z = irb_param(b, bounds, ptr, false, IR_NONE);
    irb_at(b, native);
    irb_switch_enum(b, irb_field(b, args[3], r.items[0]), cases, (IrBlock *[]){start, slow}, 2);
    irb_at(b, start);
    irb_switch_enum(b, irb_field(b, args[3], r.items[1]), cases, (IrBlock *[]){bounds, slow}, 2);
    irb_at(b, bounds);
    const Ty *word = ty_builtin(cx, "Word"), *i1 = ty_builtin(cx, "Int1"), *i64 = ty_builtin(cx, "Int64");
    IrValue *n, *data;
    emit_array_base_and_count(b, bits, elem, &n, &data);
    IrValue *from = irb_inst(b, IR_ADDRESS_TO_POINTER_OP, &data, 1, NULL, NULL, 0)->results[0];
    IrValue *to = irb_field(b, a, rp.items[0]), *end = irb_field(b, z, rp.items[0]);
    IrValue *lo = irb_builtin(b, "ptrtoint_Word", NULL, word, &to, 1);
    IrValue *hi = irb_builtin(b, "ptrtoint_Word", NULL, word, &end, 1);
    IrValue *src_addr = irb_builtin(b, "ptrtoint_Word", NULL, word, &from, 1);
    IrValue *available = emit_word_bin(b, "sub_Word", hi, lo, word);
    IrValue *bytes = emit_word_bin(b, "mul_Word", n, emit_word_lit(b, layout->stride), word);
    IrValue *fits = emit_word_bin(b, "cmp_uge_Word", available, bytes, i1);
    IrValue *ordered = emit_word_bin(b, "cmp_uge_Word", hi, lo, i1);
    fits = emit_word_bin(b, "and_Int1", fits, ordered, i1);
    /* Both unsigned distances must cover the full copy, regardless of
     * which start address is smaller. */
    IrValue *gap1 = emit_word_bin(b, "sub_Word", src_addr, lo, word);
    IrValue *gap2 = emit_word_bin(b, "sub_Word", lo, src_addr, word);
    IrValue *before = emit_word_bin(b, "cmp_uge_Word", gap1, bytes, i1);
    IrValue *after = emit_word_bin(b, "cmp_uge_Word", gap2, bytes, i1);
    IrValue *apart = emit_word_bin(b, "and_Int1", before, after, i1);
    irb_cond_br(b, emit_word_bin(b, "and_Int1", fits, apart, i1), copy, slow);

    irb_at(b, copy);
    IrValue *len = irb_builtin(b, "zextOrBitCast_Word_Int64", NULL, i64, &bytes, 1);
    irb_builtin(b, "int_memcpy_RawPointer_RawPointer_Int64", NULL, NULL,
                (IrValue *[]){to, from, len, irb_int(b, i1, 0)}, 4);
    IrValue *idx = irb_builtin(b, "zextOrBitCast_Word_Int64", NULL, i64, &n, 1);
    IrValue *written = irb_struct(b, integer, &idx, 1);
    irb_copy_addr(b, args[2], irb_field(b, args[0], it.items[0]), IR_F_INIT);
    irb_store(b, written, irb_field(b, args[0], it.items[1]), IR_F_INIT);
    IrValue *bound = irb_enum(b, base, some, irb_struct(b, typed, &to, 1));
    irb_return(b, irb_struct(b, buf, (IrValue *[]){bound, written}, 2));
    ir_preds(f);
    return true;
}

/* For a pair of native arrays with an identical prefix, length alone can
 * answer these default comparisons. Unequal representations can still
 * compare equal, so keep the original comparison for the first mismatch.
 * Exclude arbitrary conformances, predicates and floating-point elements. */
static bool try_specialize_array_comparison(IrModule *m, IrFunc *f) {
    const IrFunc *origin = f->spec_origin;
    const Dcl *d = origin ? origin->decl : NULL;
    const IrSig *sig = f->sig;
    OneCx *cx = m->cx;
    if (!origin || !origin->inlinable_ext || !ir_opt_module_mode(cx) ||
        !d || !d->image || d->kind != DCL_FUNC || f->blocks.count != 1 ||
        !sig || sig->rep != IR_REP_METHOD || sig->error || sig->async || sig->generics ||
        sig->coro != IR_CORO_NONE || sig->param_count != 2 || sig->result_count != 1 ||
        sig->params[0].conv != IR_INDIRECT_IN_GUARANTEED ||
        sig->params[1].conv != IR_INDIRECT_IN_GUARANTEED ||
        sig->results[0].conv != IR_OUT_TRIVIAL ||
        !dcl_is_known(cx, ty_decl(sig->results[0].ty), DCL_K_BOOL)) return false;

    bool lex = sv_eq_cstr(d->name, "lexicographicallyPrecedes");
    bool prefix = sv_eq_cstr(d->name, "starts");
    if (!lex && !prefix && !sv_eq_cstr(d->name, "elementsEqual")) return false;
    const Dcl *owner = dcl_nominal(cx, d);
    const Ty *arr = sig->params[1].ty, *elem;
    if (!dcl_is_known(cx, owner, DCL_K_SEQUENCE) || owner->image != d->image ||
        arr != sig->params[0].ty || !is_swift_array(arr, &elem) ||
        !dcl_is_known(cx, ty_decl(arr), DCL_K_ARRAY) || !can_extract_array_raw_bits(m, arr))
        return false;
    const Dcl *el = ty_decl(elem);
    uint32_t size;
    if (dcl_is_known(cx, el, DCL_K_STRING)) size = 16;
    else if (dcl_is_known(cx, el, DCL_K_SUBSTRING)) size = 32;
    else if (dcl_is_known(cx, el, DCL_K_INT) || dcl_is_known(cx, el, DCL_K_UINT) ||
             dcl_is_known(cx, el, DCL_K_INT64) || dcl_is_known(cx, el, DCL_K_UINT64)) size = 8;
    else return false;
    const TlInfo *info = tl_info(cx, elem, NULL);
    if (!info || !info->is.known || !info->fixed || !info->takable ||
        !(el->flags & DCL_F_FROZEN) || info->size != size || info->stride != size ||
        info->align != 8) return false;

    IrBlock *entry = f->blocks.items[0];
    if (entry->params.count != 2 || !entry->first) return false;
    IrB builder = {.m = m, .f = f, .block = entry, .loc = entry->first->loc, .implicit = true};
    IrB *b = &builder;
    IrBlock *slow = move_entry_to_fallback(b), *native = irb_block(b);
    const Ty *i1 = ty_builtin(cx, "Int1"), *word = ty_builtin(cx, "Word");
    IrValue *a = emit_load_bridge_bits_from_addr(b, emit_bridge_raw_addr(b, entry->params.items[1]));
    IrValue *z = emit_load_bridge_bits_from_addr(b, emit_bridge_raw_addr(b, entry->params.items[0]));
    IrValue *foreign = emit_word_bin(b, "or_Int1", emit_is_nonnative_check(b, a),
                                      emit_is_nonnative_check(b, z), i1);
    irb_cond_br(b, foreign, slow, native);

    IrBlock *test = irb_block(b), *compare = irb_block(b), *step = irb_block(b), *done = irb_block(b);
    irb_at(b, native);
    IrValue *na, *nz, *pa, *pz;
    emit_array_base_and_count(b, a, word, &na, &pa);
    emit_array_base_and_count(b, z, word, &nz, &pz);
    IrValue *answer = emit_word_bin(b, lex ? "cmp_ult_Word" : prefix ? "cmp_uge_Word" : "cmp_eq_Word",
                                    na, nz, i1);
    IrValue *same = emit_word_bin(b, "cmp_eq_Word", a, z, i1);
    IrValue *zero = emit_word_lit(b, 0);
    IrValue *n = nz;
    if (lex) {
        IrBlock *shorter = irb_block(b), *longer = irb_block(b), *join = irb_block(b);
        n = irb_param(b, join, word, false, IR_NONE);
        irb_cond_br(b, answer, shorter, longer);
        irb_at(b, shorter);
        irb_br(b, join, &na, 1);
        irb_at(b, longer);
        irb_br(b, join, &nz, 1);
        irb_at(b, join);
    } else {
        IrBlock *fits = irb_block(b);
        irb_cond_br(b, answer, fits, done);
        irb_at(b, fits);
    }
    IrValue *limit = emit_word_bin(b, "mul_Word", n, emit_word_lit(b, size / 8), word);
    IrBlock *start = irb_block(b);
    irb_cond_br(b, same, done, start);
    irb_at(b, start);
    irb_br(b, test, &zero, 1);
    IrValue *idx = irb_param(b, test, word, false, IR_NONE);
    irb_at(b, test);
    IrValue *more = emit_word_bin(b, "cmp_ult_Word", idx, limit, i1);
    irb_cond_br(b, more, compare, done);
    irb_at(b, compare);
    IrValue *p = irb_index_addr(b, pa, idx), *q = irb_index_addr(b, pz, idx);
    IrValue *same_word = emit_word_bin(b, "cmp_eq_Word", irb_load(b, p, IR_F_TRIVIAL),
                                       irb_load(b, q, IR_F_TRIVIAL), i1);
    irb_cond_br(b, same_word, step, slow);
    irb_at(b, step);
    IrValue *next = emit_word_bin(b, "add_Word", idx, emit_word_lit(b, 1), word);
    irb_br(b, test, &next, 1);
    irb_at(b, done);
    irb_return(b, irb_struct(b, sig->results[0].ty, &answer, 1));
    ir_preds(f);
    return true;
}

static bool view_array_allocator(IrModule *m, const Ty *arr, const Ty *elem,
                                 IrFunc **fn, const Substs **args) {
    OneCx *cx = m->cx;
    IrFunc *alloc = ir_find_func(m, k_sym_alloc_uninit_array);
    if (!alloc) alloc = get_or_make_alloc_uninit_array(m, arr);
    if (!alloc || alloc->refused || alloc->is_dynamic_replaceable || !alloc->sig || !alloc->sig->generics ||
        alloc->sig->generics->param_count != 1 || alloc->sig->generics->conf_count ||
        alloc->sig->param_count != 1 || alloc->sig->result_count != 2) return false;
    const Substs *subs = ty_substs(cx, alloc->sig->generics, &elem, NULL);
    const IrSig *as = subs ? ir_sig_subst(cx, alloc->sig, subs, NULL) : NULL;
    if (!as || as->generics || as->error || as->async || as->coro != IR_CORO_NONE ||
        as->params[0].ty != ty_builtin(cx, "Word") || as->params[0].conv != IR_IN_TRIVIAL ||
        as->results[0].ty != arr || as->results[0].conv != IR_OUT_OWNED ||
        as->results[1].ty != ty_builtin(cx, "RawPointer") || as->results[1].conv != IR_OUT_TRIVIAL)
        return false;
    *fn = alloc;
    *args = subs;
    return true;
}

static IrInst *allocate_view_array(IrB *b, IrFunc *alloc, const Substs *subs, IrValue *count) {
    const Ty *word = ty_builtin(b->m->cx, "Word");
    IrValue *n = irb_builtin(b, "zextOrBitCast_Int64_Word", NULL, word, &count, 1);
    return irb_inst(b, IR_APPLY_OP, (IrValue *[]){irb_func_ref(b, alloc), n},
                    2, &(IrAttrs){.subs = subs}, NULL, 0);
}

/* Project inline or contiguous bytes without releasing the source. A
 * character scan also requires ASCII storage and aligned endpoints. */
static void text_span_bytes(IrB *b, TextSpan *s, IrValue *source, bool characters,
                            IrValue *ok, IrBlock *fast, IrBlock *slow) {
    OneCx *cx = b->m->cx;
    const Ty *i1 = ty_builtin(cx, "Int1"), *i64 = ty_builtin(cx, "Int64");
    const Ty *word = ty_builtin(cx, "Word"), *ptr = ty_builtin(cx, "RawPointer");
    IrValue *zero = irb_int(b, i64, 0);
    IrValue *slice = source->ty == s->part ? irb_field(b, source, s->bounds) : NULL;
    s->text = slice ? irb_field(b, slice, s->base) : source;
    IrValue *flags, *object;
    emit_read_str_arg_words(b, s->text, &flags, &object);
    const uint64_t required = characters ? UINT64_C(0x9000000000000000) : UINT64_C(0x1000000000000000);
    IrValue *contiguous = text_split_tag(b, text_split_word(b, "and_Word", flags, required), required);
    IrValue *native = text_split_tag(b, text_split_word(b, "and_Word", object,
                                                       UINT64_C(0x7000000000000000)), 0);
    IrValue *tag = text_split_word(b, "and_Word", object, UINT64_C(0xF000000000000000));
    IrValue *small = text_split_tag(b, tag, UINT64_C(0xE000000000000000));
    if (!characters) {
        IrValue *other = text_split_tag(b, tag, UINT64_C(0xA000000000000000));
        small = emit_word_bin(b, "or_Int1", small, other, i1);
    }
    IrValue *large = emit_word_bin(b, "and_Int1", contiguous, native, i1);
    IrValue *supported = emit_word_bin(b, "or_Int1", small, large, i1);
    IrBlock *choose = irb_block(b), *in_place = irb_block(b), *heap = irb_block(b);
    IrBlock *bounds = irb_block(b);
    irb_cond_br(b, emit_word_bin(b, "and_Int1", ok, supported, i1), choose, slow);
    irb_at(b, choose);
    irb_cond_br(b, small, in_place, heap);
    irb_at(b, in_place);
    IrValue *inline_addr = irb_inst(b, IR_ADDRESS_TO_POINTER_OP, &s->text, 1, NULL, NULL, 0)->results[0];
    IrValue *top = text_split_word(b, "lshr_Word", object, 56);
    IrValue *short_len = text_split_word(b, "and_Word", top, 15);
    irb_br(b, bounds, (IrValue *[]){inline_addr, short_len}, 2);
    irb_at(b, heap);
    IrValue *addr = text_split_word(b, "and_Word", object, UINT64_C(0x00FFFFFFFFFFFFFF));
    IrValue *base = irb_builtin(b, "inttoptr_Word", NULL, ptr, &addr, 1);
    IrValue *bytes = irb_inst(b, IR_INDEX_RAW_POINTER_OP, (IrValue *[]){base, irb_int(b, i64, 32)},
                              2, NULL, NULL, 0)->results[0];
    IrValue *long_len = text_split_word(b, "and_Word", flags, UINT64_C(0x0000FFFFFFFFFFFF));
    irb_br(b, bounds, (IrValue *[]){bytes, long_len}, 2);
    s->bytes = irb_param(b, bounds, ptr, false, IR_NONE);
    IrValue *length = irb_param(b, bounds, word, false, IR_NONE);
    irb_at(b, bounds);
    IrValue *len = irb_builtin(b, "zextOrBitCast_Word_Int64", NULL, i64, &length, 1);
    ok = irb_int(b, i1, 1);
    s->start = slice ? text_split_bound(b, s, slice, s->lower, characters, &ok) : zero;
    s->end = slice ? text_split_bound(b, s, slice, s->upper, characters, &ok) : len;
    if (slice) {
        IrValue *ordered = emit_word_bin(b, "cmp_ule_Int64", s->start, s->end, i1);
        IrValue *inside = emit_word_bin(b, "cmp_ule_Int64", s->end, len, i1);
        ok = emit_word_bin(b, "and_Int1", ok, emit_word_bin(b, "and_Int1", ordered, inside, i1), i1);
    }
    if (!characters) {
        /* An empty array need not have a writable element address. */
        IrValue *nonempty = emit_word_bin(b, "cmp_ne_Int64", s->start, s->end, i1);
        ok = emit_word_bin(b, "and_Int1", ok, nonempty, i1);
    }
    irb_cond_br(b, ok, fast, slow);
}

static bool try_specialize_text_split(IrModule *m, IrFunc *f) {
    OneCx *cx = m->cx;
    const IrFunc *orig = f->spec_origin;
    if (!orig || f->blocks.count != 1 || !ir_opt_module_mode(cx) ||
        !orig->inlinable_ext || !orig->decl || !orig->decl->image ||
        orig->decl->kind != DCL_FUNC || !sv_eq_cstr(orig->decl->name, "split") ||
        !f->sig || f->blocks.items[0]->params.count != 4) return false;
    TextSpan s = {0};
    uint32_t mark = one_mark(cx);
    IrFunc *alloc;
    const Substs *subs;
    if (!text_split_fields(m, orig->decl, f->sig, &s) ||
        !view_array_allocator(m, f->sig->results[0].ty, s.part, &alloc, &subs) ||
        !one_clean_since(cx, mark)) {
        cx->refusals.count = mark;
        return false;
    }
    const Ty *i1 = ty_builtin(cx, "Int1"), *i64 = ty_builtin(cx, "Int64");
    IrBlock *entry = f->blocks.items[0];
    IrB builder = {.m = m, .f = f, .block = entry, .loc = entry->first->loc, .implicit = true};
    IrB *b = &builder;
    IrBlock *slow = move_entry_to_fallback(b), *fast = irb_block(b);
    IrValue **args = entry->params.items;
    IrValue *sep = irb_field(b, args[0], s.separator);
    IrValue *a, *z;
    emit_read_str_arg_words(b, sep, &a, &z);
    IrValue *single = text_split_tag(b, z, UINT64_C(0xE100000000000000));
    IrValue *first = text_split_word(b, "and_Word", a, 255);
    IrValue *cr = text_split_tag(b, first, 13), *lf = text_split_tag(b, first, 10);
    IrValue *newline = emit_word_bin(b, "or_Int1", cr, lf, i1);
    IrValue *plain = emit_word_bin(b, "xor_Int1", newline, irb_int(b, i1, 1), i1);
    single = emit_word_bin(b, "and_Int1", single, plain, i1);
    IrValue *two = text_split_tag(b, z, UINT64_C(0xE200000000000000));
    s.pair = emit_word_bin(b, "and_Int1", two, text_split_tag(b, a, 0x0A0D), i1);
    IrValue *ok = emit_word_bin(b, "or_Int1", single, s.pair, i1);
    s.first = irb_builtin(b, "trunc_Word_Int8", NULL, ty_builtin(cx, "Int8"), &a, 1);
    s.max = irb_field(b, args[1], s.limit);
    s.keep_empty = emit_word_bin(b, "xor_Int1", irb_field(b, args[2], s.omit), irb_int(b, i1, 1), i1);
    IrValue *zero = irb_int(b, i64, 0);
    IrValue *valid_limit = emit_word_bin(b, "cmp_sge_Int64", s.max, zero, i1);
    ok = emit_word_bin(b, "and_Int1", ok, valid_limit, i1);

    text_span_bytes(b, &s, args[3], true, ok, fast, slow);
    irb_at(b, fast);
    IrValue *count = text_split_scan(b, &s, NULL);
    IrInst *result = allocate_view_array(b, alloc, subs, count);
    IrValue *dest = irb_cast(b, IR_POINTER_TO_ADDRESS_OP, result->results[1], s.part);
    (void)text_split_scan(b, &s, dest);
    irb_destroy_addr(b, args[3]);
    irb_return(b, result->results[0]);
    ir_preds(f);
    return true;
}

/* Array.init from a byte view can copy the exact code units, including
 * partial scalars at slice boundaries. Only accept the frozen view that
 * stores the same single payload as the native string. */
static bool text_byte_view(IrModule *m, const Ty *view, TextSpan *s) {
    OneCx *cx = m->cx;
    const Dcl *d = ty_decl(view);
    if (!d || !d->image || !sv_eq_cstr(d->name, "UTF8View") || !(d->flags & DCL_F_FROZEN))
        return false;
    if (dcl_is_known(cx, dcl_nominal(cx, d), DCL_K_SUBSTRING)) {
        s->part = view;
        if (!text_slice_fields(m, s, &view)) return false;
        d = ty_decl(view);
    }
    const Dcl *string = dcl_known(cx, DCL_K_STRING);
    DclList v, t;
    if (!d || !d->image || !string || d->image != string->image ||
        dcl_nominal(cx, d) != string || !sv_eq_cstr(d->name, "UTF8View") ||
        !(d->flags & DCL_F_FROZEN) || !(string->flags & DCL_F_FROZEN) ||
        !dcl_fields(cx, d, &v) || v.count != 1 || !dcl_fields(cx, string, &t) || t.count != 1 ||
        !sv_eq_cstr(v.items[0]->name, "_guts") || !sv_eq_cstr(t.items[0]->name, "_guts")) return false;
    const Ty *text = ty_nominal(cx, string, NULL, 0);
    const TlInfo *info = tl_info(cx, view, NULL);
    const Ty *guts = tl_field_type(cx, view, v.items[0], NULL);
    return is_swift_string_16(m, text) && info && info->fixed && info->size == 16 &&
           info->stride == 16 && info->align == 8 && guts &&
           guts == tl_field_type(cx, text, t.items[0], NULL);
}

static IrFunc *array_allocation_size(IrModule *m) {
    IrSlotTy arg = {.ty = ty_builtin(m->cx, "RawPointer"), .conv = IR_IN_TRIVIAL};
    IrSlotTy result = {.ty = ty_builtin(m->cx, "Int64"), .conv = IR_OUT_TRIVIAL};
    const IrSig *sig = ir_sig(m->cx, &(IrSig){
        .rep = IR_REP_C, .params = &arg, .param_count = 1, .results = &result, .result_count = 1,
    });
    if (!sig) return NULL;
    IrFunc *fn = ir_find_func(m, "malloc_size");
    if (fn) return fn->is_declaration && fn->sig == sig ? fn : NULL;
    return ir_func(m, "malloc_size", IR_EXTERNAL, sig, NULL);
}

/* The uninitialized array intrinsic records the requested count. Native
 * collection copies expose capacity rounded to the actual heap allocation.
 * All callers prove nonempty storage and at most 16-byte alignment. */
static void set_copy_capacity(IrB *b, IrFunc *size, IrValue *data, IrValue *bytes, uint32_t stride) {
    const Ty *i64 = bytes->ty;
    IrValue *header = irb_int(b, i64, SPEC_ARRAY_ELEMS_OFFSET);
    IrValue *back = irb_int(b, i64, -SPEC_ARRAY_ELEMS_OFFSET);
    IrValue *obj = irb_inst(b, IR_INDEX_RAW_POINTER_OP, (IrValue *[]){data, back}, 2, NULL, NULL, 0)->results[0];
    IrValue *total = irb_apply(b, irb_func_ref(b, size), NULL, &obj, 1, 0);
    IrValue *used = emit_word_bin(b, "add_Int64", bytes, header, i64);
    IrBlock *extra = irb_block(b), *done = irb_block(b);
    irb_cond_br(b, emit_word_bin(b, "cmp_ugt_Int64", total, used, ty_builtin(b->m->cx, "Int1")), extra, done);
    irb_at(b, extra);
    IrValue *room = emit_word_bin(b, "sub_Int64", total, header, i64);
    IrValue *capacity = emit_word_bin(b, "udiv_Int64", room, irb_int(b, i64, stride), i64);
    IrValue *value = emit_word_bin(b, "shl_Int64", capacity, irb_int(b, i64, 1), i64);
    IrValue *addr = emit_dict_field_addr(b, obj, SPEC_ARRAY_CAP_OFFSET, i64);
    IrValue *flags = emit_word_bin(b, "and_Int64", irb_load(b, addr, IR_F_TRIVIAL), irb_int(b, i64, 1), i64);
    irb_store(b, emit_word_bin(b, "or_Int64", value, flags, i64), addr, IR_F_TRIVIAL);
    irb_br(b, done, NULL, 0);
    irb_at(b, done);
}

static bool try_specialize_view_array(IrModule *m, IrFunc *f, IrInst *call, Arena *arena,
                                      IrInst **slow) {
    if ((call->at.flags & IR_F_IMPLICIT) || call->operand_count != 3 || call->result_count != 1 ||
        !call->at.subs || !call->at.subs->sig || call->at.subs->sig->param_count != 2 ||
        call->at.sig || !ir_opt_module_mode(m->cx)) return false;
    IrInst *ref = call->operands[0]->def;
    const IrFunc *fn = ref && ref->op == IR_FUNCTION_REF_OP ? ref->at.func : NULL;
    if (!fn || fn->is_dynamic_replaceable || !fn->decl || !fn->decl->image || !fn->symbol ||
        strcmp(fn->symbol, "$sSaySayxGqd__c7ElementQyd__RszSTRd__lufC") ||
        !fn->sig || fn->sig->rep != IR_REP_METHOD || fn->sig->error || fn->sig->async ||
        fn->sig->coro != IR_CORO_NONE || fn->sig->param_count != 2 ||
        fn->sig->params[0].conv != IR_INDIRECT_IN || fn->sig->params[1].conv != IR_IN_TRIVIAL ||
        fn->sig->result_count != 1 || fn->sig->results[0].conv != IR_OUT_OWNED) return false;
    IrValue *src = call->operands[1], *out = call->results[0];
    OneCx *cx = m->cx;
    const Ty *elem;
    if (!src->is_addr || out->own != IR_OWNED || is_value_scope_pinned(m, f, out) ||
        !is_swift_array(out->ty, &elem) || !dcl_is_known(cx, ty_decl(out->ty), DCL_K_ARRAY) ||
        fn->decl->image != ty_decl(out->ty)->image ||
        elem != call->at.subs->types[0] || src->ty != call->at.subs->types[1]) return false;
    TextSpan s = {0};
    IrFunc *alloc, *size;
    const Substs *subs;
    uint32_t mark = one_mark(cx);
    const TlInfo *info = array_copy_layout(m, elem);
    bool slice = matches_array_slice_layout(cx, src->ty, out->ty, elem);
    if (!info || (!slice && (!dcl_is_known(cx, ty_decl(elem), DCL_K_UINT8) ||
                            info->size != 1 || info->stride != 1 || !text_byte_view(m, src->ty, &s))) ||
        !view_array_allocator(m, out->ty, elem, &alloc, &subs) ||
        !(size = array_allocation_size(m)) || !one_clean_since(cx, mark)) {
        cx->refusals.count = mark;
        return false;
    }
    IrB builder = {.m = m, .f = f, .block = call->block, .loc = call->loc, .scope = call->scope};
    IrB *b = &builder;
    IrBlock *join = irb_block(b), *generic = irb_block(b), *fast = irb_block(b);
    replace_value_and_scopes(f, arena, out, irb_param(b, join, out->ty, false, IR_OWNED));
    split_block_after(f, call, join);
    const Ty *i1 = ty_builtin(cx, "Int1"), *i64 = ty_builtin(cx, "Int64");
    IrValue *count, *from;
    IrInst *a;
    if (slice) {
        /* Full slices can share the allocation, including its spare capacity.
         * Only allocate and copy for a proper nonempty subrange. */
        const Ty *word = ty_builtin(cx, "Word");
        IrBlock *native = irb_block(b);
        IrValue *start, *end, *total, *elements;
        IrValue *owner = emit_load_word_at_off(b, src, SPEC_SLICE_OWNER_OFFSET);
        IrValue *skip = skip_slice_copy(b, src, &start, &end);
        IrValue *bad = emit_is_nonnative_check(b, owner);
        irb_cond_br(b, emit_word_bin(b, "or_Int1", skip, bad, i1), generic, native);
        irb_at(b, native);
        emit_array_base_and_count(b, owner, elem, &total, &elements);
        IrValue *n = emit_word_bin(b, "sub_Word", end, start, word);
        irb_cond_br(b, emit_word_bin(b, "cmp_ult_Word", n, total, i1), fast, generic);
        irb_at(b, fast);
        count = irb_builtin(b, "zextOrBitCast_Word_Int64", NULL, i64, &n, 1);
        a = allocate_view_array(b, alloc, subs, count);
        IrValue *base = emit_load_word_at_off(b, src, SPEC_SLICE_BASE_OFFSET);
        IrValue *first = slice_first_address(b, base, elem, start);
        from = irb_inst(b, IR_ADDRESS_TO_POINTER_OP, &first, 1, NULL, NULL, 0)->results[0];
    } else {
        text_span_bytes(b, &s, src, false, irb_int(b, i1, 1), fast, generic);
        irb_at(b, fast);
        count = emit_word_bin(b, "sub_Int64", s.end, s.start, i64);
        a = allocate_view_array(b, alloc, subs, count);
        from = irb_inst(b, IR_INDEX_RAW_POINTER_OP, (IrValue *[]){s.bytes, s.start},
                        2, NULL, NULL, 0)->results[0];
    }
    IrValue *bytes = info->stride == 1 ? count :
        emit_word_bin(b, "mul_Int64", count, irb_int(b, i64, info->stride), i64);
    set_copy_capacity(b, size, a->results[1], bytes, info->stride);
    irb_builtin(b, "int_memcpy_RawPointer_RawPointer_Int64", NULL, NULL,
                (IrValue *[]){a->results[1], from, bytes, irb_int(b, i1, 0)}, 4);
    irb_destroy_addr(b, src);
    irb_br(b, join, &a->results[0], 1);
    irb_at(b, generic);
    if (!clone_call_into_block(b, call, slow) || !*slow) { f->refused = true; return false; }
    (*slow)->at.flags |= IR_F_IMPLICIT;
    irb_br(b, join, (*slow)->results, 1);
    for (uint32_t k = 0; k < call->operand_count; k++) call->operands[k]->uses--;
    ir_preds(f);
    return true;
}

/* Limit the extra copy path to local buffers initialized from a copy.
 * In-place updates of long-lived fields rarely need a second allocation. */
static bool is_local_array_copy(IrValue *addr) {
    if (addr->def && addr->def->op == IR_BEGIN_ACCESS_OP) addr = addr->def->operands[0];
    if (!addr->def || addr->def->op != IR_ALLOC_STACK_OP) return false;
    for (IrInst *i = addr->def->next; i; i = i->next) {
        if ((i->op != IR_STORE_OP && i->op != IR_COPY_ADDR_OP) || i->operands[1] != addr) continue;
        if (!(i->at.flags & IR_F_INIT)) return false;
        if (i->op == IR_COPY_ADDR_OP) return !(i->at.flags & IR_F_TAKE);
        const IrInst *src = i->operands[0]->def;
        return src && (src->op == IR_COPY_VALUE_OP || (src->op == IR_LOAD_OP && (src->at.flags & IR_F_COPY)));
    }
    return false;
}

/* A failed uniqueness test followed by one trivial subscript store needs
 * a copy of the live elements, with no spare capacity requirement. Keep
 * the original coroutine for foreign storage and invalid indices. */
static bool try_specialize_shared_store(IrModule *m, IrFunc *f, IrInst *begin) {
    if (begin->op != IR_BEGIN_APPLY_OP || begin != begin->block->first ||
        begin->operand_count != 3 || begin->result_count != 2 ||
        begin->at.sig || !begin->at.subs || !begin->at.subs->sig ||
        begin->at.subs->sig->param_count != 1 || !ir_opt_module_mode(m->cx)) return false;
    IrInst *store = begin->next, *end = store ? store->next : NULL;
    IrInst *exit = end ? end->next : NULL;
    if (!store || store->op != IR_STORE_OP || !(store->at.flags & IR_F_TRIVIAL) ||
        store->operands[1] != begin->results[0] || begin->results[0]->uses != 1 ||
        !end || end->op != IR_END_APPLY_OP || end->operand_count != 1 ||
        end->operands[0] != begin->results[1] || begin->results[1]->uses != 1 ||
        !exit || exit->op != IR_BR_OP || exit->at.succ_count != 1 || exit->at.succs[0].count)
        return false;
    const IrInst *ref = begin->operands[0]->def;
    const IrFunc *fn = ref && ref->op == IR_FUNCTION_REF_OP ? ref->at.func : NULL;
    const Dcl *d = fn ? fn->decl : NULL;
    if (!d || !d->image || d->kind != DCL_ACCESSOR || d->acc != DCL_MODIFY ||
        !d->parent || d->parent->kind != DCL_SUBSCRIPT || fn->is_dynamic_replaceable ||
        !fn->sig || fn->sig->rep != IR_REP_METHOD || fn->sig->param_count != 2 ||
        fn->sig->params[0].conv != IR_IN_TRIVIAL || fn->sig->params[1].conv != IR_INDIRECT_INOUT ||
        fn->sig->coro != IR_CORO_YIELD_ONCE || fn->sig->yield_count != 1 ||
        fn->sig->yields[0].conv != IR_INDIRECT_INOUT || fn->sig->result_count ||
        fn->sig->error || fn->sig->async) return false;
    OneCx *cx = m->cx;
    IrValue *index = begin->operands[1], *dst = begin->operands[2];
    const Ty *elem, *bi;
    const Dcl *field;
    StrView name;
    if (index->is_addr || !dst->is_addr || !is_swift_array(dst->ty, &elem) || !is_local_array_copy(dst) ||
        begin->at.subs->types[0] != elem || store->operands[0]->ty != elem ||
        !dcl_is_known(cx, ty_decl(dst->ty), DCL_K_ARRAY) ||
        dcl_nominal(cx, d) != ty_decl(dst->ty) || d->image != ty_decl(dst->ty)->image ||
        !dcl_is_known(cx, ty_decl(index->ty), DCL_K_INT) ||
        !is_swift_prim_int_struct(m, index->ty, &field, &bi, &name) ||
        !sv_eq_cstr(name, "Int64") || !can_extract_array_raw_bits(m, dst->ty)) return false;
    const TlInfo *layout = array_copy_layout(m, elem);
    if (!layout) return false;

    /* Only rewrite the false edge for this exact buffer. The decision
     * and the store must be adjacent, with no intervening effects. */
    IrBlock *bb = begin->block;
    ir_preds(f);
    if (bb->preds.count != 1) return false;
    IrInst *branch = bb->preds.items[0]->last;
    if (!branch || branch->op != IR_COND_BR_OP || !(branch->at.flags & IR_F_IMPLICIT) ||
        branch->at.succs[1].block != bb || branch->at.succs[0].block == bb ||
        !branch->prev || branch->prev->op != IR_IS_UNIQUE_OP ||
        branch->operands[0] != branch->prev->results[0]) return false;
    IrValue *raw = branch->prev->operands[0], *root = raw;
    while (root->def && root->def->op == IR_STRUCT_ELEMENT_ADDR_OP && root != dst)
        root = root->def->operands[0];
    if (root != dst || raw->ty != ty_builtin(cx, "BridgeObject")) return false;
    IrFunc *alloc;
    const Substs *subs;
    uint32_t mark = one_mark(cx);
    IrFunc *size = array_allocation_size(m);
    if (!size || !view_array_allocator(m, dst->ty, elem, &alloc, &subs) || !one_clean_since(cx, mark)) {
        cx->refusals.count = mark;
        return false;
    }
    IrB b = {.m = m, .f = f, .block = bb, .loc = begin->loc, .scope = begin->scope};
    IrBlock *native = irb_block(&b), *copy = irb_block(&b), *fallback = irb_block(&b);
    fallback->first = begin;
    fallback->last = exit;
    ir_opt_set_tail_block(begin, fallback);
    bb->first = bb->last = NULL;
    IrValue *bits = emit_load_bridge_bits_from_addr(&b, raw);
    irb_cond_br(&b, emit_is_nonnative_check(&b, bits), fallback, native);

    irb_at(&b, native);
    const Ty *i1 = ty_builtin(cx, "Int1");
    IrValue *n, *elements;
    emit_array_base_and_count(&b, bits, elem, &n, &elements);
    IrValue *count = irb_builtin(&b, "zextOrBitCast_Word_Int64", NULL, bi, &n, 1);
    IrValue *i = irb_field(&b, index, field);
    irb_cond_br(&b, emit_word_bin(&b, "cmp_ult_Int64", i, count, i1), copy, fallback);
    irb_at(&b, copy);
    IrInst *a = allocate_view_array(&b, alloc, subs, count);
    IrValue *bytes = emit_word_bin(&b, "mul_Int64", count, irb_int(&b, bi, layout->stride), bi);
    set_copy_capacity(&b, size, a->results[1], bytes, layout->stride);
    IrValue *src = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &elements, 1, NULL, NULL, 0)->results[0];
    irb_builtin(&b, "int_memcpy_RawPointer_RawPointer_Int64", NULL, NULL,
                (IrValue *[]){a->results[1], src, bytes, irb_int(&b, i1, 0)}, 4);
    IrValue *base = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, a->results[1], elem);
    irb_store(&b, store->operands[0], irb_index_addr(&b, base, i), IR_F_TRIVIAL);
    irb_store(&b, a->results[0], dst, IR_F_ASSIGN);
    irb_br(&b, exit->at.succs[0].block, NULL, 0);
    ir_preds(f);
    return true;
}

/* Read a byte from an inline string. The size and tag check dominates
 * every variable index. Byte zero is inside the storage even when empty. */
static IrValue *parse_byte(IrB *b, IrValue *base, IrValue *index) {
    if (index)
        base = irb_inst(b, IR_INDEX_RAW_POINTER_OP, (IrValue *[]){base, index}, 2, NULL, NULL, 0)->results[0];
    IrValue *addr = irb_cast(b, IR_POINTER_TO_ADDRESS_OP, base, ty_builtin(b->m->cx, "Int8"));
    IrValue *byte = irb_load(b, addr, IR_F_TRIVIAL);
    return irb_builtin(b, "zext_Int8_Int64", NULL, ty_builtin(b->m->cx, "Int64"), &byte, 1);
}

/* Group up to eight ASCII digits in one word. Shift off any sign and
 * zero-pad the high-order digits. Both shift counts are in 0...56. */
static void parse_digit_word(IrB *b, IrValue *text, IrValue *len, IrValue *idx,
                             uint64_t radix, IrBlock *done, IrBlock *fallback) {
    const Ty *i64 = len->ty, *i1 = ty_builtin(b->m->cx, "Int1");
    IrValue *eight = irb_int(b, i64, 8);
    IrValue *n = emit_word_bin(b, "sub_Int64", len, idx, i64);
    IrValue *pad = emit_word_bin(b, "sub_Int64", eight, n, i64);
    IrValue *drop = emit_word_bin(b, "mul_Int64", idx, eight, i64);
    IrValue *shift = emit_word_bin(b, "mul_Int64", pad, eight, i64);
    IrValue *lo = emit_load_word_at_off(b, text, 0);
    IrValue *v = irb_builtin(b, "zextOrBitCast_Word_Int64", NULL, i64, &lo, 1);
    const uint64_t ones = UINT64_C(0x0101010101010101);
    v = emit_word_bin(b, "xor_Int64", v, irb_int(b, i64, ones * '0'), i64);
    v = emit_word_bin(b, "lshr_Int64", v, drop, i64);
    v = emit_word_bin(b, "shl_Int64", v, shift, i64);

    /* ASCII leaves the top bit clear. Adding the bias sets it exactly for
     * bytes outside the radix, without carrying into a neighboring byte. */
    IrValue *bias = irb_int(b, i64, ones * (128 - radix));
    IrValue *test = emit_word_bin(b, "add_Int64", v, bias, i64);
    test = emit_word_bin(b, "and_Int64", test, irb_int(b, i64, (int64_t)(ones * 128)), i64);
    IrBlock *combine = irb_block(b);
    irb_cond_br(b, emit_word_bin(b, "cmp_eq_Int64", test, irb_int(b, i64, 0), i1), combine, fallback);
    irb_at(b, combine);
    /* Adjacent lanes combine as left * radix + right. Pairs, groups of
     * four and groups of eight fit in 8, 16 and 32 bits, respectively. */
    const uint64_t masks[] = {UINT64_C(0x00ff00ff00ff00ff), UINT64_C(0x0000ffff0000ffff)};
    for (unsigned k = 0; k < 3; k++) {
        unsigned width = 8u << k;
        IrValue *scale = irb_int(b, i64, (radix << width) + 1);
        v = emit_word_bin(b, "mul_Int64", v, scale, i64);
        v = emit_word_bin(b, "lshr_Int64", v, irb_int(b, i64, width), i64);
        if (k < 2) v = emit_word_bin(b, "and_Int64", v, irb_int(b, i64, masks[k]), i64);
        radix *= radix;
    }
    irb_br(b, done, &v, 1);
}

/* For a constant radix, bound the digit count so even the largest possible
 * magnitude fits. Leave longer inputs (including the signed minimum), other
 * representations and malformed input to the original initializer. */
static bool try_specialize_radix_parse(IrModule *m, IrFunc *f, IrInst *call, IrInst **slow) {
    if (call->operand_count != 5 || call->result_count || call->at.sig ||
        (call->at.flags & IR_F_IMPLICIT) || !call->at.subs) return false;
    IrInst *ref = call->operands[0]->def;
    if (!ref || ref->op != IR_FUNCTION_REF_OP) return false;
    const IrFunc *fn = ref->at.func;
    if (!fn || !fn->decl || !fn->decl->image || !fn->symbol ||
        strcmp(fn->symbol, "$ss17FixedWidthIntegerPsE_5radixxSgqd___SitcSyRd__lufC") ||
        !fn->sig || fn->sig->param_count != 3 || fn->sig->params[0].conv != IR_INDIRECT_IN ||
        fn->sig->result_count != 1 || fn->sig->results[0].conv != IR_INDIRECT_OUT) return false;
    IrValue *out = call->operands[1], *text = call->operands[2], *base = call->operands[3];
    const Ty *result;
    const Dcl *some, *none;
    const char *inner;
    bool sign;
    uint64_t radix;
    if (!out->is_addr || !text->is_addr || !is_swift_string_16(m, text->ty) ||
        !is_swift_optional(out->ty, &result) ||
        !is_concrete_std_int_spec(m->cx, result, NULL, &inner, &sign, NULL) ||
        !is_swift_nominal(base->ty, "Int") || !base->def || base->def->op != IR_STRUCT_OP ||
        !is_const_swift_int_val(base, &radix) || radix < 2 || radix > 36 ||
        !get_optional_cases(m, &some, &none)) return false;
    const TlInfo *info = tl_info(m->cx, result, NULL);
    if (!info || !info->fixed || !info->size || info->size > 8 || !info->is.trivial) return false;
    uint64_t limit = UINT64_MAX >> (64 - 8 * info->size + sign);
    uint64_t max = 0, digits = 0;
    while (digits < 15 && max <= (limit - (radix - 1)) / radix) {
        max = max * radix + radix - 1;
        digits++;
    }

    const Ty *i64 = ty_builtin(m->cx, "Int64"), *i1 = ty_builtin(m->cx, "Int1");
    IrB b = {.m = m, .f = f, .block = call->block, .loc = call->loc, .scope = call->scope};
    IrBlock *start = irb_block(&b), *loop = irb_block(&b), *step = irb_block(&b);
    IrBlock *done = irb_block(&b), *fallback = irb_block(&b), *join = irb_block(&b);
    IrValue *i = irb_param(&b, loop, i64, false, IR_NONE);
    IrValue *acc = irb_param(&b, loop, i64, false, IR_NONE);
    IrValue *magnitude = irb_param(&b, done, i64, false, IR_NONE);
    split_block_after(f, call, join);
    IrValue *zero = irb_int(&b, i64, 0), *one = irb_int(&b, i64, 1);
    IrValue *hi = emit_load_word_at_off(&b, text, 8);
    IrValue *bits = irb_builtin(&b, "zextOrBitCast_Word_Int64", NULL, i64, &hi, 1);
    IrValue *tag = emit_word_bin(&b, "lshr_Int64", bits, irb_int(&b, i64, 56), i64);
    IrValue *len = emit_word_bin(&b, "sub_Int64", tag, irb_int(&b, i64, 0xe0), i64);
    IrValue *last = emit_word_bin(&b, "sub_Int64", len, one, i64);
    IrValue *small = emit_word_bin(&b, "cmp_ult_Int64", last, irb_int(&b, i64, digits), i1);
    IrValue *raw = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &text, 1, NULL, NULL, 0)->results[0];
    IrValue *first = parse_byte(&b, raw, NULL);
    IrValue *skip = emit_word_bin(&b, "cmp_eq_Int64", first, irb_int(&b, i64, '+'), i1);
    IrValue *negative = NULL;
    if (sign) {
        negative = emit_word_bin(&b, "cmp_eq_Int64", first, irb_int(&b, i64, '-'), i1);
        skip = emit_word_bin(&b, "or_Int1", skip, negative, i1);
    }
    IrValue *idx = irb_builtin(&b, "zext_Int1_Int64", NULL, i64, &skip, 1);
    IrValue *nonempty = emit_word_bin(&b, "cmp_ult_Int64", idx, len, i1);
    irb_cond_br(&b, emit_word_bin(&b, "and_Int1", small, nonempty, i1), start, fallback);
    irb_at(&b, start);
    if (radix <= 10) {
        IrBlock *word = irb_block(&b), *longer = irb_block(&b);
        irb_cond_br(&b, emit_word_bin(&b, "cmp_ule_Int64", len, irb_int(&b, i64, 8), i1),
                    word, longer);
        irb_at(&b, word);
        parse_digit_word(&b, text, len, idx, radix, done, fallback);
        irb_at(&b, longer);
    }
    irb_br(&b, loop, (IrValue *[]){idx, zero}, 2);
    irb_at(&b, loop);
    IrValue *byte = parse_byte(&b, raw, i);
    IrValue *d = emit_word_bin(&b, "sub_Int64", byte, irb_int(&b, i64, '0'), i64);
    IrValue *ok = emit_word_bin(&b, "cmp_ult_Int64", d, irb_int(&b, i64, radix < 10 ? radix : 10), i1);
    if (radix > 10) {
        IrValue *lower = emit_word_bin(&b, "or_Int64", byte, irb_int(&b, i64, 32), i64);
        IrValue *alpha = emit_word_bin(&b, "sub_Int64", lower, irb_int(&b, i64, 'a'), i64);
        IrValue *letter = emit_word_bin(&b, "cmp_ult_Int64", alpha, irb_int(&b, i64, radix - 10), i1);
        ok = emit_word_bin(&b, "or_Int1", ok, letter, i1);
        IrValue *flag = irb_builtin(&b, "zext_Int1_Int64", NULL, i64, &letter, 1);
        IrValue *delta = emit_word_bin(&b, "mul_Int64", flag, irb_int(&b, i64, 'a' - '0' - 10), i64);
        IrValue *offset = emit_word_bin(&b, "add_Int64", delta, irb_int(&b, i64, '0'), i64);
        d = emit_word_bin(&b, "sub_Int64", lower, offset, i64);
    }
    irb_cond_br(&b, ok, step, fallback);
    irb_at(&b, step);
    IrValue *product = emit_word_bin(&b, "mul_Int64", acc, irb_int(&b, i64, radix), i64);
    IrValue *next = emit_word_bin(&b, "add_Int64", product, d, i64);
    IrValue *inc = emit_word_bin(&b, "add_Int64", i, one, i64);
    IrValue *more = emit_word_bin(&b, "cmp_ult_Int64", inc, len, i1);
    IrSucc edges[] = {{.block = loop, .first = 1, .count = 2}, {.block = done, .first = 3, .count = 1}};
    irb_inst(&b, IR_COND_BR_OP, (IrValue *[]){more, inc, next, next}, 4,
             &(IrAttrs){.succs = edges, .succ_count = 2}, NULL, 0);
    irb_at(&b, done);
    next = magnitude;
    if (negative) {
        IrValue *flag = irb_builtin(&b, "zext_Int1_Int64", NULL, i64, &negative, 1);
        IrValue *mask = emit_word_bin(&b, "sub_Int64", zero, flag, i64);
        next = emit_word_bin(&b, "xor_Int64", next, mask, i64);
        next = emit_word_bin(&b, "sub_Int64", next, mask, i64);
    }
    if (info->size < 8)
        next = irb_builtin(&b, one_printf(m->cx->arena, "trunc_Int64_%s", inner),
                           NULL, ty_builtin(m->cx, inner), &next, 1);
    IrValue *value = irb_struct(&b, result, &next, 1);
    irb_store(&b, irb_enum(&b, out->ty, some, value), out, IR_F_TRIVIAL);
    irb_destroy_addr(&b, text);
    irb_br(&b, join, NULL, 0);
    irb_at(&b, fallback);
    *slow = irb_inst(&b, IR_APPLY_OP, call->operands, call->operand_count, &call->at, NULL, 0);
    (*slow)->at.flags |= IR_F_IMPLICIT;
    irb_br(&b, join, NULL, 0);
    for (uint32_t k = 0; k < call->operand_count; k++) call->operands[k]->uses--;
    ir_preds(f);
    return true;
}

bool ir_opt_spec_func(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m || !f || f->is_declaration || f->refused || f->stage != IR_CANONICAL) return false;
    if (!m->cx || !m->cx->options || m->cx->options->optimize != ONE_LEVEL_SPEED) return false;
    if (has_debug_vars(m) && f->scopes.count != 0) return false;

    ONE_VEC(IrInst *) skip_slow = {0};
    bool any = f->spec_origin && hoist_ing_trivial_param_loads(m, f, f->sig, arena);
    any |= try_specialize_text_split(m, f);
    any |= try_specialize_array_comparison(m, f);
    any |= try_specialize_buffer_init(m, f);
    bool need_loop = false;
    if (try_specialize_range_iter(m, f, arena)) {
        any = true;
        need_loop = true;
    }
    if (try_specialize_stride_iter(m, f, arena)) {
        any = true;
        need_loop = true;
    }
    if (try_specialize_array_iter(m, f, arena)) {
        any = true;
        need_loop = true;
    }
    for (uint32_t round = 0; round < 16u; round++) {
        bool changed = false;
        for (uint32_t b = 0; b < f->blocks.count && !changed; b++) {
            IrBlock *bb = f->blocks.items[b];
            for (IrInst *i = bb->first; i; i = i->next) {
                if (i->op == IR_BEGIN_APPLY_OP && try_specialize_shared_store(m, f, i)) {
                    changed = any = true;
                    break;
                }
                if (i->op == IR_TRY_APPLY_OP && !(i->at.flags & IR_F_IMPLICIT)) {
                    IrInst *ref = i->operands[0]->def, *slow = NULL;
                    if (ref && ref->op == IR_FUNCTION_REF_OP && ref->at.func &&
                        ref->at.func->decl && ref->at.func->decl->image && ref->at.func->symbol &&
                        !strcmp(ref->at.func->symbol, k_sym_filter) &&
                        try_specialize_array_filter(m, f, i, arena, &slow)) {
                        changed = any = true;
                        break;
                    }
                }
                if (i->op != IR_APPLY_OP || ptr_in_vec(i, skip_slow.items, skip_slow.count))
                    continue;
                IrInst *slow = NULL;
                if (try_lower_range_ctor(m, f, i) ||
                    try_lower_stride_ctor(m, f, i) ||
                    try_lower_minmax(m, f, i) ||
                    try_lower_array_indices(m, f, i, &slow) ||
                    try_specialize_bool_short_circuit(m, f, i, arena) ||
                    try_specialize_equatable_ne(m, f, i, arena) ||
                    try_specialize_int_rem(m, f, i, arena) ||
                    try_specialize_view_array(m, f, i, arena, &slow) ||
                    try_specialize_radix_parse(m, f, i, &slow) ||
                    try_specialize_array_nested_get(m, f, i, &slow) ||
                    try_specialize_slice_view(m, f, i, arena, &slow) ||
                    try_specialize_arrayslice_apply(m, f, i) ||
                    try_specialize_array_is_empty(m, f, i, arena, &slow) ||
                    try_specialize_array_pop_last(m, f, i, arena, &slow) ||
                    try_specialize_array_remove_last(m, f, i, arena, &slow) ||
                    try_specialize_contiguous_write(m, f, i, &slow) ||
                    try_specialize_text_array_clear(m, f, i, &slow) ||
                    try_specialize_rawbuf_first_index(m, f, i, arena) ||
                    try_specialize_collection_count(m, f, i, arena) ||
                    try_specialize_array_insertion(m, f, i, arena, &slow) ||
                    try_specialize_lazy_reduce(m, f, i, arena, &slow) ||
                    try_specialize_array_hof(m, f, i, arena, &slow) ||
                    try_specialize_dict_subscript(m, f, i, arena, &slow) ||
                    try_specialize_set_op(m, f, i, arena, &slow) ||
                    try_specialize_alloc_uninit_array(m, f, i, arena, &slow)) {
                    if (slow) *ONE_PUSH(arena, &skip_slow) = slow;
                    changed = true;
                    any = true;
                    break;
                }
            }
        }
        if (!changed) break;
    }
    if (f->refused) return any;
    if (try_specialize_dict_default_modify(m, f, arena)) {
        any = true;
        need_loop = true;
    }
    if (try_drop_dead_stack_partial_apply(m, f, arena)) {
        any = true;
        need_loop = true;
    }
    if (try_specialize_range_iter(m, f, arena)) {
        any = true;
        need_loop = true;
    }
    if (try_specialize_stride_iter(m, f, arena)) {
        any = true;
        need_loop = true;
    }
    if (try_specialize_arrayslice_subscript(m, f, arena)) {
        any = true;
        need_loop = true;
    }
    if (try_specialize_array_iter(m, f, arena)) {
        any = true;
        need_loop = true;
    }
    if (need_loop) {
        (void)ir_opt_loop_pass_with(m, f, arena,
                                    IR_LOOP_LICM | IR_LOOP_UNSWITCH | IR_LOOP_INDVAR);
    }
    if (try_fold_linear_acc_loop(m, f, arena)) any = true;
    return any;
}

/* Lower trivial-element Array(repeating:count:) after ARC and loop passes so
 * downstream analyses keep recognizing native/unique storage and count == lim. */
bool ir_opt_spec_lower_repeating_arrays(IrModule *m, IrFunc *f, Arena *arena);
bool ir_opt_spec_lower_repeating_arrays(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m || !f || f->is_declaration || f->refused || f->stage != IR_CANONICAL) return false;
    if (!m->cx || !m->cx->options || m->cx->options->optimize != ONE_LEVEL_SPEED) return false;
    if (has_debug_vars(m) && f->scopes.count != 0) return false;
    ONE_VEC(IrInst *) skip_slow = {0};
    bool any = false;
    for (uint32_t round = 0; round < 16u; round++) {
        bool changed = false;
        for (uint32_t b = 0; b < f->blocks.count && !changed; b++) {
            IrBlock *bb = f->blocks.items[b];
            for (IrInst *i = bb->first; i; i = i->next) {
                if (i->op != IR_APPLY_OP || ptr_in_vec(i, skip_slow.items, skip_slow.count))
                    continue;
                IrInst *slow = NULL;
                if (try_specialize_repeating_array(m, f, i, arena, &slow)) {
                    if (slow) *ONE_PUSH(arena, &skip_slow) = slow;
                    changed = true;
                    any = true;
                    break;
                }
            }
        }
        if (!changed) break;
    }
    return any;
}
