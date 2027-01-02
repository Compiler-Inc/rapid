/*
 * ir_opt_mem.c: general CFG-wide Mem2Reg and recursive SROA.
 *
 *   1. ir_opt_sroa_pass:
 *      - Splits non-escaping trivial struct alloc_stack slots (1..32 fields;
 *        1-field structs only when actually field-projected or copied) into
 *        per-field alloc_stack slots in exact LIFO order.
 *      - Splits non-escaping trivial tuple alloc_stack slots (1..32 elements;
 *        1-element tuples only when actually projected or copied) similarly.
 *      - Lowers non-escaping trivial enum alloc_stack operations
 *        (inject_enum_addr, init_enum_data_addr + inject_enum_addr,
 *        take_enum_data_addr / unchecked_inplace_enum_data_addr reads,
 *        select_enum_addr, and safe switch_enum_addr) to value-based enum ops
 *        so Mem2Reg promotes enums (including Optional<Trivial>) directly.
 *      - Lowers copy_addr touching a non-escaping trivial slot to load + store
 *        (exact semantics, zero alias assumption on the remote operand).
 *      - Iterates to a fixpoint so nested aggregates flatten recursively.
 *
 *   2. ir_opt_mem2reg_pass:
 *      - Collects non-escaping trivial alloc_stack slots (looking cleanly
 *        through static begin_access / end_access markers).
 *      - Uses ir_preds, ir_dom, and ir_fronts (Lengauer-Tarjan dominance +
 *        dominance frontiers) to compute pruned SSA phi placement (live-in
 *        only at iterated dominance frontiers).
 *      - Performs a read-only dry-run dominator-tree rename FIRST: if any load
 *        or live-in phi incoming edge lacks a reaching definition (e.g., an
 *        uninitialized read path), or if an unreachable predecessor targets a
 *        phi block, that slot is safely skipped without emitting undef.
 *      - Inserts block parameters at phi blocks, renames all loads/stores in a
 *        single dominator-tree walk, appends matching edge operands to all
 *        predecessor terminators (br, cond_br, switch_value, switch_enum,
 *        try_apply, etc.), eliminates trivial self-referencing phis, and
 *        removes all dead slot instructions while preserving stack LIFO order.
 *
 *   3. Local aggregate folding (extract-of-construct, select_enum-of-enum,
 *      unchecked_enum_data-of-enum) runs between rounds so recursive SROA and
 *      Mem2Reg converge cleanly in one pass.
 */
#include "ir_opt_mem.h"
#include "ir_pass.h"
#include "tl.h"

#include <string.h>

enum {
    MEM_SROA_MAX_FIELDS = 32,
    MEM_SROA_MAX_ITERS = 6,
    MEM_MAX_SLOTS = 512,
    MEM_MAX_BLOCKS = 4096,
    MEM_MAX_VALUES = 65536,
    MEM_COMBINE_ROUNDS = 3,
};

typedef ONE_VEC(IrInst *) InstVec;
typedef ONE_VEC(IrBlock *) BlockVec;
typedef ONE_VEC(IrValue *) ValueVec;

/* ---- Shared helpers ---- */

static bool mem_keep_scopes(const IrModule *m) {
    return m && m->cx && m->cx->options && m->cx->options->debug_variables;
}

static bool *mem_pinned_values(const IrFunc *f, Arena *arena) {
    uint32_t n = f->value_count ? f->value_count : 1;
    bool *pinned = ONE_NEW_N(arena, bool, n);
    for (uint32_t s = 0; s < f->scopes.count; s++) {
        const IrValue *v = f->scopes.items[s]->value;
        if (v && v->id < f->value_count) pinned[v->id] = true;
    }
    return pinned;
}

static bool mem_is_trivial_ty(const IrModule *m, const IrFunc *f, const Ty *ty) {
    if (!ty) return false;
    TlClass cls = tl_class(m->cx, ty, f->generics);
    return cls.known && cls.trivial && !cls.address_only;
}

static bool mem_is_promotable_ty(const IrModule *m, const IrFunc *f, const Ty *ty) {
    if (!mem_is_trivial_ty(m, f, ty)) return false;
    /* Keep giant un-split aggregates out of block-parameter edge copies. */
    const Dcl *decl = ty_decl(ty);
    if (decl && decl->kind == DCL_STRUCT) {
        DclList fields;
        if (dcl_fields(m->cx, decl, &fields) && fields.count > 8) return false;
    } else if (ty->kind == TY_TUPLE && ty->as.tuple.count > 8) {
        return false;
    }
    return true;
}

/* True for 1-word (or narrower) non-FP scalar integer/pointer types that the
 * ARM64 register allocator can keep directly in GPRs as block parameters
 * without falling back to scratch-buffer parallel edge copies. */
static bool mem_is_no_payload_enum_ty(const IrModule *m, const Ty *ty) {
    if (!m || !m->cx || !ty) return false;
    const Dcl *decl = ty_decl(ty);
    if (!decl || decl->kind != DCL_ENUM) return false;
    DclList cases = {0};
    if (!dcl_cases(m->cx, decl, &cases) || cases.count == 0 || cases.count > 256) return false;
    for (uint32_t c = 0; c < cases.count; c++) {
        const DclParam *params = NULL;
        uint32_t pcount = 0;
        if (!dcl_params(m->cx, cases.items[c], &params, &pcount) || pcount != 0)
            return false;
    }
    return true;
}

static bool mem_is_scalar_gpr_ty(const IrModule *m, const IrFunc *f, const Ty *ty,
                                 int depth) {
    if (!ty || depth > 4) return false;
    if (ty_is(ty, TY_BUILTIN)) {
        StrView name = ty->as.builtin;
        return sv_eq_cstr(name, "Int1") || sv_eq_cstr(name, "Int8") ||
               sv_eq_cstr(name, "Int16") || sv_eq_cstr(name, "Int32") ||
               sv_eq_cstr(name, "Int64") || sv_eq_cstr(name, "Word") ||
               sv_eq_cstr(name, "RawPointer");
    }
    if (mem_is_no_payload_enum_ty(m, ty)) return true;
    const Dcl *decl = ty_decl(ty);
    if (decl && decl->kind == DCL_STRUCT) {
        DclList fields;
        if (dcl_fields(m->cx, decl, &fields) && fields.count == 1) {
            const Ty *ft = ty_of_member(m->cx, ty, fields.items[0], f->generics);
            return mem_is_scalar_gpr_ty(m, f, ft, depth + 1);
        }
    }
    return false;
}

static bool mem_func_has_try_apply(const IrFunc *f) {
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        const IrInst *last = f->blocks.items[b]->last;
        if (last && last->op == IR_TRY_APPLY_OP) return true;
    }
    return false;
}

static bool mem_inst_is_static_begin_access(const IrInst *i) {
    return i->op == IR_BEGIN_ACCESS_OP && !(i->at.flags & IR_F_DYNAMIC) &&
           i->operand_count == 1 && i->result_count == 1 &&
           i->results[0]->is_addr && i->results[0]->own == IR_NONE;
}

static bool mem_inst_is_trivial_store(const IrInst *i, const IrValue *addr) {
    return i->op == IR_STORE_OP && i->operand_count == 2 && i->operands[1] == addr &&
           (i->at.flags & IR_F_TRIVIAL) && i->operands[0] != addr &&
           !i->operands[0]->is_addr && i->operands[0]->own == IR_NONE &&
           i->operands[0]->ty == addr->ty;
}

static bool mem_inst_is_trivial_load(const IrInst *i, const IrValue *addr) {
    return i->op == IR_LOAD_OP && i->operand_count == 1 && i->operands[0] == addr &&
           i->result_count == 1 && (i->at.flags & IR_F_TRIVIAL) &&
           !i->results[0]->is_addr && i->results[0]->own == IR_NONE &&
           i->results[0]->ty == addr->ty;
}

typedef struct MemRepl {
    IrValue *old_v;
    IrValue *new_v;
} MemRepl;

typedef struct MemReplList {
    ONE_VEC(MemRepl) pairs;
} MemReplList;

static void mem_repl_add(Arena *arena, MemReplList *rl, IrValue *old_v, IrValue *new_v) {
    if (!old_v || !new_v || old_v == new_v) return;
    *ONE_PUSH(arena, &rl->pairs) = (MemRepl){.old_v = old_v, .new_v = new_v};
}

static bool mem_repl_apply(IrFunc *f, Arena *arena, const MemReplList *rl) {
    if (!rl->pairs.count) return false;
    uint32_t vc = f->value_count;
    IrValue **by = ONE_NEW_N(arena, IrValue *, vc ? vc : 1);
    for (uint32_t k = 0; k < rl->pairs.count; k++) {
        IrValue *o = rl->pairs.items[k].old_v;
        IrValue *n = rl->pairs.items[k].new_v;
        if (o->id < vc && n != o) by[o->id] = n;
    }
    ir_replace_uses(f, by);
    return true;
}

static bool mem_remove_dead_list(const InstVec *dead) {
    bool any = false;
    for (int pass = 0; pass < 8; pass++) {
        bool removed = false;
        for (uint32_t k = 0; k < dead->count; k++) {
            IrInst *di = dead->items[k];
            if (!di || !di->block) continue;
            bool unused = true;
            for (uint32_t r = 0; r < di->result_count; r++) {
                if (di->results[r]->uses != 0) {
                    unused = false;
                    break;
                }
            }
            if (unused) {
                ir_remove(di);
                removed = true;
                any = true;
            }
        }
        if (!removed) break;
    }
    return any;
}

/* Collect transitive static begin_access aliases of `sv` (bounded by vc). */
static bool *mem_collect_derived(IrFunc *f, Arena *arena, IrValue *sv, uint32_t vc) {
    bool *derived = ONE_NEW_N(arena, bool, vc ? vc : 1);
    if (sv->id >= vc) return derived;
    derived[sv->id] = true;
    for (int iter = 0; iter < 8; iter++) {
        bool ch = false;
        for (uint32_t b = 0; b < f->blocks.count; b++) {
            for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
                if (!mem_inst_is_static_begin_access(i)) continue;
                IrValue *op = i->operands[0];
                IrValue *r = i->results[0];
                if (op->id < vc && derived[op->id] && r->ty == sv->ty &&
                    r->id < vc && !derived[r->id]) {
                    derived[r->id] = true;
                    ch = true;
                }
            }
        }
        if (!ch) break;
    }
    return derived;
}

static bool mem_inst_touches_set(const IrInst *i, const bool *set, uint32_t vc) {
    for (uint32_t n = 0; n < i->operand_count; n++) {
        const IrValue *op = i->operands[n];
        if (op && op->id < vc && set[op->id]) return true;
    }
    return false;
}

/* ---- Local pure aggregate / enum combine ---- */

static bool mem_fold_local_aggregates(IrFunc *f, Arena *arena) {
    bool any = false;
    for (int round = 0; round < 3; round++) {
        MemReplList rl = {0};
        InstVec dead = {0};
        for (uint32_t b = 0; b < f->blocks.count; b++) {
            for (IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
                if (i->result_count != 1 || i->results[0]->is_addr || i->results[0]->own != IR_NONE)
                    continue;
                IrValue *res = i->results[0];
                if (i->op == IR_STRUCT_EXTRACT_OP && i->operand_count == 1 && i->at.decl) {
                    const IrValue *agg = i->operands[0];
                    if (agg->is_addr || agg->own != IR_NONE || !agg->def ||
                        agg->def->op != IR_STRUCT_OP || agg->def->at.ty != agg->ty)
                        continue;
                    const Dcl *decl = ty_decl(agg->ty);
                    if (!decl || decl->kind != DCL_STRUCT) continue;
                    DclList fields;
                    if (!dcl_fields(f->module->cx, decl, &fields)) continue;
                    if (fields.count != agg->def->operand_count) continue;
                    for (uint32_t k = 0; k < fields.count; k++) {
                        if (fields.items[k] == i->at.decl) {
                            IrValue *fv = agg->def->operands[k];
                            if (fv->ty == res->ty && !fv->is_addr && fv->own == IR_NONE) {
                                mem_repl_add(arena, &rl, res, fv);
                                *ONE_PUSH(arena, &dead) = i;
                            }
                            break;
                        }
                    }
                } else if (i->op == IR_TUPLE_EXTRACT_OP && i->operand_count == 1) {
                    const IrValue *agg = i->operands[0];
                    if (agg->is_addr || agg->own != IR_NONE || !agg->def ||
                        agg->def->op != IR_TUPLE_OP || agg->def->at.ty != agg->ty)
                        continue;
                    uint32_t idx = i->at.index;
                    if (idx < agg->def->operand_count) {
                        IrValue *ev = agg->def->operands[idx];
                        if (ev->ty == res->ty && !ev->is_addr && ev->own == IR_NONE) {
                            mem_repl_add(arena, &rl, res, ev);
                            *ONE_PUSH(arena, &dead) = i;
                        }
                    }
                } else if (i->op == IR_UNCHECKED_ENUM_DATA_OP && i->operand_count == 1 && i->at.decl) {
                    const IrValue *ev = i->operands[0];
                    if (ev->is_addr || ev->own != IR_NONE || !ev->def ||
                        ev->def->op != IR_ENUM_OP || ev->def->operand_count != 1 ||
                        ev->def->at.ty != ev->ty || ev->def->at.decl != i->at.decl)
                        continue;
                    IrValue *pv = ev->def->operands[0];
                    if (pv->ty == res->ty && !pv->is_addr && pv->own == IR_NONE) {
                        mem_repl_add(arena, &rl, res, pv);
                        *ONE_PUSH(arena, &dead) = i;
                    }
                } else if (i->op == IR_SELECT_ENUM_OP && i->operand_count >= 2 && i->at.cases) {
                    const IrValue *ev = i->operands[0];
                    if (ev->is_addr || ev->own != IR_NONE || !ev->def ||
                        ev->def->op != IR_ENUM_OP || ev->def->at.ty != ev->ty || !ev->def->at.decl)
                        continue;
                    const Dcl *cdecl = ev->def->at.decl;
                    IrValue *picked = NULL;
                    IrValue *def_v = NULL;
                    for (uint32_t k = 0; k < i->at.case_count && k + 1 < i->operand_count; k++) {
                        if (i->at.cases[k].is_default) def_v = i->operands[k + 1];
                        else if (i->at.cases[k].decl == cdecl) {
                            picked = i->operands[k + 1];
                            break;
                        }
                    }
                    if (!picked) picked = def_v;
                    if (picked && picked->ty == res->ty && !picked->is_addr && picked->own == IR_NONE) {
                        mem_repl_add(arena, &rl, res, picked);
                        *ONE_PUSH(arena, &dead) = i;
                    }
                }
            }
        }
        if (!rl.pairs.count) break;
        mem_repl_apply(f, arena, &rl);
        mem_remove_dead_list(&dead);
        any = true;
    }
    return any;
}

/* ---- Single-payload trivial enum SROA (splits 2-case enums like Optional<T>
 * into separate (tag: Int1, payload: T) scalar slots so mem2reg promotes both). ---- */

static bool mem_match_single_payload_enum(IrModule *m, IrFunc *f, const Ty *ety,
                                          const Dcl **some_out, const Dcl **none_out,
                                          const Ty **pay_ty_out) {
    if (!m || !m->cx || !ety) return false;
    const Dcl *decl = ty_decl(ety);
    if (!decl || decl->kind != DCL_ENUM) return false;
    if (!mem_is_trivial_ty(m, f, ety)) return false;
    DclList cases = {0};
    if (!dcl_cases(m->cx, decl, &cases) || cases.count != 2) return false;
    const Dcl *some_d = NULL, *none_d = NULL;
    for (uint32_t c = 0; c < 2; c++) {
        const DclParam *ps = NULL;
        uint32_t pc = 0;
        if (!dcl_params(m->cx, cases.items[c], &ps, &pc)) return false;
        if (pc == 0) {
            if (none_d) return false;
            none_d = cases.items[c];
        } else if (pc == 1) {
            if (some_d) return false;
            some_d = cases.items[c];
        } else {
            return false;
        }
    }
    if (!some_d || !none_d) return false;
    const Ty *pty = ty_of_member(m->cx, ety, some_d, f->generics);
    if (!pty || !mem_is_trivial_ty(m, f, pty)) return false;
    if (some_out) *some_out = some_d;
    if (none_out) *none_out = none_d;
    if (pay_ty_out) *pay_ty_out = pty;
    return true;
}

static bool mem_can_zero_init_ty(IrModule *m, IrFunc *f, const Ty *ty, int depth) {
    if (!ty || depth > 3) return false;
    if (ty_is(ty, TY_BUILTIN)) {
        StrView name = ty->as.builtin;
        return sv_eq_cstr(name, "Int1") || sv_eq_cstr(name, "Int8") ||
               sv_eq_cstr(name, "Int16") || sv_eq_cstr(name, "Int32") ||
               sv_eq_cstr(name, "Int64") || sv_eq_cstr(name, "Word") ||
               sv_eq_cstr(name, "RawPointer");
    }
    const Dcl *decl = ty_decl(ty);
    if (decl && decl->kind == DCL_STRUCT && !dcl_foreign(m->cx, decl)) {
        DclList fields = {0};
        if (!dcl_fields(m->cx, decl, &fields) || fields.count == 0 || fields.count > 4)
            return false;
        for (uint32_t k = 0; k < fields.count; k++) {
            const Ty *ft = ty_of_member(m->cx, ty, fields.items[k], f->generics);
            if (!mem_can_zero_init_ty(m, f, ft, depth + 1)) return false;
        }
        return true;
    }
    if (ty->kind == TY_TUPLE && ty->as.tuple.count > 0 && ty->as.tuple.count <= 4) {
        for (uint32_t k = 0; k < ty->as.tuple.count; k++) {
            if (!mem_can_zero_init_ty(m, f, ty->as.tuple.elems[k].type, depth + 1))
                return false;
        }
        return true;
    }
    return false;
}

static IrValue *mem_emit_zero_val(IrModule *m, IrFunc *f, IrInst *before, const Ty *ty) {
    if (ty_is(ty, TY_BUILTIN)) {
        if (sv_eq_cstr(ty->as.builtin, "RawPointer")) {
            const Ty *word_ty = ty_builtin(m->cx, "Word");
            if (!word_ty) return NULL;
            IrInst *z = ir_insert_before(before, IR_INTEGER_LITERAL_OP, NULL, 0,
                                         &(IrAttrs){.ty = word_ty, .text = sv_from_cstr("0")},
                                         NULL, 0);
            if (!z || z->result_count != 1) return NULL;
            IrInst *p = ir_insert_before(before, IR_BUILTIN_OP, &z->results[0], 1,
                                         &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")},
                                         &ty, 1);
            return (p && p->result_count == 1) ? p->results[0] : NULL;
        }
        IrInst *z = ir_insert_before(before, IR_INTEGER_LITERAL_OP, NULL, 0,
                                     &(IrAttrs){.ty = ty, .text = sv_from_cstr("0")},
                                     NULL, 0);
        return (z && z->result_count == 1) ? z->results[0] : NULL;
    }
    const Dcl *decl = ty_decl(ty);
    if (decl && decl->kind == DCL_STRUCT && !dcl_foreign(m->cx, decl)) {
        DclList fields = {0};
        if (!dcl_fields(m->cx, decl, &fields) || fields.count == 0 || fields.count > 4)
            return NULL;
        IrValue *fvals[4];
        for (uint32_t k = 0; k < fields.count; k++) {
            const Ty *ft = ty_of_member(m->cx, ty, fields.items[k], f->generics);
            fvals[k] = mem_emit_zero_val(m, f, before, ft);
            if (!fvals[k]) return NULL;
        }
        IrInst *st = ir_insert_before(before, IR_STRUCT_OP, fvals, fields.count,
                                      &(IrAttrs){.ty = ty}, NULL, 0);
        return (st && st->result_count == 1) ? st->results[0] : NULL;
    }
    if (ty->kind == TY_TUPLE && ty->as.tuple.count > 0 && ty->as.tuple.count <= 4) {
        IrValue *evals[4];
        for (uint32_t k = 0; k < ty->as.tuple.count; k++) {
            evals[k] = mem_emit_zero_val(m, f, before, ty->as.tuple.elems[k].type);
            if (!evals[k]) return NULL;
        }
        IrInst *tp = ir_insert_before(before, IR_TUPLE_OP, evals, ty->as.tuple.count,
                                      &(IrAttrs){.ty = ty}, NULL, 0);
        return (tp && tp->result_count == 1) ? tp->results[0] : NULL;
    }
    return NULL;
}

static bool spe_can_lower_switch_op(const IrFunc *f, const IrInst *sw,
                                    const Dcl *some_d, const Dcl *none_d) {
    if (!sw || sw->op != IR_SWITCH_ENUM_OP || !sw->at.succs ||
        !sw->at.cases || ir_own_operands(sw) != 1 || sw->at.case_count != sw->at.succ_count ||
        sw->at.succ_count != 2)
        return false;
    const IrBlock *entry = f->blocks.count ? f->blocks.items[0] : NULL;
    bool has_some = false, has_none = false, has_default = false;
    for (uint32_t k = 0; k < 2; k++) {
        const IrSucc *edge = &sw->at.succs[k];
        const IrBlock *dst = edge->block;
        if (!dst || dst == entry || dst->params.count < edge->count) return false;
        uint32_t implicit = dst->params.count - edge->count;
        if (implicit > 1 || (implicit && dst->preds.count != 1)) return false;
        const IrCase *c = &sw->at.cases[k];
        if (c->is_default) {
            if (has_default) return false;
            has_default = true;
        } else if (c->decl == some_d) {
            has_some = true;
        } else if (c->decl == none_d) {
            has_none = true;
            if (implicit != 0) return false;
        } else {
            return false;
        }
        if (k == 1 && sw->at.succs[0].block == dst) return false;
    }
    return (has_some && has_none) || (has_some && has_default) || (has_none && has_default);
}

/* Payload and default cases can supply an implicit first parameter.
 * The other parameters are ordinary edge operands, in their original order. */
static unsigned spe_some_edge(const IrInst *sw, const Dcl *some_d) {
    if (sw->at.cases[0].is_default) return sw->at.cases[1].decl == some_d;
    return sw->at.cases[0].decl != some_d;
}

static void spe_lower_switch(IrInst *sw, IrValue *tag, IrValue *payload, const Ty *ty,
                             const Dcl *some_d, const Dcl *none_d, Arena *arena) {
    unsigned some = spe_some_edge(sw, some_d);
    IrValue **ops = ONE_NEW_N(arena, IrValue *, sw->operand_count + 2);
    IrSucc succs[2];
    ops[0] = tag;
    uint32_t nops = 1;
    for (unsigned side = 0; side < 2; ++side) {
        unsigned index = side ? some : 1 - some;
        const IrSucc *edge = &sw->at.succs[index];
        succs[side] = (IrSucc){.block = edge->block, .first = nops, .count = edge->block->params.count};
        if (edge->block->params.count > edge->count) {
            if (sw->at.cases[index].is_default) {
                IrAttrs at = {.ty = ty, .decl = side ? some_d : none_d};
                IrInst *ev = ir_insert_before(sw, IR_ENUM_OP, side ? &payload : NULL, side,
                                               &at, NULL, 0);
                ops[nops++] = ev->results[0];
            } else {
                ops[nops++] = payload;
            }
        }
        for (uint32_t k = 0; k < edge->count; k++) ops[nops++] = sw->operands[edge->first + k];
    }
    IrFunc *f = sw->block->func;
    IrB b = {.m = f->module, .f = f, .block = sw->block, .loc = sw->loc, .scope = sw->scope};
    ir_remove(sw);
    (void)irb_inst(&b, IR_COND_BR_OP, ops, nops, &(IrAttrs){.succs = succs, .succ_count = 2}, NULL, 0);
}

static bool spe_load_uses_ok(const IrFunc *f, const IrInst *ld, const Dcl *some_d,
                             const Dcl *none_d, const int32_t *slot_of, uint32_t vc,
                             bool keep_scopes) {
    const IrValue *lv = ld->results[0];
    if (!lv || lv->is_addr || lv->own != IR_NONE) return false;
    uint32_t seen = 0;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *u = f->blocks.items[b]->first; u; u = u->next) {
            for (uint32_t n = 0; n < u->operand_count; n++) {
                if (u->operands[n] != lv) continue;
                seen++;
                if (u->op == IR_UNCHECKED_ENUM_DATA_OP && n == 0 && u->operand_count == 1 &&
                    u->at.decl == some_d) {
                    continue;
                }
                if (u->op == IR_SWITCH_ENUM_OP && n == 0 && spe_can_lower_switch_op(f, u, some_d, none_d)) {
                    continue;
                }
                if (u->op == IR_STORE_OP && n == 0 && u->operand_count == 2 &&
                    u->operands[1]->id < vc && slot_of[u->operands[1]->id] >= 0) {
                    continue;
                }
                if ((u->op == IR_DEBUG_VALUE_OP || u->op == IR_FIX_LIFETIME_OP) &&
                    !keep_scopes) {
                    continue;
                }
                return false;
            }
        }
    }
    return seen == lv->uses;
}

static bool spe_can_lower_switch_addr(const IrFunc *f, const IrInst *sw,
                                      const Dcl *some_d, const Dcl *none_d) {
    if (!sw || sw->op != IR_SWITCH_ENUM_ADDR_OP || sw->operand_count != 1 ||
        !sw->at.cases || !sw->at.succs || sw->at.case_count != sw->at.succ_count ||
        sw->at.succ_count != 2)
        return false;
    const IrBlock *entry = f->blocks.count ? f->blocks.items[0] : NULL;
    bool has_some = false, has_none = false, has_default = false;
    for (uint32_t k = 0; k < 2; k++) {
        if (sw->at.succs[k].count != 0) return false;
        const IrBlock *dst = sw->at.succs[k].block;
        if (!dst || dst == entry) return false;
        const IrCase *c = &sw->at.cases[k];
        if (c->is_default) {
            if (has_default || dst->params.count != 0) return false;
            has_default = true;
        } else if (c->decl == some_d) {
            has_some = true;
        } else if (c->decl == none_d) {
            has_none = true;
        } else {
            return false;
        }
        if (k == 1 && sw->at.succs[0].block == dst) return false;
    }
    return (has_some && has_none) || (has_some && has_default) || (has_none && has_default);
}

static bool enum_find_init_inject(Arena *arena, const IrInst *init_inst, const bool *derived,
                                  uint32_t vc, IrInst **inject_out, IrInst **single_store_out,
                                  bool *needs_temp_slot_out);
static bool enum_check_take_read_only(const IrInst *take_inst, const bool *derived, uint32_t vc,
                                      InstVec *loads_out, Arena *arena);

static bool spe_take_uses_ok(const IrFunc *f, const IrValue *daddr, const Ty *pay_ty,
                             bool keep_scopes) {
    if (!daddr || !daddr->is_addr || daddr->ty != pay_ty) return false;
    uint32_t seen = 0;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *u = f->blocks.items[b]->first; u; u = u->next) {
            for (uint32_t n = 0; n < u->operand_count; n++) {
                if (u->operands[n] != daddr) continue;
                seen++;
                if (u->op == IR_LOAD_OP && n == 0 && !(u->at.flags & IR_F_TAKE)) continue;
                if (u->op == IR_DESTROY_ADDR_OP && n == 0) continue;
                if (u->op == IR_COPY_ADDR_OP && n == 0) continue;
                if (mem_inst_is_static_begin_access(u) && n == 0) {
                    if (!spe_take_uses_ok(f, u->results[0], u->results[0]->ty, keep_scopes))
                        return false;
                    continue;
                }
                if (u->op == IR_END_ACCESS_OP && n == 0) continue;
                if ((u->op == IR_STRUCT_ELEMENT_ADDR_OP || u->op == IR_TUPLE_ELEMENT_ADDR_OP) &&
                    n == 0 && u->result_count == 1) {
                    if (!spe_take_uses_ok(f, u->results[0], u->results[0]->ty, keep_scopes))
                        return false;
                    continue;
                }
                if ((u->op == IR_DEBUG_VALUE_OP || u->op == IR_FIX_LIFETIME_OP) &&
                    !keep_scopes) {
                    continue;
                }
                return false;
            }
        }
    }
    return seen == daddr->uses;
}

static bool try_sroa_single_payload_enum_component(IrModule *m, IrFunc *f, Arena *arena,
                                                   IrInst *seed_alloc,
                                                   const bool *pinned, bool keep_scopes) {
    if (!seed_alloc || seed_alloc->op != IR_ALLOC_STACK_OP ||
        seed_alloc->operand_count != 0 || seed_alloc->result_count != 1)
        return false;
    const Ty *ety = seed_alloc->results[0]->ty;
    const Dcl *some_d = NULL, *none_d = NULL;
    const Ty *pay_ty = NULL;
    if (!mem_match_single_payload_enum(m, f, ety, &some_d, &none_d, &pay_ty)) return false;
    if (!mem_can_zero_init_ty(m, f, pay_ty, 0)) return false;
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    if (!i1_ty) return false;

    uint32_t vc = f->value_count;
    if (!vc) return false;
    int32_t *slot_of = ONE_NEW_N(arena, int32_t, vc);
    for (uint32_t i = 0; i < vc; i++) slot_of[i] = -1;

    typedef struct SpeSlot {
        IrInst *alloc;
        IrValue *sv;
        IrValue *tag_slot;
        IrValue *pay_slot;
        uint32_t deallocs;
    } SpeSlot;
    ONE_VEC(SpeSlot) comp = {0};

    IrValue *seed_v = seed_alloc->results[0];
    if (!seed_v->is_addr || seed_v->own != IR_NONE || seed_v->id >= vc) return false;
    if (keep_scopes && pinned[seed_v->id]) return false;
    slot_of[seed_v->id] = 0;
    *ONE_PUSH(arena, &comp) = (SpeSlot){.alloc = seed_alloc, .sv = seed_v};

    /* Grow connected component of same-type single-payload enum alloc_stack slots
     * linked by copy_addr or store (load x) to y. */
    for (uint32_t ci = 0; ci < comp.count; ci++) {
        if (comp.count > 16u) return false;
        /* Propagate static begin_access aliases for current component members. */
        for (int it = 0; it < 6; it++) {
            bool ch = false;
            for (uint32_t b = 0; b < f->blocks.count; b++) {
                for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
                    if (!mem_inst_is_static_begin_access(i)) continue;
                    IrValue *op = i->operands[0], *r = i->results[0];
                    if (op->id >= vc || r->id >= vc) continue;
                    int32_t sid = slot_of[op->id];
                    if (sid < 0) continue;
                    if (r->ty != ety) return false;
                    if (slot_of[r->id] < 0) {
                        slot_of[r->id] = sid;
                        ch = true;
                    } else if (slot_of[r->id] != sid) {
                        return false;
                    }
                }
            }
            if (!ch) break;
        }
        /* Discover peer alloc_stack slots connected via copy_addr or store(load). */
        for (uint32_t b = 0; b < f->blocks.count; b++) {
            for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
                IrValue *peer = NULL;
                if (i->op == IR_COPY_ADDR_OP && i->operand_count == 2) {
                    bool a_in = i->operands[0]->id < vc && slot_of[i->operands[0]->id] >= 0;
                    bool b_in = i->operands[1]->id < vc && slot_of[i->operands[1]->id] >= 0;
                    if (a_in && !b_in) peer = i->operands[1];
                    else if (b_in && !a_in) peer = i->operands[0];
                } else if (i->op == IR_STORE_OP && i->operand_count == 2) {
                    bool dst_in = i->operands[1]->id < vc && slot_of[i->operands[1]->id] >= 0;
                    const IrValue *sv = i->operands[0];
                    if (dst_in && sv->def && sv->def->op == IR_LOAD_OP &&
                        sv->def->operand_count == 1 && sv->def->operands[0]->ty == ety) {
                        peer = sv->def->operands[0];
                    } else if (!dst_in && sv->def && sv->def->op == IR_LOAD_OP &&
                               sv->def->operand_count == 1 &&
                               sv->def->operands[0]->id < vc &&
                               slot_of[sv->def->operands[0]->id] >= 0) {
                        peer = i->operands[1];
                    }
                }
                if (!peer || !peer->is_addr || peer->ty != ety) continue;
                /* Trace static begin_access back to root alloc_stack. */
                IrValue *root = peer;
                for (int d = 0; d < 8 && root->def && mem_inst_is_static_begin_access(root->def); d++)
                    root = root->def->operands[0];
                if (!root || !root->def || root->def->op != IR_ALLOC_STACK_OP ||
                    root->def->operand_count != 0 || root->def->result_count != 1 ||
                    root->own != IR_NONE || root->id >= vc) {
                    return false;
                }
                if (keep_scopes && pinned[root->id]) return false;
                if (slot_of[root->id] < 0) {
                    slot_of[root->id] = (int32_t)comp.count;
                    *ONE_PUSH(arena, &comp) = (SpeSlot){.alloc = root->def, .sv = root};
                }
            }
        }
    }

    /* Validate every instruction touching any value in `slot_of`. */
    ir_preds(f);
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            bool touches = false;
            for (uint32_t n = 0; n < i->operand_count; n++) {
                if (i->operands[n] && i->operands[n]->id < vc &&
                    slot_of[i->operands[n]->id] >= 0) {
                    touches = true;
                    break;
                }
            }
            if (!touches) continue;
            if (mem_inst_is_static_begin_access(i)) continue;
            if (i->op == IR_END_ACCESS_OP && i->operand_count == 1) continue;
            if (i->op == IR_DESTROY_ADDR_OP && i->operand_count == 1) continue;
            if ((i->op == IR_DEBUG_VALUE_OP || i->op == IR_FIX_LIFETIME_OP) && !keep_scopes)
                continue;
            if (i->op == IR_DEALLOC_STACK_OP && i->operand_count == 1) {
                int32_t sid = slot_of[i->operands[0]->id];
                if (sid < 0 || i->operands[0] != comp.items[sid].sv) return false;
                comp.items[sid].deallocs++;
                continue;
            }
            if (i->op == IR_COPY_ADDR_OP && i->operand_count == 2) {
                if (i->operands[0]->id >= vc || slot_of[i->operands[0]->id] < 0 ||
                    i->operands[1]->id >= vc || slot_of[i->operands[1]->id] < 0)
                    return false;
                continue;
            }
            if (i->op == IR_INJECT_ENUM_ADDR_OP && i->operand_count == 1 &&
                i->at.decl == none_d) {
                continue;
            }
            if (i->op == IR_INIT_ENUM_DATA_ADDR_OP && i->operand_count == 1 &&
                i->at.decl == some_d) {
                int32_t sid = slot_of[i->operands[0]->id];
                bool *derived = mem_collect_derived(f, arena, comp.items[sid].sv, vc);
                IrInst *inj = NULL, *ss = NULL;
                bool needs_tmp = false;
                if (!enum_find_init_inject(arena, i, derived, vc, &inj, &ss, &needs_tmp)) {
                    return false;
                }
                continue;
            }
            if ((i->op == IR_TAKE_ENUM_DATA_ADDR_OP || i->op == IR_ENUM_DATA_ADDR_OP) &&
                i->operand_count == 1 && i->result_count == 1 && i->at.decl == some_d) {
                if (!spe_take_uses_ok(f, i->results[0], pay_ty, keep_scopes)) return false;
                continue;
            }
            if (i->op == IR_SWITCH_ENUM_ADDR_OP && i->operand_count == 1) {
                if (!spe_can_lower_switch_addr(f, i, some_d, none_d)) return false;
                continue;
            }
            if (i->op == IR_STORE_OP && i->operand_count == 2 &&
                i->operands[1]->id < vc && slot_of[i->operands[1]->id] >= 0) {
                if (i->operands[0]->id < vc && slot_of[i->operands[0]->id] >= 0) return false;
                const IrValue *vv = i->operands[0];
                if (vv->is_addr || vv->own != IR_NONE || !vv->def) return false;
                if (vv->def->op == IR_ENUM_OP && vv->def->at.ty == ety &&
                    ((vv->def->at.decl == some_d && vv->def->operand_count == 1 &&
                      vv->def->operands[0]->ty == pay_ty) ||
                     (vv->def->at.decl == none_d && vv->def->operand_count == 0))) {
                    continue;
                }
                if (vv->def->op == IR_LOAD_OP && vv->def->operand_count == 1 &&
                    vv->def->operands[0]->id < vc &&
                    slot_of[vv->def->operands[0]->id] >= 0) {
                    continue;
                }
                return false;
            }
            if (i->op == IR_LOAD_OP && i->operand_count == 1 && i->result_count == 1) {
                if (!spe_load_uses_ok(f, i, some_d, none_d, slot_of, vc, keep_scopes))
                    return false;
                continue;
            }
            return false;
        }
    }
    for (uint32_t k = 0; k < comp.count; k++) {
        if (!comp.items[k].deallocs) return false;
    }

    /* Allocate (tag_slot: Int1, pay_slot: pay_ty) for every slot in the component. */
    for (uint32_t k = 0; k < comp.count; k++) {
        IrInst *alloc = comp.items[k].alloc;
        IrInst *ta = ir_insert_before(alloc, IR_ALLOC_STACK_OP, NULL, 0,
                                      &(IrAttrs){.ty = i1_ty}, NULL, 0);
        IrInst *pa = ir_insert_before(alloc, IR_ALLOC_STACK_OP, NULL, 0,
                                      &(IrAttrs){.ty = pay_ty}, NULL, 0);
        if (!ta || ta->result_count != 1 || !pa || pa->result_count != 1) return false;
        comp.items[k].tag_slot = ta->results[0];
        comp.items[k].pay_slot = pa->results[0];
    }

    /* Pre-emit scalar loads of (tag_slot, pay_slot) AT each original load site
     * so replacement loads always execute strictly before dealloc_stack and
     * before any subsequent store into the same slot. */
    IrValue **load_tag = ONE_NEW_N(arena, IrValue *, vc);
    IrValue **load_pay = ONE_NEW_N(arena, IrValue *, vc);
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (i->op != IR_LOAD_OP || i->operand_count != 1 || i->result_count != 1) continue;
            if (!i->operands[0] || i->operands[0]->id >= vc) continue;
            int32_t sid = slot_of[i->operands[0]->id];
            if (sid < 0) continue;
            IrValue *lv = i->results[0];
            bool need_tag = false, need_pay = false;
            for (uint32_t b2 = 0; b2 < f->blocks.count; b2++) {
                for (const IrInst *u = f->blocks.items[b2]->first; u; u = u->next) {
                    if (u->op == IR_UNCHECKED_ENUM_DATA_OP && u->operand_count == 1 &&
                        u->operands[0] == lv) {
                        need_pay = true;
                    } else if (u->op == IR_SWITCH_ENUM_OP && u->operands[0] == lv) {
                        need_tag = true;
                        const IrSucc *edge = &u->at.succs[spe_some_edge(u, some_d)];
                        if (edge->block->params.count > edge->count) need_pay = true;
                    } else if (u->op == IR_STORE_OP && u->operand_count == 2 &&
                               u->operands[0] == lv) {
                        need_tag = true;
                        need_pay = true;
                    }
                }
            }
            IrValue *ts = comp.items[sid].tag_slot;
            IrValue *ps = comp.items[sid].pay_slot;
            if (need_tag) {
                IrInst *lt = ir_insert_before(i, IR_LOAD_OP, &ts, 1,
                                              &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                load_tag[lv->id] = lt->results[0];
            }
            if (need_pay) {
                IrInst *lp = ir_insert_before(i, IR_LOAD_OP, &ps, 1,
                                              &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                load_pay[lv->id] = lp->results[0];
            }
        }
    }

    /* Rewrite all uses in the component. */
    MemReplList rl = {0};
    InstVec dead = {0};
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        for (IrInst *i = bb->first; i; ) {
            IrInst *next = i->next;
            int32_t sid = -1;
            for (uint32_t n = 0; n < i->operand_count; n++) {
                if (i->operands[n] && i->operands[n]->id < vc &&
                    slot_of[i->operands[n]->id] >= 0) {
                    sid = slot_of[i->operands[n]->id];
                    break;
                }
            }
            if (sid < 0) {
                i = next;
                continue;
            }
            if (mem_inst_is_static_begin_access(i) || i->op == IR_END_ACCESS_OP ||
                i->op == IR_DESTROY_ADDR_OP ||
                i->op == IR_DEBUG_VALUE_OP || i->op == IR_FIX_LIFETIME_OP) {
                *ONE_PUSH(arena, &dead) = i;
                i = next;
                continue;
            }
            if (i->op == IR_DEALLOC_STACK_OP) {
                IrValue *ps = comp.items[sid].pay_slot;
                IrValue *ts = comp.items[sid].tag_slot;
                (void)ir_insert_before(i, IR_DEALLOC_STACK_OP, &ps, 1, NULL, NULL, 0);
                (void)ir_insert_before(i, IR_DEALLOC_STACK_OP, &ts, 1, NULL, NULL, 0);
                *ONE_PUSH(arena, &dead) = i;
                i = next;
                continue;
            }
            if (i->op == IR_COPY_ADDR_OP) {
                int32_t src_id = slot_of[i->operands[0]->id];
                int32_t dst_id = slot_of[i->operands[1]->id];
                IrValue *st_s = comp.items[src_id].tag_slot;
                IrValue *sp_s = comp.items[src_id].pay_slot;
                IrValue *dt_s = comp.items[dst_id].tag_slot;
                IrValue *dp_s = comp.items[dst_id].pay_slot;
                IrInst *lt = ir_insert_before(i, IR_LOAD_OP, &st_s, 1,
                                              &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                IrValue *tsops[2] = {lt->results[0], dt_s};
                (void)ir_insert_before(i, IR_STORE_OP, tsops, 2,
                                       &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                IrInst *lp = ir_insert_before(i, IR_LOAD_OP, &sp_s, 1,
                                              &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                IrValue *psops[2] = {lp->results[0], dp_s};
                (void)ir_insert_before(i, IR_STORE_OP, psops, 2,
                                       &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                *ONE_PUSH(arena, &dead) = i;
                i = next;
                continue;
            }
            if (i->op == IR_INJECT_ENUM_ADDR_OP) {
                IrValue *ts = comp.items[sid].tag_slot;
                IrValue *ps = comp.items[sid].pay_slot;
                IrInst *t1 = ir_insert_before(i, IR_INTEGER_LITERAL_OP, NULL, 0,
                                              &(IrAttrs){.ty = i1_ty, .text = sv_from_cstr("1")},
                                              NULL, 0);
                IrValue *z = mem_emit_zero_val(m, f, i, pay_ty);
                IrValue *tsops[2] = {t1->results[0], ts};
                IrValue *psops[2] = {z, ps};
                (void)ir_insert_before(i, IR_STORE_OP, psops, 2,
                                       &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                (void)ir_insert_before(i, IR_STORE_OP, tsops, 2,
                                       &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                *ONE_PUSH(arena, &dead) = i;
                i = next;
                continue;
            }
            if (i->op == IR_INIT_ENUM_DATA_ADDR_OP) {
                bool *derived = mem_collect_derived(f, arena, comp.items[sid].sv, vc);
                IrInst *inj = NULL, *ss = NULL;
                bool needs_tmp = false;
                (void)enum_find_init_inject(arena, i, derived, vc, &inj, &ss, &needs_tmp);
                IrValue *ts = comp.items[sid].tag_slot;
                IrValue *ps = comp.items[sid].pay_slot;
                IrInst *t0 = ir_insert_before(inj, IR_INTEGER_LITERAL_OP, NULL, 0,
                                              &(IrAttrs){.ty = i1_ty, .text = sv_from_cstr("0")},
                                              NULL, 0);
                IrValue *tsops[2] = {t0->results[0], ts};
                if (ss) {
                    IrValue *pv = ss->operands[0];
                    IrValue *psops[2] = {pv, ps};
                    (void)ir_insert_before(inj, IR_STORE_OP, psops, 2,
                                           &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                    (void)ir_insert_before(inj, IR_STORE_OP, tsops, 2,
                                           &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                    next = inj->next;
                    ir_remove(inj);
                    ir_remove(ss);
                    ir_remove(i);
                } else {
                    /* Sub-projections write directly into pay_slot before inj. */
                    mem_repl_add(arena, &rl, i->results[0], ps);
                    (void)ir_insert_before(inj, IR_STORE_OP, tsops, 2,
                                           &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                    next = inj->next;
                    *ONE_PUSH(arena, &dead) = inj;
                    *ONE_PUSH(arena, &dead) = i;
                }
                i = next;
                continue;
            }
            if (i->op == IR_TAKE_ENUM_DATA_ADDR_OP || i->op == IR_ENUM_DATA_ADDR_OP) {
                IrValue *ps = comp.items[sid].pay_slot;
                mem_repl_add(arena, &rl, i->results[0], ps);
                *ONE_PUSH(arena, &dead) = i;
                i = next;
                continue;
            }
            if (i->op == IR_SWITCH_ENUM_ADDR_OP) {
                IrValue *ts = comp.items[sid].tag_slot;
                IrBlock *some_bb = NULL, *none_bb = NULL;
                for (uint32_t k = 0; k < 2; k++) {
                    if (!i->at.cases[k].is_default) {
                        if (i->at.cases[k].decl == some_d) some_bb = i->at.succs[k].block;
                        else none_bb = i->at.succs[k].block;
                    }
                }
                for (uint32_t k = 0; k < 2; k++) {
                    if (i->at.cases[k].is_default) {
                        if (!some_bb) some_bb = i->at.succs[k].block;
                        else none_bb = i->at.succs[k].block;
                    }
                }
                IrInst *lt = ir_insert_before(i, IR_LOAD_OP, &ts, 1,
                                              &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                IrB eb = {.m = m, .f = f, .block = bb, .loc = i->loc, .scope = i->scope};
                ir_remove(i);
                irb_cond_br(&eb, lt->results[0], none_bb, some_bb);
                i = NULL;
                continue;
            }
            if (i->op == IR_STORE_OP) {
                int32_t dst_id = slot_of[i->operands[1]->id];
                IrValue *dt_s = comp.items[dst_id].tag_slot;
                IrValue *dp_s = comp.items[dst_id].pay_slot;
                IrValue *vv = i->operands[0];
                if (vv->def->op == IR_ENUM_OP) {
                    bool is_some = (vv->def->at.decl == some_d);
                    IrInst *tv = ir_insert_before(i, IR_INTEGER_LITERAL_OP, NULL, 0,
                                                  &(IrAttrs){.ty = i1_ty,
                                                             .text = sv_from_cstr(is_some ? "0" : "1")},
                                                  NULL, 0);
                    IrValue *pv = is_some ? vv->def->operands[0]
                                          : mem_emit_zero_val(m, f, i, pay_ty);
                    IrValue *psops[2] = {pv, dp_s};
                    IrValue *tsops[2] = {tv->results[0], dt_s};
                    (void)ir_insert_before(i, IR_STORE_OP, psops, 2,
                                           &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                    (void)ir_insert_before(i, IR_STORE_OP, tsops, 2,
                                           &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                } else {
                    /* vv->def is IR_LOAD_OP of a slot in the component; reuse the values
                     * loaded at vv->def so dealloc_stack / later stores cannot invalidate them. */
                    IrValue *lt_v = load_tag[vv->id];
                    IrValue *lp_v = load_pay[vv->id];
                    IrValue *psops[2] = {lp_v, dp_s};
                    IrValue *tsops[2] = {lt_v, dt_s};
                    (void)ir_insert_before(i, IR_STORE_OP, psops, 2,
                                           &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                    (void)ir_insert_before(i, IR_STORE_OP, tsops, 2,
                                           &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                }
                *ONE_PUSH(arena, &dead) = i;
                i = next;
                continue;
            }
            if (i->op == IR_LOAD_OP) {
                IrValue *lv = i->results[0];
                IrValue *lt_v = load_tag[lv->id];
                IrValue *lp_v = load_pay[lv->id];
                for (uint32_t b2 = 0; b2 < f->blocks.count; b2++) {
                    IrBlock *ub = f->blocks.items[b2];
                    for (IrInst *u = ub->first; u; ) {
                        IrInst *unext = u->next;
                        if (u->op == IR_UNCHECKED_ENUM_DATA_OP && u->operand_count == 1 &&
                            u->operands[0] == lv) {
                            mem_repl_add(arena, &rl, u->results[0], lp_v);
                            *ONE_PUSH(arena, &dead) = u;
                        } else if (u->op == IR_SWITCH_ENUM_OP && u->operands[0] == lv) {
                            if (u == next) next = NULL;
                            spe_lower_switch(u, lt_v, lp_v, ety, some_d, none_d, arena);
                            unext = NULL;
                        } else if ((u->op == IR_DEBUG_VALUE_OP || u->op == IR_FIX_LIFETIME_OP) &&
                                   u->operand_count >= 1 && u->operands[0] == lv) {
                            *ONE_PUSH(arena, &dead) = u;
                        }
                        u = unext;
                    }
                }
                *ONE_PUSH(arena, &dead) = i;
                i = next;
                continue;
            }
            i = next;
        }
    }
    for (uint32_t k = 0; k < comp.count; k++) *ONE_PUSH(arena, &dead) = comp.items[k].alloc;
    (void)mem_repl_apply(f, arena, &rl);
    (void)mem_remove_dead_list(&dead);
    return true;
}

/* ---- Part 1: Recursive SROA (structs, tuples, trivial enums) ---- */

static bool try_sroa_struct_or_tuple(IrModule *m, IrFunc *f, Arena *arena, IrInst *alloc,
                                     const bool *pinned, bool keep_scopes) {
    if (!alloc || alloc->op != IR_ALLOC_STACK_OP || alloc->operand_count != 0 ||
        alloc->result_count != 1)
        return false;
    IrValue *sv = alloc->results[0];
    if (!sv->is_addr || sv->own != IR_NONE) return false;
    if (keep_scopes && sv->id < f->value_count && pinned[sv->id]) return false;

    const Ty *st = sv->ty;
    if (!mem_is_trivial_ty(m, f, st)) return false;

    bool is_struct = false;
    bool is_tuple = false;
    DclList fields = {0};
    uint32_t nf = 0;
    const Ty *ft[MEM_SROA_MAX_FIELDS];

    const Dcl *decl = ty_decl(st);
    if (decl && decl->kind == DCL_STRUCT) {
        if (dcl_foreign(m->cx, decl)) return false;
        if (!dcl_fields(m->cx, decl, &fields)) return false;
        if (fields.count < 1 || fields.count > MEM_SROA_MAX_FIELDS) return false;
        nf = fields.count;
        for (uint32_t k = 0; k < nf; k++) {
            ft[k] = ty_of_member(m->cx, st, fields.items[k], f->generics);
            if (!mem_is_trivial_ty(m, f, ft[k])) return false;
        }
        is_struct = true;
    } else if (st->kind == TY_TUPLE) {
        if (st->as.tuple.count < 1 || st->as.tuple.count > MEM_SROA_MAX_FIELDS) return false;
        nf = st->as.tuple.count;
        for (uint32_t k = 0; k < nf; k++) {
            ft[k] = st->as.tuple.elems[k].type;
            if (!mem_is_trivial_ty(m, f, ft[k])) return false;
        }
        is_tuple = true;
    } else {
        return false;
    }

    uint32_t vc = f->value_count;
    bool *derived = mem_collect_derived(f, arena, sv, vc);

    uint32_t dealloc_count = 0;
    bool saw_proj_or_copy = false;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            for (uint32_t n = 0; n < i->operand_count; n++) {
                const IrValue *op = i->operands[n];
                if (!op || op->id >= vc || !derived[op->id]) continue;
                bool ok = false;
                if (mem_inst_is_static_begin_access(i) && n == 0 &&
                    i->results[0]->id < vc && derived[i->results[0]->id]) {
                    ok = true;
                } else if (i->op == IR_END_ACCESS_OP && n == 0 && i->operand_count == 1 &&
                           op != sv) {
                    ok = true;
                } else if (is_struct && i->op == IR_STRUCT_ELEMENT_ADDR_OP &&
                           n == 0 && i->operand_count == 1 && i->result_count == 1 &&
                           i->results[0]->is_addr && i->results[0]->own == IR_NONE &&
                           i->at.decl) {
                    for (uint32_t k = 0; k < nf; k++) {
                        if (fields.items[k] == i->at.decl && i->results[0]->ty == ft[k]) {
                            ok = true;
                            saw_proj_or_copy = true;
                            break;
                        }
                    }
                } else if (is_tuple && i->op == IR_TUPLE_ELEMENT_ADDR_OP &&
                           n == 0 && i->operand_count == 1 && i->result_count == 1 &&
                           i->results[0]->is_addr && i->results[0]->own == IR_NONE &&
                           i->at.index < nf && i->results[0]->ty == ft[i->at.index]) {
                    ok = true;
                    saw_proj_or_copy = true;
                } else if (mem_inst_is_trivial_store(i, op)) {
                    ok = true;
                } else if (mem_inst_is_trivial_load(i, op)) {
                    ok = true;
                } else if (i->op == IR_COPY_ADDR_OP && i->operand_count == 2 &&
                           i->operands[0]->ty == st && i->operands[1]->ty == st) {
                    ok = true;
                    saw_proj_or_copy = true;
                } else if (i->op == IR_DEALLOC_STACK_OP && n == 0 && i->operand_count == 1 &&
                           op == sv) {
                    dealloc_count++;
                    ok = true;
                } else if ((i->op == IR_DEBUG_VALUE_OP || i->op == IR_FIX_LIFETIME_OP) &&
                           !keep_scopes) {
                    ok = true;
                }
                if (!ok) return false;
            }
        }
    }
    if (!dealloc_count) return false;
    /* For 1-field structs / 1-element tuples, only peel if field-projected or copied. */
    if (nf == 1 && !saw_proj_or_copy) return false;

    /* Reject splitting when a projected field address flows into a terminator
     * block-parameter edge (two distinct fields sharing one edge param would
     * break single-owner invariants in ir_verify_flow). */
    bool *proj_vals = ONE_NEW_N(arena, bool, vc);
    bool any_proj = false;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (((is_struct && i->op == IR_STRUCT_ELEMENT_ADDR_OP) ||
                 (is_tuple && i->op == IR_TUPLE_ELEMENT_ADDR_OP)) &&
                i->operand_count == 1 && i->result_count == 1 &&
                i->operands[0]->id < vc && derived[i->operands[0]->id] &&
                i->results[0]->id < vc) {
                proj_vals[i->results[0]->id] = true;
                any_proj = true;
            }
        }
    }
    if (any_proj) {
        for (int it = 0; it < 8; it++) {
            bool ch = false;
            for (uint32_t b = 0; b < f->blocks.count; b++) {
                for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
                    if (i->result_count != 1 || i->operand_count < 1) continue;
                    IrOp op = i->op;
                    if ((op == IR_BEGIN_ACCESS_OP && !(i->at.flags & IR_F_DYNAMIC)) ||
                        op == IR_STRUCT_ELEMENT_ADDR_OP || op == IR_TUPLE_ELEMENT_ADDR_OP) {
                        const IrValue *src = i->operands[0];
                        IrValue *dst = i->results[0];
                        if (src && dst && src->id < vc && dst->id < vc &&
                            proj_vals[src->id] && !proj_vals[dst->id]) {
                            proj_vals[dst->id] = true;
                            ch = true;
                        }
                    }
                }
            }
            if (!ch) break;
        }
        for (uint32_t b = 0; b < f->blocks.count; b++) {
            const IrInst *term = f->blocks.items[b]->last;
            if (!term || !(ir_op_info[term->op].flags & IR_OPF_TERM)) continue;
            /* Inspecting a tag does not pass the projected address to
             * a successor. Keep rejecting forwarded field addresses. */
            uint32_t first = term->op == IR_SWITCH_ENUM_ADDR_OP ? 1u : 0u;
            for (uint32_t n = first; n < term->operand_count; n++) {
                const IrValue *op = term->operands[n];
                if (op && op->id < vc && proj_vals[op->id]) return false;
            }
        }
    }

    /* Create per-field alloc_stack slots right before `alloc`. */
    IrValue *fslots[MEM_SROA_MAX_FIELDS];
    for (uint32_t k = 0; k < nf; k++) {
        IrInst *fa = ir_insert_before(alloc, IR_ALLOC_STACK_OP, NULL, 0,
                                      &(IrAttrs){.ty = ft[k]}, NULL, 0);
        if (!fa || fa->result_count != 1) return false;
        fslots[k] = fa->results[0];
    }

    MemReplList rl = {0};
    InstVec dead = {0};
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (IrInst *i = f->blocks.items[b]->first; i; ) {
            IrInst *next = i->next;
            if (i == alloc) {
                *ONE_PUSH(arena, &dead) = i;
                i = next;
                continue;
            }
            if (!mem_inst_touches_set(i, derived, vc)) {
                i = next;
                continue;
            }
            if (is_struct && i->op == IR_STRUCT_ELEMENT_ADDR_OP) {
                for (uint32_t k = 0; k < nf; k++) {
                    if (fields.items[k] == i->at.decl) {
                        mem_repl_add(arena, &rl, i->results[0], fslots[k]);
                        break;
                    }
                }
                *ONE_PUSH(arena, &dead) = i;
            } else if (is_tuple && i->op == IR_TUPLE_ELEMENT_ADDR_OP) {
                mem_repl_add(arena, &rl, i->results[0], fslots[i->at.index]);
                *ONE_PUSH(arena, &dead) = i;
            } else if (i->op == IR_STORE_OP) {
                IrValue *agg = i->operands[0];
                for (uint32_t k = 0; k < nf; k++) {
                    IrValue *ev = NULL;
                    if (is_struct) {
                        if (agg->def && agg->def->op == IR_STRUCT_OP &&
                            agg->def->at.ty == st && agg->def->operand_count == nf &&
                            agg->def->operands[k]->ty == ft[k]) {
                            ev = agg->def->operands[k];
                        } else {
                            IrInst *ex = ir_insert_before(i, IR_STRUCT_EXTRACT_OP, &agg, 1,
                                                          &(IrAttrs){.decl = fields.items[k]},
                                                          NULL, 0);
                            ev = ex->results[0];
                        }
                    } else {
                        if (agg->def && agg->def->op == IR_TUPLE_OP &&
                            agg->def->at.ty == st && agg->def->operand_count == nf &&
                            agg->def->operands[k]->ty == ft[k]) {
                            ev = agg->def->operands[k];
                        } else {
                            IrInst *ex = ir_insert_before(i, IR_TUPLE_EXTRACT_OP, &agg, 1,
                                                          &(IrAttrs){.index = k}, NULL, 0);
                            ev = ex->results[0];
                        }
                    }
                    IrValue *sops[2] = {ev, fslots[k]};
                    (void)ir_insert_before(i, IR_STORE_OP, sops, 2,
                                           &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                }
                *ONE_PUSH(arena, &dead) = i;
            } else if (i->op == IR_LOAD_OP) {
                IrValue *lvals[MEM_SROA_MAX_FIELDS];
                for (uint32_t k = 0; k < nf; k++) {
                    IrInst *ld = ir_insert_before(i, IR_LOAD_OP, &fslots[k], 1,
                                                  &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                    lvals[k] = ld->results[0];
                }
                IrInst *agg = ir_insert_before(i, is_struct ? IR_STRUCT_OP : IR_TUPLE_OP,
                                               lvals, nf, &(IrAttrs){.ty = st}, NULL, 0);
                mem_repl_add(arena, &rl, i->results[0], agg->results[0]);
                *ONE_PUSH(arena, &dead) = i;
            } else if (i->op == IR_COPY_ADDR_OP) {
                IrValue *src = i->operands[0];
                IrValue *dst = i->operands[1];
                bool src_in = src->id < vc && derived[src->id];
                bool dst_in = dst->id < vc && derived[dst->id];
                IrValue *lvals[MEM_SROA_MAX_FIELDS];
                if (src_in) {
                    for (uint32_t k = 0; k < nf; k++) {
                        IrInst *ld = ir_insert_before(i, IR_LOAD_OP, &fslots[k], 1,
                                                      &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                        lvals[k] = ld->results[0];
                    }
                } else {
                    IrInst *ld = ir_insert_before(i, IR_LOAD_OP, &src, 1,
                                                  &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                    IrValue *agg = ld->results[0];
                    for (uint32_t k = 0; k < nf; k++) {
                        IrInst *ex = is_struct
                            ? ir_insert_before(i, IR_STRUCT_EXTRACT_OP, &agg, 1,
                                               &(IrAttrs){.decl = fields.items[k]}, NULL, 0)
                            : ir_insert_before(i, IR_TUPLE_EXTRACT_OP, &agg, 1,
                                               &(IrAttrs){.index = k}, NULL, 0);
                        lvals[k] = ex->results[0];
                    }
                }
                if (dst_in) {
                    for (uint32_t k = 0; k < nf; k++) {
                        IrValue *sops[2] = {lvals[k], fslots[k]};
                        (void)ir_insert_before(i, IR_STORE_OP, sops, 2,
                                               &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                    }
                } else {
                    IrInst *agg = ir_insert_before(i, is_struct ? IR_STRUCT_OP : IR_TUPLE_OP,
                                                   lvals, nf, &(IrAttrs){.ty = st}, NULL, 0);
                    IrValue *sops[2] = {agg->results[0], dst};
                    (void)ir_insert_before(i, IR_STORE_OP, sops, 2,
                                           &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                }
                *ONE_PUSH(arena, &dead) = i;
            } else if (i->op == IR_DEALLOC_STACK_OP) {
                for (uint32_t k = nf; k > 0; k--) {
                    (void)ir_insert_before(i, IR_DEALLOC_STACK_OP, &fslots[k - 1], 1,
                                           NULL, NULL, 0);
                }
                *ONE_PUSH(arena, &dead) = i;
            } else if (i->op == IR_BEGIN_ACCESS_OP || i->op == IR_END_ACCESS_OP ||
                       i->op == IR_DEBUG_VALUE_OP || i->op == IR_FIX_LIFETIME_OP) {
                *ONE_PUSH(arena, &dead) = i;
            }
            i = next;
        }
    }

    (void)mem_repl_apply(f, arena, &rl);
    (void)mem_remove_dead_list(&dead);
    return true;
}

/* ---- Trivial enum address-to-value lowering ---- */

static bool enum_case_has_payload(OneCx *cx, const Dcl *case_decl, bool *has_payload_out) {
    const DclParam *params = NULL;
    uint32_t count = 0;
    if (!case_decl || !dcl_params(cx, case_decl, &params, &count)) return false;
    *has_payload_out = (count > 0);
    return true;
}

static bool enum_can_lower_switch_addr(OneCx *cx, const IrFunc *f, const IrInst *sw) {
    if (!sw || sw->op != IR_SWITCH_ENUM_ADDR_OP || sw->operand_count != 1 ||
        !sw->at.cases || !sw->at.succs || sw->at.case_count != sw->at.succ_count)
        return false;
    IrBlock *entry = f->blocks.count ? f->blocks.items[0] : NULL;
    for (uint32_t k = 0; k < sw->at.succ_count; k++) {
        if (sw->at.succs[k].count != 0) return false;
        IrBlock *dst = sw->at.succs[k].block;
        if (!dst || dst == entry) return false;
        const IrCase *c = &sw->at.cases[k];
        bool needs_param = false;
        if (c->is_default) {
            needs_param = true;
        } else {
            bool has_p = false;
            if (!enum_case_has_payload(cx, c->decl, &has_p)) return false;
            needs_param = has_p;
        }
        if (!needs_param) continue;
        /* switch_enum provides an implicit leading param on payload & default edges. */
        if (dst->preds.count != 1 || dst->params.count != 0) return false;
        for (uint32_t j = 0; j < k; j++) {
            if (sw->at.succs[j].block == dst) return false;
        }
    }
    return true;
}

/* Check that `init_addr` is only written before `inj` in the same block with
 * no intervening alloc_stack/dealloc_stack/read/write to the enum slot `derived`,
 * and that no sub-projection escapes past `inj`. */
static bool enum_find_init_inject(Arena *arena, const IrInst *init_inst, const bool *derived,
                                  uint32_t vc, IrInst **inject_out, IrInst **single_store_out,
                                  bool *needs_temp_slot_out) {
    if (!init_inst || init_inst->op != IR_INIT_ENUM_DATA_ADDR_OP ||
        init_inst->operand_count != 1 || init_inst->result_count != 1 || !init_inst->at.decl)
        return false;
    IrValue *daddr = init_inst->results[0];
    if (!daddr->is_addr || daddr->own != IR_NONE) return false;
    const Dcl *cdecl = init_inst->at.decl;
    IrInst *single_store = NULL;
    uint32_t stack_depth = 0;
    bool has_sub_proj = false;
    ValueVec tracked = {0};
    ONE_VEC(uint32_t) seen_uses = {0};
    *ONE_PUSH(arena, &tracked) = daddr;
    *ONE_PUSH(arena, &seen_uses) = 0;

    for (IrInst *i = init_inst->next; i; i = i->next) {
        if (i->op == IR_ALLOC_STACK_OP || i->op == IR_ALLOC_PACK_OP ||
            (i->op == IR_PARTIAL_APPLY_OP && (i->at.flags & IR_F_ON_STACK))) {
            stack_depth++;
        } else if (i->op == IR_DEALLOC_STACK_OP || i->op == IR_DEALLOC_PACK_OP) {
            if (stack_depth == 0) return false;
            stack_depth--;
        }

        if (i->op == IR_INJECT_ENUM_ADDR_OP && i->operand_count == 1 &&
            i->operands[0]->id < vc && derived[i->operands[0]->id] &&
            i->at.decl == cdecl) {
            if (!single_store && !has_sub_proj) return false;
            if (stack_depth != 0) return false;
            for (uint32_t t = 0; t < tracked.count; t++) {
                if (seen_uses.items[t] != tracked.items[t]->uses) return false;
            }
            *inject_out = i;
            *single_store_out = single_store;
            *needs_temp_slot_out = (single_store == NULL);
            return true;
        }

        if (mem_inst_touches_set(i, derived, vc)) return false;

        int32_t matched_idx = -1;
        uint32_t matched_op = 0;
        for (uint32_t n = 0; n < i->operand_count; n++) {
            for (uint32_t t = 0; t < tracked.count; t++) {
                if (i->operands[n] == tracked.items[t]) {
                    if (matched_idx >= 0) return false;
                    matched_idx = (int32_t)t;
                    matched_op = n;
                    seen_uses.items[t]++;
                }
            }
        }
        if (matched_idx < 0) continue;
        IrValue *tv = tracked.items[matched_idx];

        if (mem_inst_is_trivial_store(i, tv) && matched_op == 1) {
            if (matched_idx == 0) {
                if (single_store || has_sub_proj) return false;
                single_store = i;
            }
        } else if (i->op == IR_COPY_ADDR_OP && i->operand_count == 2 && matched_op == 1 &&
                   i->operands[0]->ty == tv->ty && !single_store) {
            has_sub_proj = true;
        } else if ((i->op == IR_STRUCT_ELEMENT_ADDR_OP || i->op == IR_TUPLE_ELEMENT_ADDR_OP) &&
                   i->operand_count == 1 && matched_op == 0 && i->result_count == 1 &&
                   i->results[0]->is_addr && i->results[0]->own == IR_NONE && !single_store) {
            has_sub_proj = true;
            *ONE_PUSH(arena, &tracked) = i->results[0];
            *ONE_PUSH(arena, &seen_uses) = 0;
        } else {
            return false;
        }
    }
    return false;
}

/* Check that `take_inst` (take_enum_data_addr / unchecked_inplace_enum_data_addr)
 * is only read within the same basic block with no intervening writes to `derived`. */
static bool enum_check_take_read_only(const IrInst *take_inst, const bool *derived, uint32_t vc,
                                      InstVec *loads_out, Arena *arena) {
    IrValue *daddr = take_inst->results[0];
    if (!daddr->is_addr || daddr->own != IR_NONE) return false;
    uint32_t seen = 0;
    for (IrInst *i = take_inst->next; i; i = i->next) {
        if (mem_inst_touches_set(i, derived, vc)) {
            /* Reads of the enum slot are harmless; writes/dealloc/inject invalidate. */
            if (i->op == IR_STORE_OP || i->op == IR_COPY_ADDR_OP ||
                i->op == IR_INJECT_ENUM_ADDR_OP || i->op == IR_INIT_ENUM_DATA_ADDR_OP ||
                i->op == IR_TAKE_ENUM_DATA_ADDR_OP || i->op == IR_DEALLOC_STACK_OP ||
                i->op == IR_DESTROY_ADDR_OP) {
                return false;
            }
        }
        for (uint32_t n = 0; n < i->operand_count; n++) {
            if (i->operands[n] != daddr) continue;
            seen++;
            if (!mem_inst_is_trivial_load(i, daddr)) return false;
            *ONE_PUSH(arena, loads_out) = i;
        }
        if (seen == daddr->uses) return seen > 0;
    }
    return false;
}

static bool try_lower_trivial_enum_slot(IrModule *m, IrFunc *f, Arena *arena, IrInst *alloc,
                                        const bool *pinned, bool keep_scopes) {
    if (!alloc || alloc->op != IR_ALLOC_STACK_OP || alloc->operand_count != 0 ||
        alloc->result_count != 1)
        return false;
    IrValue *sv = alloc->results[0];
    if (!sv->is_addr || sv->own != IR_NONE) return false;
    if (keep_scopes && sv->id < f->value_count && pinned[sv->id]) return false;

    const Ty *ety = sv->ty;
    const Dcl *decl = ty_decl(ety);
    if (!decl || decl->kind != DCL_ENUM) return false;
    if (!mem_is_trivial_ty(m, f, ety)) return false;

    uint32_t vc = f->value_count;
    bool *derived = mem_collect_derived(f, arena, sv, vc);

    bool changed = false;
    bool saw_enum_addr_op = false;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (!mem_inst_touches_set(i, derived, vc)) continue;
            if (i->op == IR_INJECT_ENUM_ADDR_OP || i->op == IR_INIT_ENUM_DATA_ADDR_OP ||
                i->op == IR_TAKE_ENUM_DATA_ADDR_OP || i->op == IR_ENUM_DATA_ADDR_OP ||
                i->op == IR_SELECT_ENUM_ADDR_OP || i->op == IR_SWITCH_ENUM_ADDR_OP ||
                i->op == IR_COPY_ADDR_OP) {
                saw_enum_addr_op = true;
                break;
            }
        }
        if (saw_enum_addr_op) break;
    }
    if (!saw_enum_addr_op) return false;

    /* Walk each block lowering individual safe enum address ops into value ops. */
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (IrInst *i = f->blocks.items[b]->first; i; ) {
            IrInst *next = i->next;
            if (!mem_inst_touches_set(i, derived, vc)) {
                i = next;
                continue;
            }
            if (i->op == IR_SELECT_ENUM_ADDR_OP && i->operand_count >= 2 && i->result_count == 1 &&
                i->operands[0]->id < vc && derived[i->operands[0]->id]) {
                IrValue *addr = i->operands[0];
                IrInst *ld = ir_insert_before(i, IR_LOAD_OP, &addr, 1,
                                              &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                IrValue **ops = ONE_NEW_N(arena, IrValue *, i->operand_count);
                ops[0] = ld->results[0];
                for (uint32_t n = 1; n < i->operand_count; n++) ops[n] = i->operands[n];
                IrAttrs at = i->at;
                IrInst *sel = ir_insert_before(i, IR_SELECT_ENUM_OP, ops, i->operand_count,
                                               &at, NULL, 0);
                MemReplList rl = {0};
                mem_repl_add(arena, &rl, i->results[0], sel->results[0]);
                mem_repl_apply(f, arena, &rl);
                ir_remove(i);
                changed = true;
                i = next;
                continue;
            }
            if (i->op == IR_INJECT_ENUM_ADDR_OP && i->operand_count == 1 &&
                i->operands[0]->id < vc && derived[i->operands[0]->id] && i->at.decl) {
                bool has_p = false;
                if (enum_case_has_payload(m->cx, i->at.decl, &has_p) && !has_p) {
                    IrValue *addr = i->operands[0];
                    IrInst *ev = ir_insert_before(i, IR_ENUM_OP, NULL, 0,
                                                  &(IrAttrs){.ty = ety, .decl = i->at.decl},
                                                  NULL, 0);
                    IrValue *sops[2] = {ev->results[0], addr};
                    (void)ir_insert_before(i, IR_STORE_OP, sops, 2,
                                           &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                    ir_remove(i);
                    changed = true;
                }
                i = next;
                continue;
            }
            if (i->op == IR_INIT_ENUM_DATA_ADDR_OP && i->operand_count == 1 &&
                i->operands[0]->id < vc && derived[i->operands[0]->id] && i->at.decl) {
                IrInst *inj = NULL;
                IrInst *single_store = NULL;
                bool needs_tmp = false;
                if (enum_find_init_inject(arena, i, derived, vc, &inj, &single_store, &needs_tmp)) {
                    IrValue *addr = inj->operands[0];
                    const Dcl *cdecl = i->at.decl;
                    if (single_store) {
                        IrValue *pv = single_store->operands[0];
                        IrInst *ev = ir_insert_before(inj, IR_ENUM_OP, &pv, 1,
                                                      &(IrAttrs){.ty = ety, .decl = cdecl},
                                                      NULL, 0);
                        IrValue *sops[2] = {ev->results[0], addr};
                        (void)ir_insert_before(inj, IR_STORE_OP, sops, 2,
                                               &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                        next = inj->next;
                        ir_remove(inj);
                        ir_remove(single_store);
                        ir_remove(i);
                        changed = true;
                        i = next;
                        continue;
                    } else if (needs_tmp && mem_is_trivial_ty(m, f, i->results[0]->ty)) {
                        IrValue *daddr = i->results[0];
                        IrInst *tmp = ir_insert_before(i, IR_ALLOC_STACK_OP, NULL, 0,
                                                       &(IrAttrs){.ty = daddr->ty}, NULL, 0);
                        IrValue *tslot = tmp->results[0];
                        MemReplList rl = {0};
                        mem_repl_add(arena, &rl, daddr, tslot);
                        mem_repl_apply(f, arena, &rl);
                        IrInst *ld = ir_insert_before(inj, IR_LOAD_OP, &tslot, 1,
                                                      &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                        (void)ir_insert_before(inj, IR_DEALLOC_STACK_OP, &tslot, 1, NULL, NULL, 0);
                        IrInst *ev = ir_insert_before(inj, IR_ENUM_OP, (IrValue *const *)&ld->results[0], 1,
                                                      &(IrAttrs){.ty = ety, .decl = cdecl},
                                                      NULL, 0);
                        IrValue *sops[2] = {ev->results[0], addr};
                        (void)ir_insert_before(inj, IR_STORE_OP, sops, 2,
                                               &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                        next = inj->next;
                        ir_remove(inj);
                        ir_remove(i);
                        changed = true;
                        i = next;
                        continue;
                    }
                }
                i = next;
                continue;
            }
            if ((i->op == IR_TAKE_ENUM_DATA_ADDR_OP || i->op == IR_ENUM_DATA_ADDR_OP) &&
                i->operand_count == 1 && i->result_count == 1 &&
                i->operands[0]->id < vc && derived[i->operands[0]->id] && i->at.decl) {
                InstVec loads = {0};
                if (enum_check_take_read_only(i, derived, vc, &loads, arena)) {
                    IrValue *addr = i->operands[0];
                    IrInst *ev = ir_insert_before(i, IR_LOAD_OP, &addr, 1,
                                                  &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                    IrInst *pv = ir_insert_before(i, IR_UNCHECKED_ENUM_DATA_OP,
                                                  (IrValue *const *)&ev->results[0], 1,
                                                  &(IrAttrs){.decl = i->at.decl}, NULL, 0);
                    MemReplList rl = {0};
                    for (uint32_t k = 0; k < loads.count; k++) {
                        mem_repl_add(arena, &rl, loads.items[k]->results[0], pv->results[0]);
                    }
                    mem_repl_apply(f, arena, &rl);
                    mem_remove_dead_list(&loads);
                    ir_remove(i);
                    changed = true;
                    i = next;
                    continue;
                }
                i = next;
                continue;
            }
            if (i->op == IR_SWITCH_ENUM_ADDR_OP && i->operand_count == 1 &&
                i->operands[0]->id < vc && derived[i->operands[0]->id]) {
                ir_preds(f);
                if (enum_can_lower_switch_addr(m->cx, f, i)) {
                    IrValue *addr = i->operands[0];
                    IrInst *ev = ir_insert_before(i, IR_LOAD_OP, &addr, 1,
                                                  &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                    for (uint32_t k = 0; k < i->at.succ_count; k++) {
                        IrBlock *dst = i->at.succs[k].block;
                        const IrCase *c = &i->at.cases[k];
                        const Ty *pty = NULL;
                        if (c->is_default) {
                            pty = ety;
                        } else {
                            bool has_p = false;
                            if (enum_case_has_payload(m->cx, c->decl, &has_p) && has_p) {
                                pty = ty_of_member(m->cx, ety, c->decl, f->generics);
                            }
                        }
                        if (!pty) continue;
                        IrValue *pv = ONE_NEW(m->cx->arena, IrValue);
                        *pv = (IrValue){
                            .ty = pty,
                            .is_addr = false,
                            .own = IR_NONE,
                            .block = dst,
                            .index = dst->params.count,
                            .id = f->value_count++,
                        };
                        *ONE_PUSH(m->cx->arena, &dst->params) = pv;
                    }
                    IrAttrs at = i->at;
                    IrB eb = {.m = m, .f = f, .block = f->blocks.items[b], .loc = i->loc,
                              .scope = i->scope};
                    ir_remove(i);
                    (void)irb_inst(&eb, IR_SWITCH_ENUM_OP, (IrValue *const *)&ev->results[0], 1,
                                   &at, NULL, 0);
                    changed = true;
                    break;
                }
                i = next;
                continue;
            }
            i = next;
        }
    }
    return changed;
}

/* Lower copy_addr touching any non-escaping trivial alloc_stack slot into
 * trivial load + store so both SROA and Mem2Reg see plain loads/stores.
 * Never lowers copy_addr on an escaping slot (no promotion benefit). */
static bool lower_trivial_copy_addr(IrModule *m, IrFunc *f, Arena *arena,
                                    const bool *pinned, bool keep_scopes) {
    uint32_t vc = f->value_count;
    if (!vc) return false;
    int32_t *owner = ONE_NEW_N(arena, int32_t, vc);
    for (uint32_t id = 0; id < vc; id++) owner[id] = -1;
    ONE_VEC(bool) slot_ok = {0};
    ONE_VEC(const Ty *) slot_ty = {0};
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (i->op != IR_ALLOC_STACK_OP || i->operand_count != 0 || i->result_count != 1)
                continue;
            IrValue *sv = i->results[0];
            if (!sv->is_addr || sv->own != IR_NONE || sv->id >= vc) continue;
            if (keep_scopes && pinned[sv->id]) continue;
            if (!mem_is_trivial_ty(m, f, sv->ty)) continue;
            owner[sv->id] = (int32_t)slot_ok.count;
            *ONE_PUSH(arena, &slot_ok) = true;
            *ONE_PUSH(arena, &slot_ty) = sv->ty;
        }
    }
    if (!slot_ok.count) return false;
    for (int iter = 0; iter < 6; iter++) {
        bool ch = false;
        for (uint32_t b = 0; b < f->blocks.count; b++) {
            for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
                if (!mem_inst_is_static_begin_access(i)) continue;
                IrValue *op = i->operands[0], *r = i->results[0];
                if (op->id >= vc || r->id >= vc) continue;
                int32_t sid = owner[op->id];
                if (sid < 0 || !slot_ok.items[sid]) continue;
                if (r->ty != slot_ty.items[sid]) {
                    slot_ok.items[sid] = false;
                    continue;
                }
                if (owner[r->id] < 0) {
                    owner[r->id] = sid;
                    ch = true;
                } else if (owner[r->id] != sid) {
                    slot_ok.items[sid] = false;
                    slot_ok.items[owner[r->id]] = false;
                }
            }
        }
        if (!ch) break;
    }
    /* Disqualify any slot that escapes beyond trivial memory/projection ops. */
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            for (uint32_t n = 0; n < i->operand_count; n++) {
                const IrValue *op = i->operands[n];
                if (!op || op->id >= vc) continue;
                int32_t sid = owner[op->id];
                if (sid < 0 || !slot_ok.items[sid]) continue;
                bool ok = false;
                if (mem_inst_is_static_begin_access(i) && n == 0) ok = true;
                else if (i->op == IR_END_ACCESS_OP && n == 0) ok = true;
                else if (mem_inst_is_trivial_store(i, op) && n == 1) ok = true;
                else if (mem_inst_is_trivial_load(i, op) && n == 0) ok = true;
                else if (i->op == IR_COPY_ADDR_OP && i->operand_count == 2) ok = true;
                else if (i->op == IR_STRUCT_ELEMENT_ADDR_OP && n == 0) ok = true;
                else if (i->op == IR_TUPLE_ELEMENT_ADDR_OP && n == 0) ok = true;
                else if (i->op == IR_DEALLOC_STACK_OP && n == 0) ok = true;
                else if ((i->op == IR_DEBUG_VALUE_OP || i->op == IR_FIX_LIFETIME_OP) &&
                         !keep_scopes) ok = true;
                if (!ok) slot_ok.items[sid] = false;
            }
        }
    }

    bool changed = false;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (IrInst *i = f->blocks.items[b]->first; i; ) {
            IrInst *next = i->next;
            if (i->op == IR_COPY_ADDR_OP && i->operand_count == 2) {
                IrValue *src = i->operands[0];
                IrValue *dst = i->operands[1];
                bool src_ok = src->id < vc && owner[src->id] >= 0 && slot_ok.items[owner[src->id]];
                bool dst_ok = dst->id < vc && owner[dst->id] >= 0 && slot_ok.items[owner[dst->id]];
                if (src->ty == dst->ty && (src_ok || dst_ok) &&
                    mem_is_trivial_ty(m, f, src->ty)) {
                    IrInst *ld = ir_insert_before(i, IR_LOAD_OP, &src, 1,
                                                  &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                    IrValue *sops[2] = {ld->results[0], dst};
                    (void)ir_insert_before(i, IR_STORE_OP, sops, 2,
                                           &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                    ir_remove(i);
                    changed = true;
                }
            }
            i = next;
        }
    }
    return changed;
}

bool ir_opt_sroa_pass(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m || !f || !f->blocks.count || !f->value_count) return false;
    if (f->block_count > MEM_MAX_BLOCKS || f->value_count > MEM_MAX_VALUES) return false;
    bool has_cand = false;
    for (uint32_t b = 0; b < f->blocks.count && !has_cand; b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (i->op == IR_ALLOC_STACK_OP || i->op == IR_COPY_ADDR_OP) {
                has_cand = true;
                break;
            }
        }
    }
    if (!has_cand) return false;
    bool keep_scopes = mem_keep_scopes(m);
    bool any = false;
    for (int iter = 0; iter < MEM_SROA_MAX_ITERS; iter++) {
        bool round = false;
        bool *pinned = mem_pinned_values(f, arena);
        bool enum_split = false;
        for (uint32_t b = 0; b < f->blocks.count; b++) {
            for (IrInst *i = f->blocks.items[b]->first; i; ) {
                IrInst *next = i->next;
                if (i->op == IR_ALLOC_STACK_OP && i->result_count == 1) {
                    const Ty *t = i->results[0]->ty;
                    const Dcl *d = ty_decl(t);
                    if ((d && d->kind == DCL_STRUCT) || t->kind == TY_TUPLE) {
                        if (try_sroa_struct_or_tuple(m, f, arena, i, pinned, keep_scopes))
                            round = true;
                    } else if (d && d->kind == DCL_ENUM) {
                        if (try_sroa_single_payload_enum_component(m, f, arena, i, pinned,
                                                                   keep_scopes)) {
                            round = true;
                            enum_split = true;
                            break;
                        }
                        if (try_lower_trivial_enum_slot(m, f, arena, i, pinned, keep_scopes))
                            round = true;
                    }
                }
                i = next;
            }
            if (enum_split) break;
        }
        round |= lower_trivial_copy_addr(m, f, arena, pinned, keep_scopes);
        if (!round) break;
        any = true;
        (void)mem_fold_local_aggregates(f, arena);
    }
    return any;
}

/* ---- Part 2: General CFG-wide Mem2Reg (Pruned SSA) ---- */

typedef struct M2RSlot {
    IrValue *alloc_val;
    IrInst *alloc_inst;
    IrBlock *alloc_block;
    uint32_t slot_id;
    bool ok;
    bool has_any_use;
    bool has_any_def;
    bool *has_def;        /* by block id */
    bool *use_before_def; /* by block id */
    bool *live_in;        /* by block id */
    bool *phi_at;         /* by block id */
    IrValue **phi_val;    /* by block id: block param inserted for this slot */
} M2RSlot;

typedef struct DomTreeChildren {
    uint32_t *head; /* by block id: first child block index + 1 (0 = none) */
    uint32_t *next; /* by block id: next sibling block index + 1 (0 = none) */
    IrBlock **by_id;
} DomTreeChildren;

static DomTreeChildren build_dom_children(const IrFunc *f, const IrDom *dom, Arena *arena) {
    uint32_t bc = f->block_count ? f->block_count : 1;
    DomTreeChildren ch = {
        .head = ONE_NEW_N(arena, uint32_t, bc),
        .next = ONE_NEW_N(arena, uint32_t, bc),
        .by_id = ONE_NEW_N(arena, IrBlock *, bc),
    };
    IrBlock **at = ONE_NEW_N(arena, IrBlock *, bc + 1);
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        if (bb->id < bc) ch.by_id[bb->id] = bb;
        if (bb->id < dom->block_count && dom->size[bb->id]) {
            at[dom->first[bb->id]] = bb;
        }
    }
    uint32_t *stack = ONE_NEW_N(arena, uint32_t, bc + 1);
    uint32_t depth = 0;
    for (uint32_t k = 0; k < bc && at[k]; k++) {
        IrBlock *bb = at[k];
        while (depth && k >= stack[depth - 1] + dom->size[at[stack[depth - 1]]->id])
            depth--;
        if (depth) {
            IrBlock *parent = at[stack[depth - 1]];
            ch.next[bb->id] = ch.head[parent->id];
            ch.head[parent->id] = bb->id + 1;
        }
        stack[depth++] = k;
    }
    return ch;
}

/* Compute per-slot live-in blocks and pruned iterated dominance frontiers. */
static void init_slot_arrays(const IrFunc *f, M2RSlot *s, Arena *arena) {
    uint32_t bc = f->block_count;
    s->has_def = ONE_NEW_N(arena, bool, bc);
    s->use_before_def = ONE_NEW_N(arena, bool, bc);
    s->live_in = ONE_NEW_N(arena, bool, bc);
    s->phi_at = ONE_NEW_N(arena, bool, bc);
    s->phi_val = ONE_NEW_N(arena, IrValue *, bc);
}

static bool dry_run_slot_dfs(const IrFunc *f, const DomTreeChildren *dt, const IrDom *dom,
                             const M2RSlot *s, const int32_t *val_to_slot, uint32_t vc,
                             IrBlock *bb, bool has_val, bool *ok_out) {
    if (!*ok_out) return false;
    bool cur = has_val;
    if (s->phi_at[bb->id]) cur = true;
    for (const IrInst *i = bb->first; i; i = i->next) {
        if (i == s->alloc_inst) {
            cur = false;
            continue;
        }
        if (i->op == IR_DEALLOC_STACK_OP && i->operand_count == 1 &&
            i->operands[0] == s->alloc_val) {
            cur = false;
            continue;
        }
        if (i->op == IR_LOAD_OP && i->operand_count == 1 && i->operands[0]->id < vc &&
            val_to_slot[i->operands[0]->id] == (int32_t)s->slot_id) {
            if (!cur) {
                *ok_out = false;
                return false;
            }
        } else if (i->op == IR_STORE_OP && i->operand_count == 2 && i->operands[1]->id < vc &&
                   val_to_slot[i->operands[1]->id] == (int32_t)s->slot_id) {
            cur = true;
        }
    }
    if (bb->last && bb->last->at.succ_count) {
        for (uint32_t k = 0; k < bb->last->at.succ_count; k++) {
            IrBlock *succ = bb->last->at.succs[k].block;
            if (succ && succ->id < f->block_count && s->phi_at[succ->id] && !cur) {
                *ok_out = false;
                return false;
            }
        }
    }
    for (uint32_t c = dt->head[bb->id]; c; c = dt->next[c - 1]) {
        IrBlock *child = dt->by_id[c - 1];
        if (!child || child->id >= dom->block_count || !dom->size[child->id]) continue;
        if (!dry_run_slot_dfs(f, dt, dom, s, val_to_slot, vc, child, cur, ok_out))
            return false;
    }
    return true;
}

typedef struct RenameFrame {
    IrBlock *bb;
    uint32_t next_child; /* 1-based child index + 1 */
    IrValue **saved_vals;
} RenameFrame;

typedef struct PendingEdgeArg {
    IrBlock *pred;
    uint32_t succ_idx;
    IrValue *val;
    uint32_t slot_id;
} PendingEdgeArg;

typedef struct EdgePlan {
    ONE_VEC(IrValue *) args;
} EdgePlan;

static void append_terminator_edge_args(IrFunc *f, IrBlock *bb,
                                        const EdgePlan *plans, uint32_t succ_count) {
    IrInst *term = bb->last;
    if (!term || !succ_count || term->at.succ_count != succ_count) return;
    uint32_t total_extra = 0;
    for (uint32_t s = 0; s < succ_count; s++) total_extra += plans[s].args.count;
    if (!total_extra) return;

    Arena *arena = f->module->cx->arena;
    uint32_t own = ir_own_operands(term);
    uint32_t new_total = term->operand_count + total_extra;
    IrValue **new_ops = ONE_NEW_N(arena, IrValue *, new_total);
    IrSucc *new_succs = ONE_NEW_N(arena, IrSucc, succ_count);

    uint32_t w = 0;
    for (uint32_t n = 0; n < own; n++) new_ops[w++] = term->operands[n];
    for (uint32_t s = 0; s < succ_count; s++) {
        const IrSucc *old_s = &term->at.succs[s];
        new_succs[s].block = old_s->block;
        new_succs[s].first = w;
        for (uint32_t k = 0; k < old_s->count; k++) {
            new_ops[w++] = term->operands[old_s->first + k];
        }
        for (uint32_t k = 0; k < plans[s].args.count; k++) {
            IrValue *v = plans[s].args.items[k];
            v->uses++;
            new_ops[w++] = v;
        }
        new_succs[s].count = old_s->count + plans[s].args.count;
    }
    term->operands = new_ops;
    term->operand_count = new_total;
    term->at.succs = new_succs;
}

/* Check whether `cand` is a trivial phi param on block `bb` at param index `pidx`.
 * Returns the unique replacement value if all incoming operands are either `cand`
 * or that single value (and non-NULL), otherwise NULL. */
static IrValue *check_trivial_phi(const IrBlock *bb, uint32_t pidx, const IrValue *cand) {
    if (!bb->preds.count) return NULL;
    IrValue *unique = NULL;
    uint32_t np = bb->params.count;
    for (uint32_t p = 0; p < bb->preds.count; p++) {
        const IrBlock *pred = bb->preds.items[p];
        if (!pred->last) return NULL;
        const IrInst *term = pred->last;
        for (uint32_t s = 0; s < term->at.succ_count; s++) {
            const IrSucc *edge = &term->at.succs[s];
            if (edge->block != bb) continue;
            if (edge->count > np) return NULL;
            uint32_t first = np - edge->count;
            if (pidx < first) return NULL; /* terminator-provided implicit param */
            IrValue *incoming = term->operands[edge->first + (pidx - first)];
            if (incoming == cand) continue;
            if (!unique) unique = incoming;
            else if (unique != incoming) return NULL;
        }
    }
    return unique;
}

static void remove_block_param_and_edges(IrFunc *f, IrBlock *bb, uint32_t pidx,
                                         Arena *arena) {
    uint32_t old_np = bb->params.count;
    uint32_t new_np = old_np - 1;
    for (uint32_t k = pidx; k < new_np; k++) {
        bb->params.items[k] = bb->params.items[k + 1];
        bb->params.items[k]->index = k;
    }
    bb->params.count = new_np;

    /* Remove matching edge operand from every predecessor block (deduped). */
    BlockVec seen = {0};
    for (uint32_t p = 0; p < bb->preds.count; p++) {
        IrBlock *pred = bb->preds.items[p];
        bool dup = false;
        for (uint32_t j = 0; j < seen.count; j++) {
            if (seen.items[j] == pred) { dup = true; break; }
        }
        if (dup) continue;
        *ONE_PUSH(arena, &seen) = pred;
        IrInst *term = pred->last;
        if (!term) continue;
        uint32_t own = ir_own_operands(term);
        uint32_t removed = 0;
        for (uint32_t s = 0; s < term->at.succ_count; s++) {
            if (term->at.succs[s].block == bb) removed++;
        }
        if (!removed) continue;
        IrValue **new_ops = ONE_NEW_N(f->module->cx->arena, IrValue *, term->operand_count - removed);
        IrSucc *new_succs = ONE_NEW_N(f->module->cx->arena, IrSucc, term->at.succ_count);
        uint32_t w = 0;
        for (uint32_t n = 0; n < own; n++) new_ops[w++] = term->operands[n];
        for (uint32_t s = 0; s < term->at.succ_count; s++) {
            const IrSucc *old_s = &term->at.succs[s];
            new_succs[s].block = old_s->block;
            new_succs[s].first = w;
            if (old_s->block == bb) {
                uint32_t first = old_np - old_s->count;
                uint32_t drop = pidx - first;
                for (uint32_t k = 0; k < old_s->count; k++) {
                    IrValue *v = term->operands[old_s->first + k];
                    if (k == drop) {
                        if (v->uses) v->uses--;
                    } else {
                        new_ops[w++] = v;
                    }
                }
                new_succs[s].count = old_s->count - 1;
            } else {
                for (uint32_t k = 0; k < old_s->count; k++) {
                    new_ops[w++] = term->operands[old_s->first + k];
                }
                new_succs[s].count = old_s->count;
            }
        }
        term->operands = new_ops;
        term->operand_count = w;
        term->at.succs = new_succs;
    }
}

/* Read projected fields at the original load, keeping a separate borrow
 * for each nontrivial field on all original paths out of the scope. */
static bool mem_narrow_borrows(IrModule *m, IrFunc *f, Arena *a) {
    const uint32_t vc = f->value_count;
    bool *pinned = mem_pinned_values(f, a);
    InstVec *uses = ONE_NEW_N(a, InstVec, vc);
    InstVec loads = {0}, dead = {0};
    MemReplList repl = {0};
    for (uint32_t b = 0; b < f->blocks.count; ++b) {
        for (IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (i->op == IR_LOAD_BORROW_OP) *ONE_PUSH(a, &loads) = i;
            if (i->operand_count == 1 && i->operands[0]->def &&
                i->operands[0]->def->op == IR_LOAD_BORROW_OP)
                *ONE_PUSH(a, &uses[i->operands[0]->id]) = i;
        }
    }
    for (uint32_t k = 0; k < loads.count; ++k) {
        IrInst *load = loads.items[k];
        IrValue *v = load->results[0];
        InstVec list = uses[v->id];
        if (list.count != v->uses || list.count > 16 || v->own != IR_GUARANTEED ||
            v->is_addr || pinned[v->id] || ty_is_dependent(v->ty)) continue;
        const TlInfo *info = tl_info(m->cx, v->ty, f->generics);
        if (!info || !info->is.known || !info->fixed || !info->is.copyable ||
            info->is.address_only || !info->takable || info->raw_layout ||
            info->addressable || info->size <= 8) continue;
        IrInst *fields[8];
        IrValue *values[8];
        uint32_t map[16], n = 0, ends = 0;
        bool ok = true;
        for (uint32_t j = 0; j < list.count; ++j) {
            IrInst *u = list.items[j];
            if (u->op == IR_END_BORROW_OP) { ++ends; continue; }
            if (u->op != IR_STRUCT_EXTRACT_OP && u->op != IR_TUPLE_EXTRACT_OP) {
                ok = false;
                break;
            }
            IrValue *r = u->results[0];
            TlClass c = tl_class(m->cx, r->ty, f->generics);
            uint32_t offset;
            if (!c.known || c.address_only || r->is_addr ||
                r->own != (c.trivial ? IR_NONE : IR_GUARANTEED) ||
                !tl_field_offset(m->cx, v->ty, u->at.decl, u->at.index, f->generics, &offset)) {
                ok = false;
                break;
            }
            uint32_t ix = 0;
            while (ix < n && (fields[ix]->at.decl != u->at.decl ||
                              fields[ix]->at.index != u->at.index)) ++ix;
            if (ix == 8) { ok = false; break; }
            if (ix == n) fields[n++] = u;
            map[j] = ix;
        }
        if (!n || !ends || !ok) continue;
        for (uint32_t j = 0; j < n; ++j) {
            IrInst *u = fields[j];
            bool plain = u->results[0]->own == IR_NONE;
            IrOp op = u->op == IR_STRUCT_EXTRACT_OP ? IR_STRUCT_ELEMENT_ADDR_OP : IR_TUPLE_ELEMENT_ADDR_OP;
            IrInst *addr = ir_insert_before(load, op, load->operands, 1,
                                            &(IrAttrs){.decl = u->at.decl, .index = u->at.index}, NULL, 0);
            IrAttrs flags = {.flags = plain ? IR_F_TRIVIAL : 0};
            values[j] = ir_insert_before(load, plain ? IR_LOAD_OP : IR_LOAD_BORROW_OP,
                                         addr->results, 1, &flags, NULL, 0)->results[0];
        }
        for (uint32_t j = 0; j < list.count; ++j) {
            IrInst *u = list.items[j];
            if (u->op == IR_END_BORROW_OP) {
                for (uint32_t t = n; t; --t)
                    if (values[t - 1]->own == IR_GUARANTEED)
                        ir_insert_before(u, IR_END_BORROW_OP, &values[t - 1], 1, NULL, NULL, 0);
            } else {
                mem_repl_add(a, &repl, u->results[0], values[map[j]]);
            }
            *ONE_PUSH(a, &dead) = u;
        }
        *ONE_PUSH(a, &dead) = load;
    }
    if (!mem_repl_apply(f, a, &repl)) return false;
    return mem_remove_dead_list(&dead);
}

/* Split a trivial aggregate join when all incoming values have already
 * been constructed from scalars. A field shared by every edge dominates
 * the join and needs no parameter. Rebuild a whole value only for users
 * that cannot read a projection directly. */
static bool mem_split_join(IrModule *m, IrFunc *f, Arena *a, IrBlock *bb, uint32_t p,
                           IrValue **parts, uint32_t vc, MemReplList *repl) {
    IrValue *v = bb->params.items[p];
    if (v->id >= vc || v->own != IR_NONE || v->is_addr || !v->uses ||
        bb->preds.count < 2 || bb->preds.count > 16) return false;
    IrInst *source[16];
    IrValue *common[4];
    uint32_t fields = 0, inputs = 0;
    IrOp constructor = ty_is(v->ty, TY_TUPLE) ? IR_TUPLE_OP : IR_STRUCT_OP;
    for (uint32_t j = 0; j < bb->preds.count; ++j) {
        IrBlock *pred = bb->preds.items[j];
        if (j && bb->preds.items[j - 1] == pred) continue;
        IrInst *term = pred->last;
        if (term->op != IR_BR_OP && term->op != IR_COND_BR_OP) return false;
        for (uint32_t k = 0; k < term->at.succ_count; ++k) {
            const IrSucc *s = &term->at.succs[k];
            if (s->block != bb) continue;
            if (s->count != bb->params.count || inputs == 16) return false;
            IrValue *arg = term->operands[s->first + p];
            if (arg->id < vc && parts[arg->id]) arg = parts[arg->id];
            IrInst *d = arg->def;
            if (arg->ty != v->ty || !d || d->op != constructor || d->at.ty != v->ty) return false;
            if (!inputs) {
                fields = d->operand_count;
                if (fields < 2 || fields > 4 || !mem_is_trivial_ty(m, f, v->ty)) return false;
                for (uint32_t el = 0; el < fields; ++el) {
                    common[el] = d->operands[el];
                    if (!mem_is_scalar_gpr_ty(m, f, common[el]->ty, 0)) return false;
                }
            }
            if (d->operand_count != fields) return false;
            for (uint32_t el = 0; el < fields; ++el) {
                IrValue *field = d->operands[el];
                if (field->is_addr || field->own != IR_NONE ||
                    (inputs && field->ty != source[0]->operands[el]->ty)) return false;
                if (common[el] != field) common[el] = NULL;
            }
            source[inputs++] = d;
        }
    }
    if (inputs < 2) return false;
    IrB b = {.m = m, .f = f, .block = bb};
    IrValue *scalars[4];
    for (uint32_t el = 0; el < fields; ++el)
        scalars[el] = common[el] ? common[el] :
            irb_param(&b, bb, source[0]->operands[el]->ty, false, IR_NONE);
    uint32_t edge = 0;
    for (uint32_t j = 0; j < bb->preds.count; ++j) {
        IrBlock *pred = bb->preds.items[j];
        if (j && bb->preds.items[j - 1] == pred) continue;
        IrInst *term = pred->last;
        EdgePlan plans[2] = {0};
        for (uint32_t k = 0; k < term->at.succ_count; ++k) {
            if (term->at.succs[k].block != bb) continue;
            IrInst *d = source[edge++];
            for (uint32_t el = 0; el < fields; ++el)
                if (!common[el]) *ONE_PUSH(a, &plans[k].args) = d->operands[el];
        }
        append_terminator_edge_args(f, pred, plans, term->at.succ_count);
    }
    remove_block_param_and_edges(f, bb, p, a);
    IrInst *agg = ir_insert_before(bb->first, constructor, scalars, fields,
                                    &(IrAttrs){.ty = v->ty}, NULL, 0);
    parts[v->id] = agg->results[0];
    mem_repl_add(a, repl, v, parts[v->id]);
    return true;
}

bool ir_opt_mem_split_values(IrModule *m, IrFunc *f, Arena *a) {
    if (mem_keep_scopes(m) || f->block_count > MEM_MAX_BLOCKS || f->value_count > MEM_MAX_VALUES ||
        !f->blocks.count || !f->value_count || f->sig->async || f->sig->coro != IR_CORO_NONE) return false;
    ir_preds(f);
    uint32_t vc = f->value_count, count;
    IrBlock *const *order = ir_order(f, a, &count);
    IrValue **parts = ONE_NEW_N(a, IrValue *, vc);
    MemReplList repl = {0};
    for (uint32_t j = 1; j < count && repl.pairs.count < 64; ++j) {
        IrBlock *bb = order[j];
        if (bb->params.count > 5) continue;
        for (uint32_t p = bb->params.count; p > 0 && bb->params.count <= 5; --p)
            (void)mem_split_join(m, f, a, bb, p - 1, parts, vc, &repl);
    }
    bool active = mem_repl_apply(f, a, &repl);
    for (unsigned round = 0; round < MEM_COMBINE_ROUNDS && f->value_count <= MEM_MAX_VALUES; ++round) {
        if (!mem_narrow_borrows(m, f, a)) break;
        active = true;
    }
    if (!active) return false;
    (void)mem_fold_local_aggregates(f, a);
    return true;
}

static void eliminate_trivial_phis(IrFunc *f, Arena *arena,
                                   const bool *is_our_phi, uint32_t phi_vc_limit) {
    ir_preds(f);
    for (int iter = 0; iter < 16; iter++) {
        bool changed = false;
        for (uint32_t b = 1; b < f->blocks.count; b++) {
            IrBlock *bb = f->blocks.items[b];
            for (uint32_t p = 0; p < bb->params.count; ) {
                IrValue *pv = bb->params.items[p];
                if (pv->id >= phi_vc_limit || !is_our_phi[pv->id]) {
                    p++;
                    continue;
                }
                IrValue *rep = check_trivial_phi(bb, p, pv);
                if (!rep || rep == pv) {
                    p++;
                    continue;
                }
                MemReplList rl = {0};
                mem_repl_add(arena, &rl, pv, rep);
                mem_repl_apply(f, arena, &rl);
                remove_block_param_and_edges(f, bb, p, arena);
                changed = true;
            }
        }
        if (!changed) break;
    }
}

bool ir_opt_mem2reg_pass(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m || !f || !f->blocks.count || !f->value_count) return false;
    if (f->sig->coro != IR_CORO_NONE) return false;
    if (f->block_count > MEM_MAX_BLOCKS || f->value_count > MEM_MAX_VALUES) return false;

    uint32_t vc = f->value_count;
    uint32_t bc = f->block_count;
    bool has_alloc = false;
    for (uint32_t b = 0; b < f->blocks.count && !has_alloc; b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (i->op == IR_ALLOC_STACK_OP && i->operand_count == 0 && i->result_count == 1) {
                has_alloc = true;
                break;
            }
        }
    }
    if (!has_alloc) return false;
    bool keep_scopes = mem_keep_scopes(m);
    bool *pinned = mem_pinned_values(f, arena);

    int32_t *val_to_slot = ONE_NEW_N(arena, int32_t, vc);
    for (uint32_t i = 0; i < vc; i++) val_to_slot[i] = -1;

    ONE_VEC(M2RSlot) slots = {0};
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        for (IrInst *i = bb->first; i; i = i->next) {
            if (i->op != IR_ALLOC_STACK_OP || i->operand_count != 0 || i->result_count != 1)
                continue;
            IrValue *sv = i->results[0];
            if (!sv->is_addr || sv->own != IR_NONE || sv->id >= vc) continue;
            if (keep_scopes && pinned[sv->id]) continue;
            if (!mem_is_promotable_ty(m, f, sv->ty)) continue;
            if (slots.count >= MEM_MAX_SLOTS) break;
            uint32_t sid = slots.count;
            val_to_slot[sv->id] = (int32_t)sid;
            *ONE_PUSH(arena, &slots) = (M2RSlot){
                .alloc_val = sv,
                .alloc_inst = i,
                .alloc_block = bb,
                .slot_id = sid,
                .ok = true,
            };
        }
    }
    if (!slots.count) return false;

    ir_preds(f);
    uint32_t reach_count = 0;
    IrBlock *const *order = ir_order(f, arena, &reach_count);
    IrDom *dom = ir_dom(f, arena);
    IrFronts fronts = ir_fronts(f, dom, arena);

    bool *is_reach = ONE_NEW_N(arena, bool, bc);
    for (uint32_t k = 0; k < reach_count; k++) is_reach[order[k]->id] = true;
    for (uint32_t s = 0; s < slots.count; s++) {
        if (!slots.items[s].alloc_block || !is_reach[slots.items[s].alloc_block->id])
            slots.items[s].ok = false;
    }

    /* Transitively map static begin_access aliases to their owning slot. */
    for (int iter = 0; iter < 8; iter++) {
        bool ch = false;
        for (uint32_t b = 0; b < f->blocks.count; b++) {
            for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
                if (!mem_inst_is_static_begin_access(i)) continue;
                IrValue *op = i->operands[0], *r = i->results[0];
                if (op->id >= vc || r->id >= vc) continue;
                int32_t sid = val_to_slot[op->id];
                if (sid < 0 || !slots.items[sid].ok) continue;
                if (r->ty != slots.items[sid].alloc_val->ty) {
                    slots.items[sid].ok = false;
                    continue;
                }
                if (val_to_slot[r->id] < 0) {
                    val_to_slot[r->id] = sid;
                    ch = true;
                } else if (val_to_slot[r->id] != sid) {
                    slots.items[sid].ok = false;
                    slots.items[val_to_slot[r->id]].ok = false;
                }
            }
        }
        if (!ch) break;
    }

    /* Validate every use of every slot (and derived alias) across ALL blocks. */
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        for (const IrInst *i = bb->first; i; i = i->next) {
            for (uint32_t n = 0; n < i->operand_count; n++) {
                const IrValue *op = i->operands[n];
                if (!op || op->id >= vc) continue;
                int32_t sid = val_to_slot[op->id];
                if (sid < 0 || !slots.items[sid].ok) continue;
                M2RSlot *s = &slots.items[sid];
                if (!is_reach[bb->id]) {
                    s->ok = false;
                    continue;
                }
                bool valid = false;
                if (mem_inst_is_static_begin_access(i) && n == 0 &&
                    i->results[0]->id < vc && val_to_slot[i->results[0]->id] == sid) {
                    valid = true;
                } else if (i->op == IR_END_ACCESS_OP && n == 0 && i->operand_count == 1 &&
                           op != s->alloc_val) {
                    valid = true;
                } else if (mem_inst_is_trivial_store(i, op) && n == 1) {
                    valid = true;
                    s->has_any_def = true;
                } else if (mem_inst_is_trivial_load(i, op) && n == 0) {
                    valid = true;
                    s->has_any_use = true;
                } else if (i->op == IR_DEALLOC_STACK_OP && n == 0 && i->operand_count == 1 &&
                           op == s->alloc_val) {
                    valid = true;
                } else if (i->op == IR_DESTROY_ADDR_OP && n == 0 && i->operand_count == 1) {
                    /* Safe: mem_is_promotable_ty already guarantees trivial type. */
                    valid = true;
                } else if ((i->op == IR_DEBUG_VALUE_OP || i->op == IR_FIX_LIFETIME_OP) &&
                           !keep_scopes) {
                    valid = true;
                }
                if (!valid) s->ok = false;
            }
        }
    }

    uint32_t ok_count = 0;
    for (uint32_t sid = 0; sid < slots.count; sid++) {
        if (slots.items[sid].ok) ok_count++;
    }
    if (!ok_count) return false;

    /* Per-slot def/use-before-def summary across reachable blocks. */
    for (uint32_t sid = 0; sid < slots.count; sid++) {
        M2RSlot *s = &slots.items[sid];
        if (!s->ok) continue;
        init_slot_arrays(f, s, arena);
    }
    /* Compute per-slot access counts so the hottest slots win register budget first. */
    uint32_t *slot_refs = ONE_NEW_N(arena, uint32_t, slots.count);
    for (uint32_t k = 0; k < reach_count; k++) {
        IrBlock *bb = order[k];
        for (const IrInst *i = bb->first; i; i = i->next) {
            if (i->op == IR_LOAD_OP && i->operand_count == 1 && i->operands[0]->id < vc) {
                int32_t sid = val_to_slot[i->operands[0]->id];
                if (sid >= 0 && slots.items[sid].ok) {
                    slot_refs[sid]++;
                    if (!slots.items[sid].has_def[bb->id]) {
                        slots.items[sid].use_before_def[bb->id] = true;
                    }
                }
            } else if (i->op == IR_STORE_OP && i->operand_count == 2 && i->operands[1]->id < vc) {
                int32_t sid = val_to_slot[i->operands[1]->id];
                if (sid >= 0 && slots.items[sid].ok) {
                    slot_refs[sid]++;
                    slots.items[sid].has_def[bb->id] = true;
                }
            }
        }
    }

    uint32_t *slot_order = ONE_NEW_N(arena, uint32_t, slots.count);
    for (uint32_t sid = 0; sid < slots.count; sid++) slot_order[sid] = sid;
    for (uint32_t a = 1; a < slots.count; a++) {
        uint32_t key = slot_order[a];
        uint32_t kr = slot_refs[key];
        uint32_t b = a;
        while (b > 0 && slot_refs[slot_order[b - 1]] < kr) {
            slot_order[b] = slot_order[b - 1];
            b--;
        }
        slot_order[b] = key;
    }

    DomTreeChildren dt = build_dom_children(f, dom, arena);
    bool func_phi_ok = (f->block_count <= 256);
    uint32_t *planned_params = ONE_NEW_N(arena, uint32_t, bc);
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        if (bb->id < bc) planned_params[bb->id] = bb->params.count;
    }

    /* Compute pruned IDF phi blocks and dry-run check every slot for uninit reads. */
    uint32_t promo_count = 0;
    for (uint32_t oi = 0; oi < slots.count; oi++) {
        uint32_t sid = slot_order[oi];
        M2RSlot *s = &slots.items[sid];
        if (!s->ok) continue;

        /* Dead slot with zero loads: can remove immediately without phis! */
        if (!s->has_any_use) {
            promo_count++;
            continue;
        }
        /* Must have at least one store somewhere. */
        if (!s->has_any_def) {
            s->ok = false;
            continue;
        }

        /* Backward liveness from use_before_def blocks (stopped by def or alloc block). */
        BlockVec work = {0};
        for (uint32_t k = 0; k < reach_count; k++) {
            IrBlock *bb = order[k];
            if (s->use_before_def[bb->id]) {
                if (bb == s->alloc_block) {
                    /* Load before any store in the alloc block itself => uninit read. */
                    s->ok = false;
                    break;
                }
                s->live_in[bb->id] = true;
                *ONE_PUSH(arena, &work) = bb;
            }
        }
        if (!s->ok) continue;
        while (work.count) {
            IrBlock *bb = work.items[--work.count];
            for (uint32_t p = 0; p < bb->preds.count; p++) {
                IrBlock *pred = bb->preds.items[p];
                if (!is_reach[pred->id]) continue;
                if (s->live_in[pred->id] || s->has_def[pred->id] || pred == s->alloc_block)
                    continue;
                s->live_in[pred->id] = true;
                *ONE_PUSH(arena, &work) = pred;
            }
        }

        /* Iterated dominance frontier pruned by live_in. */
        work.count = 0;
        for (uint32_t k = 0; k < reach_count; k++) {
            IrBlock *bb = order[k];
            if (s->has_def[bb->id]) *ONE_PUSH(arena, &work) = bb;
        }
        uint32_t phi_count = 0;
        while (work.count && s->ok) {
            IrBlock *x = work.items[--work.count];
            for (uint32_t fi = fronts.of[x->id]; fi; fi = fronts.items.items[fi].next) {
                IrBlock *y = fronts.items.items[fi].block;
                if (s->phi_at[y->id] || !s->live_in[y->id]) continue;
                if (y == f->blocks.items[0] || y == s->alloc_block) continue;
                /* Require all predecessors of a phi block to be reachable and to
                 * support appended block-parameter edge operands (excludes try_apply). */
                for (uint32_t p = 0; p < y->preds.count; p++) {
                    IrBlock *pr = y->preds.items[p];
                    if (!is_reach[pr->id] || !pr->last) {
                        s->ok = false;
                        break;
                    }
                    IrOp top = pr->last->op;
                    if (top != IR_BR_OP && top != IR_COND_BR_OP &&
                        top != IR_SWITCH_VALUE_OP && top != IR_SWITCH_ENUM_OP) {
                        s->ok = false;
                        break;
                    }
                }
                if (!s->ok) break;
                s->phi_at[y->id] = true;
                phi_count++;
                if (!s->has_def[y->id]) *ONE_PUSH(arena, &work) = y;
            }
        }
        if (!s->ok) continue;

        /* Cost model: zero-phi promotions are always profitable (no edge copies).
         * Inserting block parameters is profitable only for scalar GPR types when
         * the backend can keep them in registers instead of emitting scratch-buffer
         * parallel copies on every predecessor edge. */
        if (phi_count > 0) {
            if (!func_phi_ok || !mem_is_scalar_gpr_ty(m, f, s->alloc_val->ty, 0)) {
                s->ok = false;
                continue;
            }
            for (uint32_t k = 0; k < reach_count; k++) {
                IrBlock *bb = order[k];
                if (!s->phi_at[bb->id]) continue;
                /* High fan-in blocks (e.g. switch loops) pay a scratch-buffer
                 * parallel copy on every edge once the GPR callee-saved pool
                 * saturates; keep the phi cap conservative there (hotness sort
                 * above picks the hottest variables first). */
                uint32_t cap = bb->preds.count > 3 ? 8u : 8u;
                if (planned_params[bb->id] >= cap) {
                    s->ok = false;
                    break;
                }
            }
            if (!s->ok) continue;
        }

        /* Dry-run dominator-tree walk: abort if any load or phi edge lacks a def. */
        bool dry_ok = true;
        (void)dry_run_slot_dfs(f, &dt, dom, s, val_to_slot, vc, f->blocks.items[0], false, &dry_ok);
        if (!dry_ok) {
            s->ok = false;
            continue;
        }
        for (uint32_t k = 0; k < reach_count; k++) {
            IrBlock *bb = order[k];
            if (s->phi_at[bb->id]) planned_params[bb->id]++;
        }
        promo_count++;
    }
    if (!promo_count) return false;

    /* Record which phi params we insert for trivial-phi cleanup later. */
    uint32_t base_vc = f->value_count;
    typedef struct BlockPhiList {
        ONE_VEC(uint32_t) slot_ids;
    } BlockPhiList;
    BlockPhiList *block_phis = ONE_NEW_N(arena, BlockPhiList, bc);

    /* Insert block parameters in deterministic ascending slot_id order. */
    for (uint32_t sid = 0; sid < slots.count; sid++) {
        M2RSlot *s = &slots.items[sid];
        if (!s->ok || !s->has_any_use) continue;
        for (uint32_t k = 0; k < reach_count; k++) {
            IrBlock *bb = order[k];
            if (!s->phi_at[bb->id]) continue;
            IrValue *pv = ONE_NEW(m->cx->arena, IrValue);
            *pv = (IrValue){
                .ty = s->alloc_val->ty,
                .is_addr = false,
                .own = IR_NONE,
                .block = bb,
                .index = bb->params.count,
                .id = f->value_count++,
            };
            *ONE_PUSH(m->cx->arena, &bb->params) = pv;
            s->phi_val[bb->id] = pv;
            *ONE_PUSH(arena, &block_phis[bb->id].slot_ids) = sid;
        }
    }

    /* Iterative dominator-tree rename walk (no C stack overflow on deep CFGs). */
    IrValue **cur_val = ONE_NEW_N(arena, IrValue *, slots.count);
    MemReplList rl = {0};
    InstVec dead = {0};

    RenameFrame *stack = ONE_NEW_N(arena, RenameFrame, reach_count + 1);
    uint32_t depth = 0;
    IrValue **entry_saved = ONE_NEW_N(arena, IrValue *, slots.count);
    stack[depth++] = (RenameFrame){
        .bb = f->blocks.items[0],
        .next_child = dt.head[f->blocks.items[0]->id],
        .saved_vals = entry_saved,
    };
    bool *entered = ONE_NEW_N(arena, bool, bc);

    while (depth) {
        RenameFrame *fr = &stack[depth - 1];
        IrBlock *bb = fr->bb;
        if (!entered[bb->id]) {
            entered[bb->id] = true;
            memcpy(fr->saved_vals, cur_val, sizeof(IrValue *) * slots.count);

            /* Install block's newly-inserted phi params as current reaching defs. */
            for (uint32_t j = 0; j < block_phis[bb->id].slot_ids.count; j++) {
                uint32_t sid = block_phis[bb->id].slot_ids.items[j];
                cur_val[sid] = slots.items[sid].phi_val[bb->id];
            }

            /* Walk instructions in bb. */
            for (IrInst *i = bb->first; i; i = i->next) {
                if (i->op == IR_ALLOC_STACK_OP && i->result_count == 1 &&
                    i->results[0]->id < vc) {
                    int32_t sid = val_to_slot[i->results[0]->id];
                    if (sid >= 0 && slots.items[sid].ok) {
                        cur_val[sid] = NULL;
                        *ONE_PUSH(arena, &dead) = i;
                        continue;
                    }
                }
                if (i->op == IR_LOAD_OP && i->operand_count == 1 && i->operands[0]->id < vc) {
                    int32_t sid = val_to_slot[i->operands[0]->id];
                    if (sid >= 0 && slots.items[sid].ok) {
                        IrValue *rv = cur_val[sid];
                        if (rv) mem_repl_add(arena, &rl, i->results[0], rv);
                        *ONE_PUSH(arena, &dead) = i;
                        continue;
                    }
                }
                if (i->op == IR_STORE_OP && i->operand_count == 2 && i->operands[1]->id < vc) {
                    int32_t sid = val_to_slot[i->operands[1]->id];
                    if (sid >= 0 && slots.items[sid].ok) {
                    cur_val[sid] = i->operands[0];
                    *ONE_PUSH(arena, &dead) = i;
                    continue;
                    }
                }
                if (i->op == IR_DEALLOC_STACK_OP && i->operand_count == 1 &&
                    i->operands[0]->id < vc) {
                    int32_t sid = val_to_slot[i->operands[0]->id];
                    if (sid >= 0 && slots.items[sid].ok) {
                        cur_val[sid] = NULL;
                        *ONE_PUSH(arena, &dead) = i;
                        continue;
                    }
                }
                if ((i->op == IR_BEGIN_ACCESS_OP || i->op == IR_END_ACCESS_OP ||
                     i->op == IR_DESTROY_ADDR_OP ||
                     i->op == IR_DEBUG_VALUE_OP || i->op == IR_FIX_LIFETIME_OP) &&
                    i->operand_count >= 1 && i->operands[0]->id < vc) {
                    int32_t sid = val_to_slot[i->operands[0]->id];
                    if (sid >= 0 && slots.items[sid].ok) {
                        *ONE_PUSH(arena, &dead) = i;
                        continue;
                    }
                }
            }

            /* Record outgoing edge operands for successor phi blocks. */
            if (bb->last && bb->last->at.succ_count) {
                uint32_t sc = bb->last->at.succ_count;
                EdgePlan *plans = ONE_NEW_N(arena, EdgePlan, sc);
                bool any_edge_arg = false;
                for (uint32_t s = 0; s < sc; s++) {
                    IrBlock *succ = bb->last->at.succs[s].block;
                    if (!succ || succ->id >= bc) continue;
                    const BlockPhiList *bp = &block_phis[succ->id];
                    for (uint32_t j = 0; j < bp->slot_ids.count; j++) {
                        uint32_t sid = bp->slot_ids.items[j];
                        IrValue *v = cur_val[sid];
                        if (!v) continue; /* dry-run guarantees non-NULL */
                        *ONE_PUSH(arena, &plans[s].args) = v;
                        any_edge_arg = true;
                    }
                }
                if (any_edge_arg) append_terminator_edge_args(f, bb, plans, sc);
            }
        }

        if (fr->next_child) {
            IrBlock *child = dt.by_id[fr->next_child - 1];
            fr->next_child = dt.next[fr->next_child - 1];
            if (child && child->id < dom->block_count && dom->size[child->id]) {
                IrValue **csaved = ONE_NEW_N(arena, IrValue *, slots.count);
                stack[depth++] = (RenameFrame){
                    .bb = child,
                    .next_child = dt.head[child->id],
                    .saved_vals = csaved,
                };
            }
        } else {
            memcpy(cur_val, fr->saved_vals, sizeof(IrValue *) * slots.count);
            depth--;
        }
    }

    (void)mem_repl_apply(f, arena, &rl);
    (void)mem_remove_dead_list(&dead);

    /* Remove trivial self-referencing phis introduced by this pass. */
    uint32_t end_vc = f->value_count;
    if (end_vc > base_vc) {
        bool *is_our_phi = ONE_NEW_N(arena, bool, end_vc);
        for (uint32_t id = base_vc; id < end_vc; id++) is_our_phi[id] = true;
        eliminate_trivial_phis(f, arena, is_our_phi, end_vc);
    }

    return true;
}

/* ---- Part 3: Zero-copy in-place projection rewriting ---- */

typedef enum LpNodeKind {
    LP_ROOT = 0,
    LP_STRUCT_ELEM,
    LP_TUPLE_ELEM,
    LP_ENUM_DATA,
    LP_ALIAS,
} LpNodeKind;

typedef struct LpNode {
    IrValue *old_val;
    int32_t parent;     /* -1 for root */
    LpNodeKind kind;
    const Dcl *decl;    /* for LP_STRUCT_ELEM / LP_ENUM_DATA */
    uint32_t index;     /* for LP_TUPLE_ELEM */
    IrBlock *in_block;  /* block where enum payload param lives (NULL for extract) */
    IrInst *src_inst;   /* extract/unchecked_enum_data inst (NULL for root/block param) */
    uint32_t param_idx; /* block param index when in_block != NULL */
    IrValue *emitted;   /* emitted address IrValue */
    bool is_leaf;       /* size <= 8: materialize load [trivial] of this address */
} LpNode;

typedef enum LpUseKind {
    LP_USE_SWITCH_ENUM = 0,
    LP_USE_SELECT_ENUM,
    LP_USE_LEAF_LOAD,
    LP_USE_BR_PARAM,
} LpUseKind;

typedef struct LpUse {
    IrInst *inst;
    int32_t node_idx;
    LpUseKind kind;
    uint32_t op_idx; /* for LP_USE_LEAF_LOAD */
} LpUse;

static bool lp_enum_inplace_ok(IrModule *m, IrFunc *f, const Ty *ety, const Dcl *cdecl) {
    if (!m || !m->cx || !ety || !cdecl) return false;
    const TlEnum *en = tl_enum(m->cx, ety, f->generics);
    if (!en) return false;
    const TlCase *found = NULL;
    for (uint32_t k = 0; k < en->case_count; k++) {
        if (en->cases[k].decl == cdecl) {
            found = &en->cases[k];
            break;
        }
    }
    if (!found) return false;
    if (!found->payload) return true;
    const TlInfo *pinfo = tl_info(m->cx, found->payload, f->generics);
    if (!pinfo || !pinfo->fixed) return false;
    for (uint32_t k = 0; k < found->bit_count; k++) {
        if (found->bits[k].offset < pinfo->size) return false;
    }
    return true;
}

static bool lp_ty_size_fixed(IrModule *m, IrFunc *f, const Ty *ty, uint32_t *size_out) {
    if (!ty) return false;
    const TlInfo *info = tl_info(m->cx, ty, f->generics);
    if (!info || !info->fixed) return false;
    *size_out = info->size;
    return true;
}

static const IrValue *lp_addr_root(const IrValue *addr) {
    const IrValue *cur = addr;
    for (int d = 0; d < 16 && cur && cur->def; d++) {
        switch (cur->def->op) {
        case IR_BEGIN_ACCESS_OP:
        case IR_STRUCT_ELEMENT_ADDR_OP:
        case IR_TUPLE_ELEMENT_ADDR_OP:
        case IR_ENUM_DATA_ADDR_OP:
        case IR_TAKE_ENUM_DATA_ADDR_OP:
        case IR_INIT_ENUM_DATA_ADDR_OP:
        case IR_INDEX_ADDR_OP:
        case IR_UNCHECKED_ADDR_CAST_OP:
            if (cur->def->operand_count >= 1) {
                cur = cur->def->operands[0];
                continue;
            }
            break;
        default:
            break;
        }
        break;
    }
    return cur;
}

static bool lp_ptr_is_non_stack_impl(const IrFunc *f, const IrValue *ptr_root,
                                     const IrValue **vis, uint32_t *nvis, uint32_t depth) {
    if (!ptr_root || depth > 8u) return false;
    if (!ptr_root->def) {
        if (!ptr_root->block || !f || !f->blocks.count) return false;
        if (ptr_root->block == f->blocks.items[0]) return true; /* entry block param */
        for (uint32_t k = 0; k < *nvis; k++) {
            if (vis[k] == ptr_root) return false; /* conservative on cycles */
        }
        if (*nvis >= 16u) return false;
        vis[(*nvis)++] = ptr_root;
        const IrBlock *bb = ptr_root->block;
        if (!bb->preds.count) return false;
        bool saw_edge = false;
        for (uint32_t p = 0; p < bb->preds.count; p++) {
            const IrBlock *pred = bb->preds.items[p];
            if (!pred || !pred->last) return false;
            const IrInst *term = pred->last;
            for (uint32_t s = 0; s < term->at.succ_count; s++) {
                const IrSucc *edge = &term->at.succs[s];
                if (edge->block != bb) continue;
                if (edge->count > bb->params.count) return false;
                uint32_t first = bb->params.count - edge->count;
                if (ptr_root->index < first) return false; /* implicit terminator param */
                const IrValue *inc = term->operands[edge->first + (ptr_root->index - first)];
                if (!lp_ptr_is_non_stack_impl(f, lp_addr_root(inc), vis, nvis, depth + 1u))
                    return false;
                saw_edge = true;
            }
        }
        return saw_edge;
    }
    if (ptr_root->def->op == IR_REF_ELEMENT_ADDR_OP ||
        ptr_root->def->op == IR_PROJECT_BOX_OP ||
        ptr_root->def->op == IR_GLOBAL_ADDR_OP) {
        return true;
    }
    if (ptr_root->def->op == IR_POINTER_TO_ADDRESS_OP && ptr_root->def->operand_count == 1) {
        const IrValue *p = ptr_root->def->operands[0];
        for (int d = 0; d < 8 && p && p->def; d++) {
            if (p->def->op == IR_INDEX_RAW_POINTER_OP && p->def->operand_count >= 1) {
                p = p->def->operands[0];
                continue;
            }
            if (p->def->op == IR_ADDRESS_TO_POINTER_OP) return false;
            break;
        }
        return p && p->def && p->def->op == IR_BUILTIN_OP;
    }
    return false;
}

static bool lp_ptr_is_non_stack(const IrFunc *f, const IrValue *ptr_root) {
    const IrValue *vis[16];
    uint32_t nvis = 0;
    return lp_ptr_is_non_stack_impl(f, ptr_root, vis, &nvis, 0u);
}

static bool lp_val_is_ptr_or_ancestor(const IrValue *ptr, const IrValue *cand) {
    const IrValue *cur = ptr;
    for (int d = 0; d < 16 && cur; d++) {
        if (cur == cand) return true;
        if (!cur->def) break;
        switch (cur->def->op) {
        case IR_BEGIN_ACCESS_OP:
        case IR_STRUCT_ELEMENT_ADDR_OP:
        case IR_TUPLE_ELEMENT_ADDR_OP:
        case IR_ENUM_DATA_ADDR_OP:
        case IR_TAKE_ENUM_DATA_ADDR_OP:
        case IR_INIT_ENUM_DATA_ADDR_OP:
        case IR_INDEX_ADDR_OP:
        case IR_UNCHECKED_ADDR_CAST_OP:
            if (cur->def->operand_count >= 1) {
                cur = cur->def->operands[0];
                continue;
            }
            break;
        default:
            break;
        }
        break;
    }
    return false;
}

static bool lp_inst_safe_readonly(IrModule *m, IrFunc *f, const IrInst *i,
                                  const IrValue *ptr, const IrValue *ptr_root) {
    if (!i) return false;
    if (ir_may_call(i) || ir_may_suspend(i) || ir_may_yield(i)) return false;
    if (i->op == IR_END_ACCESS_OP && i->operand_count == 1) {
        return !lp_val_is_ptr_or_ancestor(ptr, i->operands[0]);
    }
    if (i->op == IR_DEALLOC_STACK_OP && i->operand_count == 1) {
        const IrValue *slot = i->operands[0];
        if (slot && slot->def && slot->def->op == IR_ALLOC_STACK_OP &&
            slot != ptr_root &&
            (lp_ptr_is_non_stack(f, ptr_root) ||
             (ptr_root && ptr_root->def && ptr_root->def->op == IR_ALLOC_STACK_OP))) {
            return true;
        }
        return false;
    }
    if (i->op == IR_STORE_OP && i->operand_count == 2) {
        const IrValue *dst_root = lp_addr_root(i->operands[1]);
        if (dst_root && dst_root->def && dst_root->def->op == IR_ALLOC_STACK_OP &&
            dst_root != ptr_root && lp_ptr_is_non_stack(f, ptr_root)) {
            return true;
        }
        return false;
    }
    switch (i->op) {
    case IR_INTEGER_LITERAL_OP:
    case IR_FLOAT_LITERAL_OP:
    case IR_STRING_LITERAL_OP:
    case IR_FUNCTION_REF_OP:
    case IR_METATYPE_OP:
    case IR_UNDEF_OP:
    case IR_STRUCT_OP:
    case IR_TUPLE_OP:
    case IR_ENUM_OP:
    case IR_STRUCT_EXTRACT_OP:
    case IR_TUPLE_EXTRACT_OP:
    case IR_DESTRUCTURE_STRUCT_OP:
    case IR_DESTRUCTURE_TUPLE_OP:
    case IR_UNCHECKED_ENUM_DATA_OP:
    case IR_SELECT_ENUM_OP:
    case IR_SELECT_ENUM_ADDR_OP:
    case IR_STRUCT_ELEMENT_ADDR_OP:
    case IR_TUPLE_ELEMENT_ADDR_OP:
    case IR_ENUM_DATA_ADDR_OP:
    case IR_REF_ELEMENT_ADDR_OP:
    case IR_INDEX_ADDR_OP:
    case IR_INDEX_RAW_POINTER_OP:
    case IR_ADDRESS_TO_POINTER_OP:
    case IR_POINTER_TO_ADDRESS_OP:
    case IR_UNCHECKED_BITCAST_OP:
    case IR_VALUE_CAST_OP:
    case IR_CONVERT_FUNCTION_OP:
    case IR_CONVERT_ESCAPE_OP:
    case IR_THIN_TO_THICK_OP:
    case IR_LOAD_OP:
    case IR_LOAD_BORROW_OP:
    case IR_END_ACCESS_OP:
    case IR_DEBUG_VALUE_OP:
    case IR_FIX_LIFETIME_OP:
    case IR_COND_FAIL_OP:
    case IR_ALLOC_STACK_OP:
    case IR_BR_OP:
    case IR_COND_BR_OP:
    case IR_SWITCH_VALUE_OP:
    case IR_SWITCH_ENUM_OP:
    case IR_SWITCH_ENUM_ADDR_OP:
        return true;
    case IR_BEGIN_ACCESS_OP:
        return (IrAccess)i->at.number == IR_ACCESS_READ;
    case IR_DESTROY_ADDR_OP:
        return i->operand_count == 1 && mem_is_trivial_ty(m, f, i->operands[0]->ty);
    case IR_BUILTIN_OP: {
        IrBuiltin id = ir_find_builtin(i->at.text);
        switch (id) {
        case IR_BI_ADD: case IR_BI_SUB: case IR_BI_MUL:
        case IR_BI_AND: case IR_BI_OR: case IR_BI_XOR:
        case IR_BI_SHL: case IR_BI_LSHR: case IR_BI_ASHR:
        case IR_BI_SADD_O: case IR_BI_UADD_O: case IR_BI_SSUB_O: case IR_BI_USUB_O:
        case IR_BI_SMUL_O: case IR_BI_UMUL_O:
        case IR_BI_CMP: case IR_BI_FCMP:
        case IR_BI_TRUNC: case IR_BI_TRUNC_OR:
        case IR_BI_ZEXT: case IR_BI_ZEXT_OR:
        case IR_BI_SEXT: case IR_BI_SEXT_OR:
        case IR_BI_BITCAST: case IR_BI_PTR_TO_INT: case IR_BI_INT_TO_PTR:
        case IR_BI_CTLZ: case IR_BI_CTTZ: case IR_BI_CTPOP: case IR_BI_BSWAP:
        case IR_BI_FADD: case IR_BI_FSUB: case IR_BI_FMUL: case IR_BI_FDIV: case IR_BI_FNEG:
        case IR_BI_FPEXT: case IR_BI_FPTRUNC: case IR_BI_SI_TO_FP: case IR_BI_UI_TO_FP:
        case IR_BI_FP_ABS: case IR_BI_FP_SQRT: case IR_BI_FP_COPYSIGN:
        case IR_BI_FP_MINNUM: case IR_BI_FP_MAXNUM: case IR_BI_ZERO:
            return true;
        default:
            return false;
        }
    }
    default:
        return false;
    }
}

static bool lp_check_readonly_paths(IrModule *m, IrFunc *f, Arena *arena,
                                    IrInst *load_inst, const IrInst *const *uses,
                                    uint32_t use_count, const IrDom *dom) {
    uint32_t bc = f->block_count ? f->block_count : 1;
    IrBlock *root_bb = load_inst->block;
    if (!root_bb) return false;
    const IrValue *ptr_root = lp_addr_root(load_inst->operands[0]);

    /* For each block touched, track the latest rewritten use in that block. */
    IrInst **last_use_in = ONE_NEW_N(arena, IrInst *, bc);
    bool *need_full = ONE_NEW_N(arena, bool, bc);
    bool *queued = ONE_NEW_N(arena, bool, bc);
    BlockVec work = {0};

    for (uint32_t k = 0; k < use_count; k++) {
        IrInst *ui = (IrInst *)uses[k];
        if (!ui || !ui->block || ui->block->id >= bc) return false;
        IrBlock *ub = ui->block;
        if (ub != root_bb && !ir_dominates(dom, root_bb, ub)) return false;
        /* Keep the rightmost use in ub. */
        if (!last_use_in[ub->id]) {
            last_use_in[ub->id] = ui;
        } else {
            bool ui_after = false;
            for (const IrInst *c = last_use_in[ub->id]->next; c; c = c->next) {
                if (c == ui) { ui_after = true; break; }
            }
            if (ui_after) last_use_in[ub->id] = ui;
        }
        if (ub != root_bb && !queued[ub->id]) {
            queued[ub->id] = true;
            *ONE_PUSH(arena, &work) = ub;
        }
    }

    uint32_t visited = 0;
    while (work.count) {
        IrBlock *bb = work.items[--work.count];
        if (++visited > 64u) return false;
        for (uint32_t p = 0; p < bb->preds.count; p++) {
            IrBlock *pb = bb->preds.items[p];
            if (!pb || pb->id >= bc) return false;
            if (pb == root_bb) {
                need_full[root_bb->id] = true;
                continue;
            }
            if (!ir_dominates(dom, root_bb, pb)) return false;
            need_full[pb->id] = true;
            if (!queued[pb->id]) {
                queued[pb->id] = true;
                *ONE_PUSH(arena, &work) = pb;
            }
        }
    }

    /* Check root_bb from load_inst->next onward (to end if need_full, else to last_use_in). */
    IrInst *root_stop = need_full[root_bb->id] ? NULL : last_use_in[root_bb->id];
    for (IrInst *c = load_inst->next; c; c = c->next) {
        if (c == root_stop) break;
        if (!lp_inst_safe_readonly(m, f, c, load_inst->operands[0], ptr_root)) return false;
    }

    /* Check every other queued block. */
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        if (bb == root_bb || bb->id >= bc || (!queued[bb->id] && !last_use_in[bb->id])) continue;
        IrInst *stop = need_full[bb->id] ? NULL : last_use_in[bb->id];
        for (IrInst *c = bb->first; c; c = c->next) {
            if (c == stop) break;
            if (!lp_inst_safe_readonly(m, f, c, load_inst->operands[0], ptr_root)) return false;
        }
    }
    return true;
}

static void lp_collect_uses(const IrFunc *f, Arena *arena, IrValue *v, InstVec *out) {
    out->count = 0;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            for (uint32_t n = 0; n < i->operand_count; n++) {
                if (i->operands[n] == v) {
                    *ONE_PUSH(arena, out) = i;
                    break;
                }
            }
        }
    }
}

static bool lp_try_rewrite_load(IrModule *m, IrFunc *f, Arena *arena, IrInst *load_inst,
                                const IrDom *dom, const bool *pinned, bool keep_scopes) {
    if (!load_inst || load_inst->op != IR_LOAD_OP || load_inst->operand_count != 1 ||
        load_inst->result_count != 1 || !(load_inst->at.flags & IR_F_TRIVIAL))
        return false;
    IrValue *ptr = load_inst->operands[0];
    IrValue *root_v = load_inst->results[0];
    if (!ptr->is_addr || ptr->own != IR_NONE || root_v->is_addr || root_v->own != IR_NONE)
        return false;
    if (keep_scopes && root_v->id < f->value_count && pinned[root_v->id]) return false;
    if (!mem_is_trivial_ty(m, f, root_v->ty)) return false;
    uint32_t root_sz = 0;
    if (!lp_ty_size_fixed(m, f, root_v->ty, &root_sz) || root_sz <= 8u) return false;
    if (root_v->uses == 0) return false;

    IrBlock *entry = f->blocks.items[0];
    ONE_VEC(LpNode) nodes = {0};
    ONE_VEC(LpUse) uses = {0};
    InstVec scratch = {0};
    InstVec check_insts = {0};
    uint32_t agg_wins = 0;

    *ONE_PUSH(arena, &nodes) = (LpNode){
        .old_val = root_v,
        .parent = -1,
        .kind = LP_ROOT,
        .emitted = ptr,
        .is_leaf = false,
    };

    /* BFS over all projections derived from root_v. */
    for (uint32_t ni = 0; ni < nodes.count; ni++) {
        if (nodes.count > 64u || uses.count > 128u) return false;
        LpNode cur = nodes.items[ni];
        if (cur.is_leaf) continue;

        lp_collect_uses(f, arena, cur.old_val, &scratch);
        for (uint32_t u = 0; u < scratch.count; u++) {
            IrInst *ui = scratch.items[u];
            if (ui->op == IR_STRUCT_EXTRACT_OP && ui->operand_count == 1 &&
                ui->result_count == 1 && ui->at.decl &&
                !ui->results[0]->is_addr && ui->results[0]->own == IR_NONE &&
                mem_is_trivial_ty(m, f, ui->results[0]->ty)) {
                if (keep_scopes && ui->results[0]->id < f->value_count &&
                    pinned[ui->results[0]->id]) return false;
                uint32_t fsz = 0;
                if (!lp_ty_size_fixed(m, f, ui->results[0]->ty, &fsz)) return false;
                int32_t child = (int32_t)nodes.count;
                *ONE_PUSH(arena, &nodes) = (LpNode){
                    .old_val = ui->results[0],
                    .parent = (int32_t)ni,
                    .kind = LP_STRUCT_ELEM,
                    .decl = ui->at.decl,
                    .src_inst = ui,
                    .is_leaf = (fsz <= 8u),
                };
                *ONE_PUSH(arena, &check_insts) = ui;
                agg_wins++;
                (void)child;
                continue;
            }
            if (ui->op == IR_TUPLE_EXTRACT_OP && ui->operand_count == 1 &&
                ui->result_count == 1 &&
                !ui->results[0]->is_addr && ui->results[0]->own == IR_NONE &&
                mem_is_trivial_ty(m, f, ui->results[0]->ty)) {
                if (keep_scopes && ui->results[0]->id < f->value_count &&
                    pinned[ui->results[0]->id]) return false;
                uint32_t fsz = 0;
                if (!lp_ty_size_fixed(m, f, ui->results[0]->ty, &fsz)) return false;
                *ONE_PUSH(arena, &nodes) = (LpNode){
                    .old_val = ui->results[0],
                    .parent = (int32_t)ni,
                    .kind = LP_TUPLE_ELEM,
                    .index = ui->at.index,
                    .src_inst = ui,
                    .is_leaf = (fsz <= 8u),
                };
                *ONE_PUSH(arena, &check_insts) = ui;
                agg_wins++;
                continue;
            }
            if (ui->op == IR_UNCHECKED_ENUM_DATA_OP && ui->operand_count == 1 &&
                ui->result_count == 1 && ui->at.decl &&
                !ui->results[0]->is_addr && ui->results[0]->own == IR_NONE &&
                mem_is_trivial_ty(m, f, ui->results[0]->ty)) {
                if (keep_scopes && ui->results[0]->id < f->value_count &&
                    pinned[ui->results[0]->id]) return false;
                if (!lp_enum_inplace_ok(m, f, cur.old_val->ty, ui->at.decl)) return false;
                uint32_t psz = 0;
                if (!lp_ty_size_fixed(m, f, ui->results[0]->ty, &psz)) return false;
                *ONE_PUSH(arena, &nodes) = (LpNode){
                    .old_val = ui->results[0],
                    .parent = (int32_t)ni,
                    .kind = LP_ENUM_DATA,
                    .decl = ui->at.decl,
                    .src_inst = ui,
                    .is_leaf = (psz <= 8u),
                };
                *ONE_PUSH(arena, &check_insts) = ui;
                agg_wins++;
                continue;
            }
            if (ui->op == IR_SELECT_ENUM_OP && ui->operand_count >= 2 &&
                ui->result_count == 1 && ui->operands[0] == cur.old_val) {
                for (uint32_t n = 1; n < ui->operand_count; n++) {
                    if (ui->operands[n] == cur.old_val) return false;
                }
                *ONE_PUSH(arena, &uses) = (LpUse){
                    .inst = ui, .node_idx = (int32_t)ni, .kind = LP_USE_SELECT_ENUM,
                };
                *ONE_PUSH(arena, &check_insts) = ui;
                agg_wins++;
                continue;
            }
            if (ui->op == IR_SWITCH_ENUM_OP && ui->operand_count == 1 &&
                ui->operands[0] == cur.old_val && ui->at.case_count == ui->at.succ_count) {
                for (uint32_t k = 0; k < ui->at.succ_count; k++) {
                    IrBlock *dst = ui->at.succs[k].block;
                    const IrCase *c = &ui->at.cases[k];
                    if (!dst) return false;
                    uint32_t ec = ui->at.succs[k].count;
                    if (dst->params.count == ec) continue;
                    if (c->is_default) return false;
                    if (dst == entry || dst->preds.count != 1 || ec != 0 ||
                        dst->params.count != 1 || !c->decl) return false;
                    for (uint32_t j = 0; j < k; j++) {
                        if (ui->at.succs[j].block == dst) return false;
                    }
                    IrValue *pv = dst->params.items[0];
                    if (pv->is_addr || pv->own != IR_NONE) return false;
                    if (keep_scopes && pv->id < f->value_count && pinned[pv->id]) return false;
                    if (!mem_is_trivial_ty(m, f, pv->ty)) return false;
                    if (!lp_enum_inplace_ok(m, f, cur.old_val->ty, c->decl)) return false;
                    uint32_t psz = 0;
                    if (!lp_ty_size_fixed(m, f, pv->ty, &psz)) return false;
                    if (!dst->first) return false;
                    *ONE_PUSH(arena, &nodes) = (LpNode){
                        .old_val = pv,
                        .parent = (int32_t)ni,
                        .kind = LP_ENUM_DATA,
                        .decl = c->decl,
                        .in_block = dst,
                        .param_idx = 0,
                        .is_leaf = (psz <= 8u),
                    };
                }
                *ONE_PUSH(arena, &uses) = (LpUse){
                    .inst = ui, .node_idx = (int32_t)ni, .kind = LP_USE_SWITCH_ENUM,
                };
                *ONE_PUSH(arena, &check_insts) = ui;
                agg_wins++;
                continue;
            }
            if (ui->op == IR_BR_OP && ui->at.succ_count == 1 &&
                ui->at.succs[0].block && ui->at.succs[0].block != entry &&
                ui->at.succs[0].block->preds.count == 1 &&
                ui->at.succs[0].block->params.count == ui->operand_count) {
                IrBlock *dst = ui->at.succs[0].block;
                uint32_t hits = 0;
                for (uint32_t n = 0; n < ui->operand_count; n++) {
                    if (ui->operands[n] != cur.old_val) continue;
                    IrValue *pv = dst->params.items[n];
                    if (pv->is_addr || pv->own != IR_NONE) return false;
                    if (keep_scopes && pv->id < f->value_count && pinned[pv->id]) return false;
                    *ONE_PUSH(arena, &nodes) = (LpNode){
                        .old_val = pv,
                        .parent = (int32_t)ni,
                        .kind = LP_ALIAS,
                        .in_block = dst,
                        .param_idx = n,
                        .is_leaf = false,
                    };
                    *ONE_PUSH(arena, &uses) = (LpUse){
                        .inst = ui, .node_idx = (int32_t)ni,
                        .kind = LP_USE_BR_PARAM, .op_idx = n,
                    };
                    hits++;
                }
                if (hits > 0) {
                    *ONE_PUSH(arena, &check_insts) = ui;
                    continue;
                }
            }
            /* Any other use of the root itself means we'd have to reload the whole
             * aggregate anyway — skip unless it's a sub-field/sub-enum! */
            if (ni == 0) return false;
            /* Non-projecting use of a derived sub-aggregate: emit a leaf load. */
            if (!mem_is_trivial_ty(m, f, cur.old_val->ty)) return false;
            for (uint32_t n = 0; n < ui->operand_count; n++) {
                if (ui->operands[n] == cur.old_val) {
                    *ONE_PUSH(arena, &uses) = (LpUse){
                        .inst = ui, .node_idx = (int32_t)ni,
                        .kind = LP_USE_LEAF_LOAD, .op_idx = n,
                    };
                    *ONE_PUSH(arena, &check_insts) = ui;
                }
            }
        }
    }

    if (!agg_wins || !check_insts.count) return false;
    /* Field projections can read their leaves at the original load. This
     * keeps them inside the same access even when a write or an end_access
     * precedes the first extract. Enum payloads still need their case edge. */
    bool at_load = !uses.count;
    for (uint32_t ni = 1; ni < nodes.count && at_load; ++ni) {
        LpNodeKind kind = nodes.items[ni].kind;
        at_load = kind == LP_STRUCT_ELEM || kind == LP_TUPLE_ELEM;
    }
    if (!at_load && !dom) return false;
    if (!at_load && !lp_check_readonly_paths(m, f, arena, load_inst,
                                 (const IrInst *const *)check_insts.items,
                                 check_insts.count, dom))
        return false;

    /* Commit: emit address projections in topological order (parents precede children). */
    MemReplList rl = {0};
    InstVec dead = {0};

    for (uint32_t ni = 1; ni < nodes.count; ni++) {
        LpNode *nd = &nodes.items[ni];
        IrValue *base_addr = nodes.items[nd->parent].emitted;
        IrInst *ins_before = at_load ? load_inst : nd->in_block ? nd->in_block->first : nd->src_inst;
        if (!base_addr || !ins_before) return false;
        if (nd->kind == LP_ALIAS) {
            nd->emitted = base_addr;
            continue;
        }
        IrInst *addr_inst = NULL;
        if (nd->kind == LP_STRUCT_ELEM) {
            addr_inst = ir_insert_before(ins_before, IR_STRUCT_ELEMENT_ADDR_OP, &base_addr, 1,
                                         &(IrAttrs){.decl = nd->decl}, NULL, 0);
        } else if (nd->kind == LP_TUPLE_ELEM) {
            addr_inst = ir_insert_before(ins_before, IR_TUPLE_ELEMENT_ADDR_OP, &base_addr, 1,
                                         &(IrAttrs){.index = nd->index}, NULL, 0);
        } else if (nd->kind == LP_ENUM_DATA) {
            addr_inst = ir_insert_before(ins_before, IR_ENUM_DATA_ADDR_OP, &base_addr, 1,
                                         &(IrAttrs){.decl = nd->decl}, NULL, 0);
        }
        if (!addr_inst || addr_inst->result_count != 1) return false;
        nd->emitted = addr_inst->results[0];

        if (nd->is_leaf) {
            IrInst *ld = ir_insert_before(ins_before, IR_LOAD_OP, &nd->emitted, 1,
                                          &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
            if (!ld || ld->result_count != 1) return false;
            mem_repl_add(arena, &rl, nd->old_val, ld->results[0]);
        }
        if (nd->src_inst) *ONE_PUSH(arena, &dead) = nd->src_inst;
    }

    /* Emit leaf loads for non-projecting uses of non-leaf sub-aggregates. */
    for (uint32_t k = 0; k < uses.count; k++) {
        LpUse *u = &uses.items[k];
        if (u->kind != LP_USE_LEAF_LOAD) continue;
        IrValue *addr = nodes.items[u->node_idx].emitted;
        IrInst *ld = ir_insert_before(u->inst, IR_LOAD_OP, &addr, 1,
                                      &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
        if (!ld || ld->result_count != 1) continue;
        IrValue *old_op = u->inst->operands[u->op_idx];
        if (old_op->uses) old_op->uses--;
        u->inst->operands[u->op_idx] = ld->results[0];
        ld->results[0]->uses++;
    }

    /* Rewrite select_enum -> select_enum_addr. */
    for (uint32_t k = 0; k < uses.count; k++) {
        LpUse *u = &uses.items[k];
        if (u->kind != LP_USE_SELECT_ENUM) continue;
        IrInst *si = u->inst;
        IrValue *addr = nodes.items[u->node_idx].emitted;
        IrValue **ops = ONE_NEW_N(arena, IrValue *, si->operand_count);
        ops[0] = addr;
        for (uint32_t n = 1; n < si->operand_count; n++) ops[n] = si->operands[n];
        IrAttrs at = si->at;
        IrInst *nsel = ir_insert_before(si, IR_SELECT_ENUM_ADDR_OP, ops, si->operand_count,
                                        &at, NULL, 0);
        if (nsel && nsel->result_count == 1) {
            mem_repl_add(arena, &rl, si->results[0], nsel->results[0]);
            *ONE_PUSH(arena, &dead) = si;
        }
    }

    /* Rewrite switch_enum -> switch_enum_addr (strip stripped payload params). */
    for (uint32_t k = 0; k < uses.count; k++) {
        LpUse *u = &uses.items[k];
        if (u->kind != LP_USE_SWITCH_ENUM) continue;
        IrInst *sw = u->inst;
        IrValue *addr = nodes.items[u->node_idx].emitted;
        for (uint32_t s = 0; s < sw->at.succ_count; s++) {
            IrBlock *dst = sw->at.succs[s].block;
            const IrCase *c = &sw->at.cases[s];
            if (!dst || c->is_default || sw->at.succs[s].count != 0 || dst->params.count != 1)
                continue;
            /* Check if dst->params[0] is one of our nodes. */
            IrValue *pv = dst->params.items[0];
            bool ours = false;
            for (uint32_t ni = 1; ni < nodes.count; ni++) {
                if (nodes.items[ni].in_block == dst && nodes.items[ni].old_val == pv) {
                    ours = true;
                    break;
                }
            }
            if (ours) dst->params.count = 0;
        }
        IrValue *old_scr = sw->operands[0];
        if (old_scr->uses) old_scr->uses--;
        sw->operands[0] = addr;
        addr->uses++;
        sw->op = IR_SWITCH_ENUM_ADDR_OP;
    }

    /* Strip forwarded params from single-pred br targets cleanly (descending index). */
    for (uint32_t k = 0; k < uses.count; k++) {
        LpUse *u = &uses.items[k];
        if (u->kind != LP_USE_BR_PARAM) continue;
        IrInst *br = u->inst;
        IrBlock *dst = br->at.succs[0].block;
        /* Check if already stripped by an earlier LP_USE_BR_PARAM on the same br. */
        if (dst->params.count != br->operand_count) continue;
        for (int32_t pidx = (int32_t)dst->params.count - 1; pidx >= 0; pidx--) {
            IrValue *pv = dst->params.items[pidx];
            bool is_alias = false;
            for (uint32_t ni = 1; ni < nodes.count; ni++) {
                if (nodes.items[ni].kind == LP_ALIAS &&
                    nodes.items[ni].in_block == dst &&
                    nodes.items[ni].old_val == pv) {
                    is_alias = true;
                    break;
                }
            }
            if (!is_alias) continue;
            IrValue *old_arg = br->operands[pidx];
            if (old_arg->uses) old_arg->uses--;
            for (uint32_t j = (uint32_t)pidx; j + 1u < br->operand_count; j++) {
                br->operands[j] = br->operands[j + 1u];
            }
            br->operand_count--;
            br->at.succs[0].count = br->operand_count;
            for (uint32_t j = (uint32_t)pidx; j + 1u < dst->params.count; j++) {
                dst->params.items[j] = dst->params.items[j + 1u];
                dst->params.items[j]->index = j;
            }
            dst->params.count--;
        }
    }

    (void)mem_repl_apply(f, arena, &rl);
    *ONE_PUSH(arena, &dead) = load_inst;
    (void)mem_remove_dead_list(&dead);
    return true;
}

/* Rewrite a multi-word trivial value parameter (entry param or merge-block param)
 * to a single private non-escaping alloc_stack slot so every switch_enum /
 * struct_extract / tuple_extract / unchecked_enum_data reads in place instead
 * of copying the whole aggregate on every unwrap step. */
static bool lp_check_region_lifo(const IrFunc *f, Arena *arena,
                                 IrBlock *start_bb, IrInst *after_start,
                                 const bool *in_region, bool entry_mode,
                                 InstVec *dealloc_sites) {
    uint32_t bc = f->block_count ? f->block_count : 1;
    int32_t *in_depth = ONE_NEW_N(arena, int32_t, bc);
    bool *seen = ONE_NEW_N(arena, bool, bc);
    for (uint32_t i = 0; i < bc; i++) in_depth[i] = -1;
    BlockVec work = {0};
    in_depth[start_bb->id] = 0;
    seen[start_bb->id] = true;
    *ONE_PUSH(arena, &work) = start_bb;

    while (work.count) {
        IrBlock *bb = work.items[--work.count];
        int32_t d = in_depth[bb->id];
        IrInst *it = (bb == start_bb) ? after_start : bb->first;
        for (; it; it = it->next) {
            if (it->op == IR_TRY_APPLY_OP || ir_may_suspend(it) || ir_may_yield(it) ||
                it->op == IR_THROW_OP || it->op == IR_UNWIND_OP) {
                return false;
            }
            if (it->op == IR_ALLOC_STACK_OP || it->op == IR_ALLOC_PACK_OP ||
                (it->op == IR_PARTIAL_APPLY_OP && (it->at.flags & IR_F_ON_STACK))) {
                d++;
            } else if (it->op == IR_DEALLOC_STACK_OP || it->op == IR_DEALLOC_PACK_OP) {
                if (d == 0) return false;
                d--;
            }
            if (it->op == IR_RETURN_OP) {
                if (d != 0) return false;
                *ONE_PUSH(arena, dealloc_sites) = it;
            }
        }
        IrInst *term = bb->last;
        if (!term || term->op == IR_RETURN_OP || term->op == IR_UNREACHABLE_OP) continue;
        for (uint32_t s = 0; s < term->at.succ_count; s++) {
            IrBlock *dst = term->at.succs[s].block;
            if (!dst || dst->id >= bc) return false;
            if (entry_mode || in_region[dst->id]) {
                if (dst == start_bb) return false;
                if (!seen[dst->id]) {
                    seen[dst->id] = true;
                    in_depth[dst->id] = d;
                    *ONE_PUSH(arena, &work) = dst;
                } else if (in_depth[dst->id] != d) {
                    return false;
                }
            } else {
                /* Leaving the region: require depth 0 and single-target br. */
                if (d != 0 || term->op != IR_BR_OP || term->at.succ_count != 1) return false;
                *ONE_PUSH(arena, dealloc_sites) = term;
            }
        }
    }
    return dealloc_sites->count > 0;
}

/* Zero-copy address forwarding across a merge block parameter whose incoming
 * edges are all `load [trivial] %ptr_k` of a multi-word aggregate (`size > 8`),
 * optionally sinking a leading `dealloc_stack` of a temp slot used on the slow
 * edge to the clean exit(s) of the dominated read-only region.
 * Never inserts any `alloc_stack` or `store` — strictly eliminates copies. */
static bool lp_try_rewrite_merge_load_param(IrModule *m, IrFunc *f, Arena *arena,
                                            IrBlock *bb, uint32_t pidx,
                                            const IrDom *dom, const bool *pinned,
                                            bool keep_scopes) {
    IrBlock *entry = f->blocks.items[0];
    if (!bb || bb == entry || pidx >= bb->params.count || !bb->first) return false;
    if (!bb->preds.count || bb->preds.count > 4) return false;
    IrValue *root_v = bb->params.items[pidx];
    if (!root_v || root_v->is_addr || root_v->own != IR_NONE || root_v->uses == 0)
        return false;
    if (keep_scopes && root_v->id < f->value_count && pinned[root_v->id]) return false;
    if (!mem_is_trivial_ty(m, f, root_v->ty)) return false;
    uint32_t root_sz = 0;
    if (!lp_ty_size_fixed(m, f, root_v->ty, &root_sz) || root_sz <= 8u) return false;
    if (f->sig->coro != IR_CORO_NONE || mem_func_has_try_apply(f)) return false;

    /* Every incoming edge to bb must pass a trivial load of a matching address. */
    typedef struct EdgeLoad {
        IrInst *term;
        uint32_t succ_idx;
        IrInst *load;
        IrValue *addr;
    } EdgeLoad;
    ONE_VEC(EdgeLoad) eloads = {0};
    ONE_VEC(IrValue *) in_roots = {0};

    for (uint32_t p = 0; p < bb->preds.count; p++) {
        IrBlock *pb = bb->preds.items[p];
        if (!pb || pb == bb || !pb->last) return false;
        IrInst *pt = pb->last;
        if (pt->op != IR_BR_OP || pt->at.succ_count != 1 ||
            pt->at.succs[0].block != bb || pt->operand_count != bb->params.count) {
            return false;
        }
        IrValue *arg = pt->operands[pidx];
        if (!arg || arg->is_addr || arg->own != IR_NONE || !arg->def ||
            arg->def->op != IR_LOAD_OP || arg->def->operand_count != 1 ||
            arg->def->result_count != 1 || !(arg->def->at.flags & IR_F_TRIVIAL) ||
            arg->def->block != pb) {
            return false;
        }
        if (arg->uses != 1) return false;
        IrValue *ptr = arg->def->operands[0];
        if (!ptr || !ptr->is_addr || ptr->own != IR_NONE || ptr->ty != root_v->ty)
            return false;
        /* Ensure no instruction between the load and the br can clobber ptr. */
        const IrValue *pr = lp_addr_root(ptr);
        for (IrInst *c = arg->def->next; c && c != pt; c = c->next) {
            if (!lp_inst_safe_readonly(m, f, c, ptr, pr)) return false;
        }
        *ONE_PUSH(arena, &eloads) = (EdgeLoad){
            .term = pt, .succ_idx = 0, .load = arg->def, .addr = ptr,
        };
        *ONE_PUSH(arena, &in_roots) = (IrValue *)pr;
    }
    if (!eloads.count) return false;

    /* Check if bb begins with a dealloc_stack of one of the incoming edge slots. */
    IrInst *sunk_dealloc = NULL;
    IrValue *sunk_slot = NULL;
    IrInst *ins_at = bb->first;
    if (ins_at->op == IR_DEALLOC_STACK_OP && ins_at->operand_count == 1 &&
        ins_at->operands[0]->def && ins_at->operands[0]->def->op == IR_ALLOC_STACK_OP) {
        bool matches_edge = false;
        for (uint32_t k = 0; k < in_roots.count; k++) {
            if (in_roots.items[k] == ins_at->operands[0]) {
                matches_edge = true;
                break;
            }
        }
        if (matches_edge) {
            sunk_dealloc = ins_at;
            sunk_slot = ins_at->operands[0];
            ins_at = ins_at->next;
        }
    }
    if (!ins_at) return false;

    /* Plan projections rooted at root_v (same planner as lp_try_rewrite_load). */
    ONE_VEC(LpNode) nodes = {0};
    ONE_VEC(LpUse) uses = {0};
    InstVec scratch = {0};
    InstVec check_insts = {0};
    uint32_t agg_wins = 0;

    *ONE_PUSH(arena, &nodes) = (LpNode){
        .old_val = root_v,
        .parent = -1,
        .kind = LP_ROOT,
        .emitted = NULL,
        .is_leaf = false,
    };

    for (uint32_t ni = 0; ni < nodes.count; ni++) {
        if (nodes.count > 64u || uses.count > 128u) return false;
        LpNode cur = nodes.items[ni];
        if (cur.is_leaf) continue;

        lp_collect_uses(f, arena, cur.old_val, &scratch);
        for (uint32_t u = 0; u < scratch.count; u++) {
            IrInst *ui = scratch.items[u];
            if (ui->op == IR_STRUCT_EXTRACT_OP && ui->operand_count == 1 &&
                ui->result_count == 1 && ui->at.decl &&
                !ui->results[0]->is_addr && ui->results[0]->own == IR_NONE &&
                mem_is_trivial_ty(m, f, ui->results[0]->ty)) {
                if (keep_scopes && ui->results[0]->id < f->value_count &&
                    pinned[ui->results[0]->id]) return false;
                uint32_t fsz = 0;
                if (!lp_ty_size_fixed(m, f, ui->results[0]->ty, &fsz)) return false;
                *ONE_PUSH(arena, &nodes) = (LpNode){
                    .old_val = ui->results[0],
                    .parent = (int32_t)ni,
                    .kind = LP_STRUCT_ELEM,
                    .decl = ui->at.decl,
                    .src_inst = ui,
                    .is_leaf = (fsz <= 8u),
                };
                *ONE_PUSH(arena, &check_insts) = ui;
                agg_wins++;
                continue;
            }
            if (ui->op == IR_TUPLE_EXTRACT_OP && ui->operand_count == 1 &&
                ui->result_count == 1 &&
                !ui->results[0]->is_addr && ui->results[0]->own == IR_NONE &&
                mem_is_trivial_ty(m, f, ui->results[0]->ty)) {
                if (keep_scopes && ui->results[0]->id < f->value_count &&
                    pinned[ui->results[0]->id]) return false;
                uint32_t fsz = 0;
                if (!lp_ty_size_fixed(m, f, ui->results[0]->ty, &fsz)) return false;
                *ONE_PUSH(arena, &nodes) = (LpNode){
                    .old_val = ui->results[0],
                    .parent = (int32_t)ni,
                    .kind = LP_TUPLE_ELEM,
                    .index = ui->at.index,
                    .src_inst = ui,
                    .is_leaf = (fsz <= 8u),
                };
                *ONE_PUSH(arena, &check_insts) = ui;
                agg_wins++;
                continue;
            }
            if (ui->op == IR_UNCHECKED_ENUM_DATA_OP && ui->operand_count == 1 &&
                ui->result_count == 1 && ui->at.decl &&
                !ui->results[0]->is_addr && ui->results[0]->own == IR_NONE &&
                mem_is_trivial_ty(m, f, ui->results[0]->ty)) {
                if (keep_scopes && ui->results[0]->id < f->value_count &&
                    pinned[ui->results[0]->id]) return false;
                if (!lp_enum_inplace_ok(m, f, cur.old_val->ty, ui->at.decl)) return false;
                uint32_t psz = 0;
                if (!lp_ty_size_fixed(m, f, ui->results[0]->ty, &psz)) return false;
                *ONE_PUSH(arena, &nodes) = (LpNode){
                    .old_val = ui->results[0],
                    .parent = (int32_t)ni,
                    .kind = LP_ENUM_DATA,
                    .decl = ui->at.decl,
                    .src_inst = ui,
                    .is_leaf = (psz <= 8u),
                };
                *ONE_PUSH(arena, &check_insts) = ui;
                agg_wins++;
                continue;
            }
            if (ui->op == IR_SELECT_ENUM_OP && ui->operand_count >= 2 &&
                ui->result_count == 1 && ui->operands[0] == cur.old_val) {
                for (uint32_t n = 1; n < ui->operand_count; n++) {
                    if (ui->operands[n] == cur.old_val) return false;
                }
                *ONE_PUSH(arena, &uses) = (LpUse){
                    .inst = ui, .node_idx = (int32_t)ni, .kind = LP_USE_SELECT_ENUM,
                };
                *ONE_PUSH(arena, &check_insts) = ui;
                agg_wins++;
                continue;
            }
            if (ui->op == IR_SWITCH_ENUM_OP && ui->operand_count == 1 &&
                ui->operands[0] == cur.old_val && ui->at.case_count == ui->at.succ_count) {
                for (uint32_t k = 0; k < ui->at.succ_count; k++) {
                    IrBlock *dst = ui->at.succs[k].block;
                    const IrCase *c = &ui->at.cases[k];
                    if (!dst) return false;
                    uint32_t ec = ui->at.succs[k].count;
                    if (dst->params.count == ec) continue;
                    if (c->is_default) return false;
                    if (dst == entry || dst->preds.count != 1 || ec != 0 ||
                        dst->params.count != 1 || !c->decl) return false;
                    for (uint32_t j = 0; j < k; j++) {
                        if (ui->at.succs[j].block == dst) return false;
                    }
                    IrValue *pv = dst->params.items[0];
                    if (pv->is_addr || pv->own != IR_NONE) return false;
                    if (keep_scopes && pv->id < f->value_count && pinned[pv->id]) return false;
                    if (!mem_is_trivial_ty(m, f, pv->ty)) return false;
                    if (!lp_enum_inplace_ok(m, f, cur.old_val->ty, c->decl)) return false;
                    uint32_t psz = 0;
                    if (!lp_ty_size_fixed(m, f, pv->ty, &psz)) return false;
                    if (!dst->first) return false;
                    *ONE_PUSH(arena, &nodes) = (LpNode){
                        .old_val = pv,
                        .parent = (int32_t)ni,
                        .kind = LP_ENUM_DATA,
                        .decl = c->decl,
                        .in_block = dst,
                        .param_idx = 0,
                        .is_leaf = (psz <= 8u),
                    };
                }
                *ONE_PUSH(arena, &uses) = (LpUse){
                    .inst = ui, .node_idx = (int32_t)ni, .kind = LP_USE_SWITCH_ENUM,
                };
                *ONE_PUSH(arena, &check_insts) = ui;
                agg_wins++;
                continue;
            }
            if (ni == 0) return false;
            if (!mem_is_trivial_ty(m, f, cur.old_val->ty)) return false;
            for (uint32_t n = 0; n < ui->operand_count; n++) {
                if (ui->operands[n] == cur.old_val) {
                    *ONE_PUSH(arena, &uses) = (LpUse){
                        .inst = ui, .node_idx = (int32_t)ni,
                        .kind = LP_USE_LEAF_LOAD, .op_idx = n,
                    };
                    *ONE_PUSH(arena, &check_insts) = ui;
                }
            }
        }
    }

    if (!agg_wins || !check_insts.count) return false;

    /* Find the dominated read-only region containing all uses (and verify LIFO if sinking). */
    uint32_t bc = f->block_count ? f->block_count : 1;
    bool *in_region = ONE_NEW_N(arena, bool, bc);
    BlockVec work = {0};
    in_region[bb->id] = true;
    uint32_t reg_count = 1;
    for (uint32_t k = 0; k < check_insts.count; k++) {
        IrBlock *ub = check_insts.items[k]->block;
        if (!ub || ub->id >= bc) return false;
        if (ub != bb && !ir_dominates(dom, bb, ub)) return false;
        if (ub != bb && !in_region[ub->id]) {
            in_region[ub->id] = true;
            reg_count++;
            *ONE_PUSH(arena, &work) = ub;
        }
    }
    while (work.count) {
        IrBlock *cb = work.items[--work.count];
        for (uint32_t p = 0; p < cb->preds.count; p++) {
            IrBlock *pb = cb->preds.items[p];
            if (!pb || pb->id >= bc) return false;
            if (pb == bb) continue;
            if (!ir_dominates(dom, bb, pb)) return false;
            if (!in_region[pb->id]) {
                in_region[pb->id] = true;
                if (++reg_count > 32u) return false;
                *ONE_PUSH(arena, &work) = pb;
            }
        }
    }
    /* Forward-close across any split where a block branches both in and out. */
    for (int fc = 0; fc < 16; fc++) {
        bool added = false;
        for (uint32_t b = 0; b < f->blocks.count; b++) {
            IrBlock *cb = f->blocks.items[b];
            if (cb->id >= bc || !in_region[cb->id]) continue;
            IrInst *t = cb->last;
            if (!t) return false;
            bool any_in = false, any_out = false;
            for (uint32_t s = 0; s < t->at.succ_count; s++) {
                IrBlock *d = t->at.succs[s].block;
                if (d && d->id < bc && in_region[d->id]) any_in = true;
                else any_out = true;
            }
            if (!any_in || !any_out) continue;
            for (uint32_t s = 0; s < t->at.succ_count; s++) {
                IrBlock *d = t->at.succs[s].block;
                if (!d || d->id >= bc || in_region[d->id]) continue;
                if (d == bb || !ir_dominates(dom, bb, d)) return false;
                bool all_preds_in = (d->preds.count > 0);
                for (uint32_t p = 0; p < d->preds.count; p++) {
                    IrBlock *dp = d->preds.items[p];
                    if (!dp || dp->id >= bc || !in_region[dp->id]) {
                        all_preds_in = false;
                        break;
                    }
                }
                if (!all_preds_in) return false;
                in_region[d->id] = true;
                if (++reg_count > 32u) return false;
                added = true;
            }
        }
        if (!added) break;
    }

    /* Check read-only safety against every incoming edge root throughout the region. */
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *cb = f->blocks.items[b];
        if (cb->id >= bc || !in_region[cb->id]) continue;
        for (IrInst *c = (cb == bb ? ins_at : cb->first); c; c = c->next) {
            for (uint32_t k = 0; k < in_roots.count; k++) {
                if (!lp_inst_safe_readonly(m, f, c, eloads.items[k].addr, in_roots.items[k])) return false;
            }
        }
    }

    InstVec dealloc_sites = {0};
    if (sunk_dealloc) {
        if (!lp_check_region_lifo(f, arena, bb, ins_at, in_region, false, &dealloc_sites))
            return false;
    }

    /* Commit: merge incoming addresses via a single Builtin.RawPointer param
     * (so distinct base origins satisfy the verifier's single-owner address rule)
     * and reconstruct the typed address at bb's start. Zero bytes copied! */
    const Ty *raw_ptr_ty = ty_builtin(m->cx, "RawPointer");
    if (!raw_ptr_ty) return false;
    IrValue *raw_param = ONE_NEW(m->cx->arena, IrValue);
    *raw_param = (IrValue){
        .ty = raw_ptr_ty,
        .is_addr = false,
        .own = IR_NONE,
        .block = bb,
        .index = pidx,
        .id = f->value_count++,
    };
    bb->params.items[pidx] = raw_param;

    IrInst *p2a = ir_insert_before(ins_at, IR_POINTER_TO_ADDRESS_OP, &raw_param, 1,
                                   &(IrAttrs){.ty = root_v->ty}, NULL, 0);
    if (!p2a || p2a->result_count != 1) return false;
    IrValue *addr_param = p2a->results[0];
    nodes.items[0].emitted = addr_param;

    for (uint32_t k = 0; k < eloads.count; k++) {
        EdgeLoad *el = &eloads.items[k];
        IrInst *a2p = ir_insert_before(el->term, IR_ADDRESS_TO_POINTER_OP, &el->addr, 1,
                                       NULL, NULL, 0);
        if (!a2p || a2p->result_count != 1) return false;
        IrValue *old_arg = el->term->operands[pidx];
        if (old_arg->uses) old_arg->uses--;
        el->term->operands[pidx] = a2p->results[0];
        a2p->results[0]->uses++;
        if (el->load->results[0]->uses == 0) ir_remove(el->load);
    }

    if (sunk_dealloc) {
        for (uint32_t k = 0; k < dealloc_sites.count; k++) {
            (void)ir_insert_before(dealloc_sites.items[k], IR_DEALLOC_STACK_OP, &sunk_slot, 1,
                                   NULL, NULL, 0);
        }
        ir_remove(sunk_dealloc);
    }

    MemReplList rl = {0};
    InstVec dead = {0};

    for (uint32_t ni = 1; ni < nodes.count; ni++) {
        LpNode *nd = &nodes.items[ni];
        IrValue *base_addr = nodes.items[nd->parent].emitted;
        IrInst *ins_before = nd->in_block ? nd->in_block->first : nd->src_inst;
        if (!base_addr || !ins_before) return false;
        IrInst *addr_inst = NULL;
        if (nd->kind == LP_STRUCT_ELEM) {
            addr_inst = ir_insert_before(ins_before, IR_STRUCT_ELEMENT_ADDR_OP, &base_addr, 1,
                                         &(IrAttrs){.decl = nd->decl}, NULL, 0);
        } else if (nd->kind == LP_TUPLE_ELEM) {
            addr_inst = ir_insert_before(ins_before, IR_TUPLE_ELEMENT_ADDR_OP, &base_addr, 1,
                                         &(IrAttrs){.index = nd->index}, NULL, 0);
        } else if (nd->kind == LP_ENUM_DATA) {
            addr_inst = ir_insert_before(ins_before, IR_ENUM_DATA_ADDR_OP, &base_addr, 1,
                                         &(IrAttrs){.decl = nd->decl}, NULL, 0);
        }
        if (!addr_inst || addr_inst->result_count != 1) return false;
        nd->emitted = addr_inst->results[0];

        if (nd->is_leaf) {
            IrInst *ld = ir_insert_before(ins_before, IR_LOAD_OP, &nd->emitted, 1,
                                          &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
            if (!ld || ld->result_count != 1) return false;
            mem_repl_add(arena, &rl, nd->old_val, ld->results[0]);
        }
        if (nd->src_inst) *ONE_PUSH(arena, &dead) = nd->src_inst;
    }

    for (uint32_t k = 0; k < uses.count; k++) {
        LpUse *u = &uses.items[k];
        if (u->kind != LP_USE_LEAF_LOAD) continue;
        IrValue *addr = nodes.items[u->node_idx].emitted;
        IrInst *ld = ir_insert_before(u->inst, IR_LOAD_OP, &addr, 1,
                                      &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
        if (!ld || ld->result_count != 1) continue;
        IrValue *old_op = u->inst->operands[u->op_idx];
        if (old_op->uses) old_op->uses--;
        u->inst->operands[u->op_idx] = ld->results[0];
        ld->results[0]->uses++;
    }

    for (uint32_t k = 0; k < uses.count; k++) {
        LpUse *u = &uses.items[k];
        if (u->kind != LP_USE_SELECT_ENUM) continue;
        IrInst *si = u->inst;
        IrValue *addr = nodes.items[u->node_idx].emitted;
        IrValue **ops = ONE_NEW_N(arena, IrValue *, si->operand_count);
        ops[0] = addr;
        for (uint32_t n = 1; n < si->operand_count; n++) ops[n] = si->operands[n];
        IrAttrs at = si->at;
        IrInst *nsel = ir_insert_before(si, IR_SELECT_ENUM_ADDR_OP, ops, si->operand_count,
                                        &at, NULL, 0);
        if (nsel && nsel->result_count == 1) {
            mem_repl_add(arena, &rl, si->results[0], nsel->results[0]);
            *ONE_PUSH(arena, &dead) = si;
        }
    }

    for (uint32_t k = 0; k < uses.count; k++) {
        LpUse *u = &uses.items[k];
        if (u->kind != LP_USE_SWITCH_ENUM) continue;
        IrInst *sw = u->inst;
        IrValue *addr = nodes.items[u->node_idx].emitted;
        for (uint32_t s = 0; s < sw->at.succ_count; s++) {
            IrBlock *dst = sw->at.succs[s].block;
            const IrCase *c = &sw->at.cases[s];
            if (!dst || c->is_default || sw->at.succs[s].count != 0 || dst->params.count != 1)
                continue;
            IrValue *pv = dst->params.items[0];
            bool ours = false;
            for (uint32_t ni = 1; ni < nodes.count; ni++) {
                if (nodes.items[ni].in_block == dst && nodes.items[ni].old_val == pv) {
                    ours = true;
                    break;
                }
            }
            if (ours) dst->params.count = 0;
        }
        IrValue *old_scr = sw->operands[0];
        if (old_scr->uses) old_scr->uses--;
        sw->operands[0] = addr;
        addr->uses++;
        sw->op = IR_SWITCH_ENUM_ADDR_OP;
    }

    (void)mem_repl_apply(f, arena, &rl);
    (void)mem_remove_dead_list(&dead);
    return true;
}

static bool ir_opt_mem_rewrite_load_proj(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m || !f || !f->blocks.count || !f->value_count) return false;
    if (f->block_count > MEM_MAX_BLOCKS || f->value_count > MEM_MAX_VALUES) return false;
    bool has_cand = false;
    for (uint32_t b = 0; b < f->blocks.count && !has_cand; b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (i->op == IR_LOAD_OP && i->operand_count == 1 && i->result_count == 1 &&
                (i->at.flags & IR_F_TRIVIAL)) {
                has_cand = true;
                break;
            }
        }
    }
    if (!has_cand) {
        for (uint32_t b = 1; b < f->blocks.count && !has_cand; b++) {
            if (f->blocks.items[b]->params.count) has_cand = true;
        }
    }
    if (!has_cand) return false;
    bool keep_scopes = mem_keep_scopes(m);
    bool any = false;
    for (int iter = 0; iter < 4; iter++) {
        bool *pinned = mem_pinned_values(f, arena);
        ir_preds(f);
        IrDom *dom = ir_dom(f, arena);
        bool ch = false;
        for (uint32_t b = 0; b < f->blocks.count; b++) {
            for (IrInst *i = f->blocks.items[b]->first; i; ) {
                IrInst *next = i->next;
                if (i->op == IR_LOAD_OP && i->operand_count == 1 && i->result_count == 1 &&
                    (i->at.flags & IR_F_TRIVIAL)) {
                    if (lp_try_rewrite_load(m, f, arena, i, dom, pinned, keep_scopes)) {
                        ch = true;
                        any = true;
                        break;
                    }
                }
                i = next;
            }
            if (ch) break;
        }
        if (!ch) {
            for (uint32_t b = 1; b < f->blocks.count && !ch; b++) {
                IrBlock *bb = f->blocks.items[b];
                for (uint32_t p = 0; p < bb->params.count; p++) {
                    if (lp_try_rewrite_merge_load_param(m, f, arena, bb, p, dom, pinned, keep_scopes)) {
                        ch = true;
                        any = true;
                        break;
                    }
                }
            }
        }
        if (!ch) break;
    }
    return any;
}

/* ---- Field-sensitive scalar promotion inside mixed aggregates ---- */

typedef struct MixedBoundary {
    IrInst *inst;
    IrValue *addr_op;
    bool need_wb;
    bool need_rl;
    bool is_try_apply;
} MixedBoundary;

typedef ONE_VEC(MixedBoundary) MixedBndVec;

static bool mixed_is_distinct_alloc_addr(const IrValue *addr, const bool *root_set,
                                         uint32_t vc) {
    while (addr && addr->def &&
           (addr->def->op == IR_BEGIN_ACCESS_OP ||
            addr->def->op == IR_STRUCT_ELEMENT_ADDR_OP ||
            addr->def->op == IR_TUPLE_ELEMENT_ADDR_OP) &&
           addr->def->operand_count >= 1) {
        addr = addr->def->operands[0];
    }
    if (!addr || !addr->def || addr->def->op != IR_ALLOC_STACK_OP) return false;
    return addr->id >= vc || !root_set[addr->id];
}

static bool mixed_is_other_root_field_addr(const IrValue *addr, const bool *root_set,
                                           const bool *fderived, uint32_t vc) {
    if (!addr || addr->id >= vc || fderived[addr->id]) return false;
    while (addr && addr->def) {
        IrOp op = addr->def->op;
        if (op == IR_BEGIN_ACCESS_OP && addr->def->operand_count >= 1) {
            addr = addr->def->operands[0];
            continue;
        }
        if ((op == IR_STRUCT_ELEMENT_ADDR_OP || op == IR_TUPLE_ELEMENT_ADDR_OP) &&
            addr->def->operand_count >= 1) {
            const IrValue *base = addr->def->operands[0];
            if (base && base->id < vc && root_set[base->id]) return true;
            addr = base;
            continue;
        }
        break;
    }
    return false;
}

static bool mixed_inst_is_rl_canon(const IrInst *ld, const MixedBndVec *bnds,
                                   const IrBlock *entry, const bool *root_set,
                                   const bool *fderived, uint32_t vc) {
    if (entry && ld->block == entry) {
        bool ok_entry = true;
        for (const IrInst *c = entry->first; c && c != ld; c = c->next) {
            if (c->op == IR_STORE_REF_OP || c->op == IR_STORE_BORROW_OP ||
                c->op == IR_COPY_ADDR_OP || ir_may_call(c) || ir_may_suspend(c) || ir_may_yield(c)) {
                ok_entry = false;
                break;
            }
            if (c->op == IR_STORE_OP &&
                (c->operand_count != 2 || !mixed_is_distinct_alloc_addr(c->operands[1], root_set, vc))) {
                ok_entry = false;
                break;
            }
            if (c->op == IR_LOAD_OP && c->operand_count == 1 &&
                c->operands[0]->id < vc && fderived[c->operands[0]->id]) {
                ok_entry = false;
                break;
            }
        }
        if (ok_entry) return true;
    }
    const IrInst *p = ld->prev;
    while (p) {
        if (p->op == IR_STRUCT_ELEMENT_ADDR_OP || p->op == IR_TUPLE_ELEMENT_ADDR_OP ||
            p->op == IR_BEGIN_ACCESS_OP || p->op == IR_DEBUG_VALUE_OP ||
            p->op == IR_FIX_LIFETIME_OP) {
            p = p->prev;
            continue;
        }
        if (p->op == IR_LOAD_OP && p->operand_count == 1 &&
            (mixed_is_other_root_field_addr(p->operands[0], root_set, fderived, vc) ||
             mixed_is_distinct_alloc_addr(p->operands[0], root_set, vc))) {
            p = p->prev;
            continue;
        }
        if (p->op == IR_STORE_OP && p->operand_count == 2 &&
            mixed_is_distinct_alloc_addr(p->operands[1], root_set, vc)) {
            p = p->prev;
            continue;
        }
        break;
    }
    if (!p) {
        if (ld->block && ld->block->preds.count == 1) {
            IrInst *pt = ld->block->preds.items[0]->last;
            for (uint32_t k = 0; k < bnds->count; k++) {
                if (bnds->items[k].need_rl && bnds->items[k].inst == pt) return true;
            }
        }
        return false;
    }
    for (uint32_t k = 0; k < bnds->count; k++) {
        if (bnds->items[k].need_rl && bnds->items[k].inst == p) return true;
    }
    return false;
}

static bool mixed_inst_is_wb_canon(const IrInst *st, const MixedBndVec *bnds,
                                   const bool *root_set, const bool *fderived, uint32_t vc) {
    const IrInst *nx = st->next;
    while (nx) {
        if (nx->op == IR_STRUCT_ELEMENT_ADDR_OP || nx->op == IR_TUPLE_ELEMENT_ADDR_OP ||
            nx->op == IR_END_ACCESS_OP || nx->op == IR_DEALLOC_STACK_OP ||
            nx->op == IR_DEBUG_VALUE_OP || nx->op == IR_FIX_LIFETIME_OP) {
            nx = nx->next;
            continue;
        }
        if (nx->op == IR_LOAD_OP && nx->operand_count == 1 &&
            mixed_is_distinct_alloc_addr(nx->operands[0], root_set, vc)) {
            nx = nx->next;
            continue;
        }
        if (nx->op == IR_STORE_OP && nx->operand_count == 2 &&
            mixed_is_other_root_field_addr(nx->operands[1], root_set, fderived, vc)) {
            nx = nx->next;
            continue;
        }
        break;
    }
    if (!nx) return false;
    if (nx->op == IR_RETURN_OP || nx->op == IR_THROW_OP) return true;
    for (uint32_t k = 0; k < bnds->count; k++) {
        if (bnds->items[k].need_wb && bnds->items[k].inst == nx) return true;
    }
    return false;
}

static bool mixed_is_inout_entry_param(const IrFunc *f, const IrValue *v) {
    if (!f || !f->sig || !f->blocks.count || !v || v->def || !v->is_addr) return false;
    if (v->block != f->blocks.items[0]) return false;
    const IrSig *sig = f->sig;
    uint32_t off = 0;
    for (uint32_t r = 0; r < sig->result_count; r++) {
        if (ir_conv_is_addr(sig->results[r].conv)) off++;
    }
    if (ir_sig_error_addr(sig)) off++;
    if (v->index < off) return false;
    uint32_t pi = v->index - off;
    if (pi >= sig->param_count) return false;
    return sig->params[pi].conv == IR_INDIRECT_INOUT;
}

static bool try_mixed_sroa_root(IrModule *m, IrFunc *f, Arena *arena,
                                IrValue *root, IrInst *alloc_inst, bool is_inout,
                                const IrDom *dom, const bool *is_reach,
                                const bool *pinned, bool keep_scopes) {
    if (!root || !root->is_addr || root->own != IR_NONE) return false;
    uint32_t vc = f->value_count;
    uint32_t bc = f->block_count;
    if (root->id >= vc) return false;
    if (keep_scopes && pinned[root->id]) return false;
    const Ty *st = root->ty;
    const Dcl *decl = ty_decl(st);
    if (!decl || decl->kind != DCL_STRUCT) return false;
    /* Wholly trivial local alloc_stack slots are already handled by try_sroa_struct_or_tuple. */
    if (!is_inout && mem_is_trivial_ty(m, f, st)) return false;

    DclList fields = {0};
    if (!dcl_fields(m->cx, decl, &fields)) return false;
    if (fields.count < 2 || fields.count > MEM_SROA_MAX_FIELDS) return false;
    uint32_t nf = fields.count;

    const Ty *ft[MEM_SROA_MAX_FIELDS];
    bool cand[MEM_SROA_MAX_FIELDS];
    uint32_t ncand = 0;
    for (uint32_t k = 0; k < nf; k++) {
        ft[k] = ty_of_member(m->cx, st, fields.items[k], f->generics);
        cand[k] = ft[k] && mem_is_trivial_ty(m, f, ft[k]) &&
                  mem_is_scalar_gpr_ty(m, f, ft[k], 0);
        if (cand[k]) ncand++;
    }
    if (!ncand) return false;

    bool *root_set = mem_collect_derived(f, arena, root, vc);
    MixedBndVec bnds = {0};
    InstVec deallocs = {0};
    ValueVec faddrs[MEM_SROA_MAX_FIELDS];
    memset(faddrs, 0, sizeof(faddrs));

    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        for (IrInst *i = bb->first; i; i = i->next) {
            uint32_t hits = 0;
            uint32_t hit_n = 0;
            IrValue *hit_op = NULL;
            for (uint32_t n = 0; n < i->operand_count; n++) {
                IrValue *op = i->operands[n];
                if (op && op->id < vc && root_set[op->id]) {
                    hits++;
                    hit_n = n;
                    hit_op = op;
                }
            }
            if (!hits) continue;
            if (hits > 1) {
                if (i->op == IR_COPY_ADDR_OP && i->operand_count == 2 &&
                    i->operands[0] == i->operands[1]) {
                    continue;
                }
                return false;
            }
            if (mem_inst_is_static_begin_access(i) && hit_n == 0) continue;
            if (i->op == IR_END_ACCESS_OP && hit_n == 0 && i->operand_count == 1 &&
                hit_op != root)
                continue;
            if ((i->op == IR_DEBUG_VALUE_OP || i->op == IR_FIX_LIFETIME_OP) && !keep_scopes)
                continue;
            if (i->op == IR_STRUCT_ELEMENT_ADDR_OP && hit_n == 0 &&
                i->operand_count == 1 && i->result_count == 1 &&
                i->results[0]->is_addr && i->results[0]->own == IR_NONE && i->at.decl) {
                int32_t fk = -1;
                for (uint32_t k = 0; k < nf; k++) {
                    if (fields.items[k] == i->at.decl) { fk = (int32_t)k; break; }
                }
                if (fk < 0) return false;
                if (cand[fk]) {
                    if (i->results[0]->ty != ft[fk]) { cand[fk] = false; continue; }
                    *ONE_PUSH(arena, &faddrs[fk]) = i->results[0];
                }
                continue;
            }
            if (!is_inout && i->op == IR_DEALLOC_STACK_OP && hit_n == 0 &&
                i->operand_count == 1 && hit_op == root) {
                *ONE_PUSH(arena, &deallocs) = i;
                continue;
            }
            if (!is_inout && i->op == IR_DESTROY_ADDR_OP && hit_n == 0 &&
                i->operand_count == 1) {
                continue;
            }
            if (i->op == IR_APPLY_OP || i->op == IR_TRY_APPLY_OP) {
                if (hit_n == 0) return false;
                const IrSig *csig = ir_call_sig(m->cx, i, f->generics);
                const IrSlotTy *sl = csig ? ir_arg_slot(csig, hit_n - 1u) : NULL;
                IrConv conv = sl ? sl->conv : IR_INDIRECT_INOUT;
                bool need_wb = (conv != IR_INDIRECT_OUT);
                bool need_rl = (conv != IR_INDIRECT_IN_GUARANTEED);
                bool is_try = (i->op == IR_TRY_APPLY_OP);
                if (is_try && need_rl) {
                    if (i->at.succ_count != 2) return false;
                    for (uint32_t s = 0; s < 2; s++) {
                        IrBlock *sb = i->at.succs[s].block;
                        if (!sb || sb->preds.count != 1) return false;
                    }
                }
                *ONE_PUSH(arena, &bnds) = (MixedBoundary){
                    .inst = i, .addr_op = hit_op,
                    .need_wb = need_wb, .need_rl = need_rl, .is_try_apply = is_try,
                };
                continue;
            }
            if ((i->op == IR_LOAD_OP || i->op == IR_LOAD_BORROW_OP) && hit_n == 0) {
                if (hit_op->def && hit_op->def->op == IR_BEGIN_ACCESS_OP &&
                    (IrAccess)hit_op->def->at.number == IR_ACCESS_READ)
                    return false;
                *ONE_PUSH(arena, &bnds) = (MixedBoundary){
                    .inst = i, .addr_op = hit_op, .need_wb = true, .need_rl = false,
                };
                continue;
            }
            if (i->op == IR_STORE_OP && hit_n == 1 && i->operand_count == 2) {
                *ONE_PUSH(arena, &bnds) = (MixedBoundary){
                    .inst = i, .addr_op = hit_op, .need_wb = false, .need_rl = true,
                };
                continue;
            }
            if (i->op == IR_COPY_ADDR_OP && i->operand_count == 2) {
                *ONE_PUSH(arena, &bnds) = (MixedBoundary){
                    .inst = i, .addr_op = hit_op,
                    .need_wb = (hit_n == 0), .need_rl = (hit_n == 1),
                };
                continue;
            }
            return false;
        }
    }
    if (!is_inout && !deallocs.count) return false;

    IrBlock *entry = f->blocks.items[0];
    bool *promo = ONE_NEW_N(arena, bool, nf);
    uint32_t npromo = 0;
    for (uint32_t k = 0; k < nf; k++) {
        if (!cand[k] || !faddrs[k].count) continue;
        bool *fderived = ONE_NEW_N(arena, bool, vc);
        for (uint32_t a = 0; a < faddrs[k].count; a++) {
            IrValue *fa = faddrs[k].items[a];
            if (fa->id < vc) fderived[fa->id] = true;
        }
        for (int it = 0; it < 8; it++) {
            bool ch = false;
            for (uint32_t b = 0; b < f->blocks.count; b++) {
                for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
                    if (i->result_count != 1 || i->operand_count < 1) continue;
                    IrOp op = i->op;
                    if ((op == IR_BEGIN_ACCESS_OP && !(i->at.flags & IR_F_DYNAMIC)) ||
                        op == IR_STRUCT_ELEMENT_ADDR_OP || op == IR_TUPLE_ELEMENT_ADDR_OP) {
                        const IrValue *src = i->operands[0];
                        IrValue *dst = i->results[0];
                        if (src && dst && src->id < vc && dst->id < vc &&
                            fderived[src->id] && !fderived[dst->id]) {
                            if (!dst->is_addr || dst->own != IR_NONE) {
                                cand[k] = false;
                                break;
                            }
                            fderived[dst->id] = true;
                            ch = true;
                        }
                    }
                }
                if (!cand[k]) break;
            }
            if (!ch || !cand[k]) break;
        }
        if (!cand[k]) continue;

        uint32_t nld = 0, nst = 0, n_noncanon = 0;
        bool *def_blocks = ONE_NEW_N(arena, bool, bc);
        for (uint32_t b = 0; b < f->blocks.count && cand[k]; b++) {
            IrBlock *bb = f->blocks.items[b];
            for (const IrInst *i = bb->first; i; i = i->next) {
                for (uint32_t n = 0; n < i->operand_count; n++) {
                    const IrValue *op = i->operands[n];
                    if (!op || op->id >= vc || !fderived[op->id]) continue;
                    if (i->op == IR_LOAD_OP && n == 0 && i->operand_count == 1 &&
                        i->result_count == 1 && (i->at.flags & IR_F_TRIVIAL) &&
                        !i->results[0]->is_addr && i->results[0]->own == IR_NONE) {
                        nld++;
                        if (!mixed_inst_is_rl_canon(i, &bnds, entry, root_set, fderived, vc))
                            n_noncanon++;
                    } else if (i->op == IR_STORE_OP && n == 1 && i->operand_count == 2 &&
                               (i->at.flags & IR_F_TRIVIAL) &&
                               !i->operands[0]->is_addr && i->operands[0]->own == IR_NONE) {
                        nst++;
                        if (bb->id < bc) def_blocks[bb->id] = true;
                        if (!mixed_inst_is_wb_canon(i, &bnds, root_set, fderived, vc))
                            n_noncanon++;
                    } else if (mem_inst_is_static_begin_access(i) && n == 0) {
                    } else if (i->op == IR_END_ACCESS_OP && n == 0 && i->operand_count == 1) {
                    } else if ((i->op == IR_STRUCT_ELEMENT_ADDR_OP ||
                                i->op == IR_TUPLE_ELEMENT_ADDR_OP) && n == 0) {
                    } else if ((i->op == IR_DEBUG_VALUE_OP || i->op == IR_FIX_LIFETIME_OP) &&
                               !keep_scopes) {
                    } else {
                        cand[k] = false;
                        break;
                    }
                }
                if (!cand[k]) break;
            }
        }
        if (!cand[k] || nld + nst < 2u || n_noncanon == 0u) continue;

        /* For local alloc_stack roots, require every writeback boundary to be
         * dominated by a store to field k or a reload boundary. */
        if (!is_inout) {
            for (uint32_t j = 0; j < bnds.count && cand[k]; j++) {
                if (!bnds.items[j].need_wb) continue;
                IrInst *wi = bnds.items[j].inst;
                IrBlock *wb = wi->block;
                if (!wb || !is_reach[wb->id]) continue;
                bool ok_dom = false;
                for (const IrInst *c = wb->first; c && c != wi; c = c->next) {
                    if (c->op == IR_STORE_OP && c->operand_count == 2 &&
                        c->operands[1]->id < vc && fderived[c->operands[1]->id]) {
                        ok_dom = true;
                        break;
                    }
                    for (uint32_t r = 0; r < bnds.count; r++) {
                        if (bnds.items[r].need_rl && bnds.items[r].inst == c) {
                            ok_dom = true;
                            break;
                        }
                    }
                    if (ok_dom) break;
                }
                for (uint32_t b = 0; b < f->blocks.count && !ok_dom; b++) {
                    IrBlock *db = f->blocks.items[b];
                    if (db == wb || !is_reach[db->id] || !ir_dominates(dom, db, wb)) continue;
                    if (db->id < bc && def_blocks[db->id]) { ok_dom = true; break; }
                    for (uint32_t r = 0; r < bnds.count; r++) {
                        if (bnds.items[r].need_rl && bnds.items[r].inst->block == db) {
                            ok_dom = true;
                            break;
                        }
                    }
                }
                if (!ok_dom) cand[k] = false;
            }
            if (!cand[k]) continue;
        }
        promo[k] = true;
        npromo++;
    }
    if (!npromo) return false;

    /* Create shadow alloc_stack slots in LIFO-safe positions. */
    IrValue *shadows[MEM_SROA_MAX_FIELDS];
    memset(shadows, 0, sizeof(shadows));
    IrInst *alloc_anchor = is_inout ? entry->first : alloc_inst->next;
    for (uint32_t k = 0; k < nf; k++) {
        if (!promo[k]) continue;
        IrInst *sa = ir_insert_before(alloc_anchor, IR_ALLOC_STACK_OP, NULL, 0,
                                      &(IrAttrs){.ty = ft[k]}, NULL, 0);
        if (!sa || sa->result_count != 1) return false;
        shadows[k] = sa->results[0];
    }

    /* Entry initial load for @inout parameters. */
    if (is_inout) {
        for (uint32_t k = 0; k < nf; k++) {
            if (!promo[k]) continue;
            IrInst *ea = ir_insert_before(alloc_anchor, IR_STRUCT_ELEMENT_ADDR_OP, &root, 1,
                                          &(IrAttrs){.decl = fields.items[k]}, NULL, 0);
            IrInst *ld = ir_insert_before(alloc_anchor, IR_LOAD_OP, &ea->results[0], 1,
                                          &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
            IrValue *sops[2] = {ld->results[0], shadows[k]};
            (void)ir_insert_before(alloc_anchor, IR_STORE_OP, sops, 2,
                                   &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
        }
    }

    /* Redirect all top-level struct_element_addr uses of promoted fields to shadows. */
    MemReplList rl = {0};
    InstVec dead = {0};
    for (uint32_t k = 0; k < nf; k++) {
        if (!promo[k]) continue;
        for (uint32_t a = 0; a < faddrs[k].count; a++) {
            IrValue *fa = faddrs[k].items[a];
            mem_repl_add(arena, &rl, fa, shadows[k]);
            if (fa->def) *ONE_PUSH(arena, &dead) = fa->def;
        }
    }
    (void)mem_repl_apply(f, arena, &rl);
    (void)mem_remove_dead_list(&dead);

    /* Emit writeback before observing boundaries and reload after clobber boundaries. */
    for (uint32_t j = 0; j < bnds.count; j++) {
        MixedBoundary bnd = bnds.items[j];
        IrInst *bi = bnd.inst;
        if (!bi || !bi->block || !is_reach[bi->block->id]) continue;
        if (bnd.need_wb) {
            for (uint32_t k = 0; k < nf; k++) {
                if (!promo[k]) continue;
                IrInst *ld = ir_insert_before(bi, IR_LOAD_OP, &shadows[k], 1,
                                              &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                IrInst *ea = ir_insert_before(bi, IR_STRUCT_ELEMENT_ADDR_OP, &bnd.addr_op, 1,
                                              &(IrAttrs){.decl = fields.items[k]}, NULL, 0);
                IrValue *sops[2] = {ld->results[0], ea->results[0]};
                (void)ir_insert_before(bi, IR_STORE_OP, sops, 2,
                                       &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
            }
        }
        if (bnd.need_rl) {
            if (bi->op == IR_STORE_OP && bi->operand_count == 2) {
                /* Extract promoted trivial fields directly from the stored aggregate
                 * value BEFORE `bi` consumes it (avoids reloading through [assign]
                 * dst and eliminates a redundant memory load). */
                IrValue *agg = bi->operands[0];
                for (uint32_t k = 0; k < nf; k++) {
                    if (!promo[k]) continue;
                    IrValue *rv = NULL;
                    if (agg->def && agg->def->op == IR_STRUCT_OP &&
                        agg->def->at.ty == st && agg->def->operand_count == nf &&
                        agg->def->operands[k]->ty == ft[k] &&
                        !agg->def->operands[k]->is_addr &&
                        agg->def->operands[k]->own == IR_NONE) {
                        rv = agg->def->operands[k];
                    } else {
                        IrInst *ex = ir_insert_before(bi, IR_STRUCT_EXTRACT_OP, &agg, 1,
                                                      &(IrAttrs){.decl = fields.items[k]},
                                                      NULL, 0);
                        rv = ex->results[0];
                    }
                    IrValue *sops[2] = {rv, shadows[k]};
                    (void)ir_insert_before(bi, IR_STORE_OP, sops, 2,
                                           &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                }
            } else if (bnd.is_try_apply) {
                for (uint32_t s = 0; s < 2; s++) {
                    IrBlock *sb = bi->at.succs[s].block;
                    IrInst *at = sb->first;
                    for (uint32_t k = 0; k < nf; k++) {
                        if (!promo[k]) continue;
                        IrInst *ea = ir_insert_before(at, IR_STRUCT_ELEMENT_ADDR_OP, &bnd.addr_op, 1,
                                                      &(IrAttrs){.decl = fields.items[k]}, NULL, 0);
                        IrInst *ld = ir_insert_before(at, IR_LOAD_OP, &ea->results[0], 1,
                                                      &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                        IrValue *sops[2] = {ld->results[0], shadows[k]};
                        (void)ir_insert_before(at, IR_STORE_OP, sops, 2,
                                               &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                    }
                }
            } else if (bi->next) {
                IrInst *at = bi->next;
                for (uint32_t k = 0; k < nf; k++) {
                    if (!promo[k]) continue;
                    IrInst *ea = ir_insert_before(at, IR_STRUCT_ELEMENT_ADDR_OP, &bnd.addr_op, 1,
                                                  &(IrAttrs){.decl = fields.items[k]}, NULL, 0);
                    IrInst *ld = ir_insert_before(at, IR_LOAD_OP, &ea->results[0], 1,
                                                  &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                    IrValue *sops[2] = {ld->results[0], shadows[k]};
                    (void)ir_insert_before(at, IR_STORE_OP, sops, 2,
                                           &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                }
            }
        }
    }

    /* Exit writeback & LIFO dealloc_stack for shadows. */
    if (is_inout) {
        for (uint32_t b = 0; b < f->blocks.count; b++) {
            IrBlock *bb = f->blocks.items[b];
            if (!is_reach[bb->id] || !bb->last) continue;
            if (bb->last->op != IR_RETURN_OP && bb->last->op != IR_THROW_OP) continue;
            for (uint32_t k = 0; k < nf; k++) {
                if (!promo[k]) continue;
                IrInst *ld = ir_insert_before(bb->last, IR_LOAD_OP, &shadows[k], 1,
                                              &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                IrInst *ea = ir_insert_before(bb->last, IR_STRUCT_ELEMENT_ADDR_OP, &root, 1,
                                              &(IrAttrs){.decl = fields.items[k]}, NULL, 0);
                IrValue *sops[2] = {ld->results[0], ea->results[0]};
                (void)ir_insert_before(bb->last, IR_STORE_OP, sops, 2,
                                       &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
            }
            for (int32_t k = (int32_t)nf - 1; k >= 0; k--) {
                if (!promo[k]) continue;
                (void)ir_insert_before(bb->last, IR_DEALLOC_STACK_OP, &shadows[k], 1,
                                       NULL, NULL, 0);
            }
        }
    } else {
        for (uint32_t d = 0; d < deallocs.count; d++) {
            IrInst *di = deallocs.items[d];
            for (int32_t k = (int32_t)nf - 1; k >= 0; k--) {
                if (!promo[k]) continue;
                (void)ir_insert_before(di, IR_DEALLOC_STACK_OP, &shadows[k], 1,
                                       NULL, NULL, 0);
            }
        }
    }
    return true;
}

static bool ir_opt_mixed_sroa_pass(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m || !f || !f->blocks.count || !f->value_count) return false;
    if (f->sig->coro != IR_CORO_NONE) return false;
    if (f->block_count > MEM_MAX_BLOCKS || f->value_count > MEM_MAX_VALUES) return false;

    bool keep_scopes = mem_keep_scopes(m);
    bool any = false;

    /* Collect candidate roots up front so mutations do not perturb iteration. */
    ValueVec roots = {0};
    InstVec root_allocs = {0};
    bool *root_is_inout = NULL;
    uint32_t max_roots = 32;
    root_is_inout = ONE_NEW_N(arena, bool, max_roots);

    IrBlock *entry = f->blocks.items[0];
    for (uint32_t p = 0; p < entry->params.count && roots.count < max_roots; p++) {
        IrValue *pv = entry->params.items[p];
        if (!mixed_is_inout_entry_param(f, pv)) continue;
        const Dcl *decl = ty_decl(pv->ty);
        if (!decl || decl->kind != DCL_STRUCT) continue;
        uint32_t idx = roots.count;
        *ONE_PUSH(arena, &roots) = pv;
        *ONE_PUSH(arena, &root_allocs) = NULL;
        root_is_inout[idx] = true;
    }
    for (uint32_t b = 0; b < f->blocks.count && roots.count < max_roots; b++) {
        for (IrInst *i = f->blocks.items[b]->first; i && roots.count < max_roots; i = i->next) {
            if (i->op != IR_ALLOC_STACK_OP || i->operand_count != 0 || i->result_count != 1)
                continue;
            IrValue *sv = i->results[0];
            if (!sv->is_addr || sv->own != IR_NONE) continue;
            const Dcl *decl = ty_decl(sv->ty);
            if (!decl || decl->kind != DCL_STRUCT) continue;
            if (mem_is_trivial_ty(m, f, sv->ty)) continue;
            uint32_t idx = roots.count;
            *ONE_PUSH(arena, &roots) = sv;
            *ONE_PUSH(arena, &root_allocs) = i;
            root_is_inout[idx] = false;
        }
    }
    if (!roots.count) return false;

    for (uint32_t r = 0; r < roots.count; r++) {
        ir_preds(f);
        uint32_t reach_count = 0;
        IrBlock *const *order = ir_order(f, arena, &reach_count);
        IrDom *dom = ir_dom(f, arena);
        bool *is_reach = ONE_NEW_N(arena, bool, f->block_count ? f->block_count : 1);
        for (uint32_t k = 0; k < reach_count; k++) is_reach[order[k]->id] = true;
        bool *pinned = mem_pinned_values(f, arena);
        if (try_mixed_sroa_root(m, f, arena, roots.items[r], root_allocs.items[r],
                                root_is_inout[r], dom, is_reach, pinned, keep_scopes)) {
            any = true;
        }
    }
    return any;
}

/* Expose the individual field reads before promotion tries to prove that
 * an aggregate never escapes. Projecting these loads changes no edges. */
bool ir_opt_mem_project(IrModule *m, IrFunc *f, Arena *arena) {
    if (!f->blocks.count || !f->value_count || mem_keep_scopes(m) ||
        f->block_count > MEM_MAX_BLOCKS || f->value_count > MEM_MAX_VALUES) return false;
    InstVec loads = {0};
    for (uint32_t b = 0; b < f->blocks.count; ++b) {
        for (IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (i->op != IR_LOAD_OP || i->at.flags != IR_F_TRIVIAL || !i->results[0]->uses)
                continue;
            const Ty *t = i->results[0]->ty;
            if (ty_is(t, TY_TUPLE) || ty_is(t, TY_NOMINAL))
                *ONE_PUSH(arena, &loads) = i;
        }
    }
    uint32_t changed = 0;
    for (uint32_t k = 0; k < loads.count && changed < 64; ++k) {
        IrInst *ld = loads.items[k];
        if (ld->block && lp_try_rewrite_load(m, f, arena, ld, NULL, NULL, false)) ++changed;
    }
    return changed != 0;
}

/* ---- Combined driver ---- */

bool ir_opt_mem_pass(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m || !f || !f->blocks.count || !f->value_count) return false;
    bool any = ir_opt_mem_project(m, f, arena);
    if (ir_opt_mixed_sroa_pass(m, f, arena)) any = true;
    for (int round = 0; round < MEM_COMBINE_ROUNDS; round++) {
        bool ch = false;
        ch |= ir_opt_sroa_pass(m, f, arena);
        ch |= ir_opt_mem2reg_pass(m, f, arena);
        if (ch) ch |= mem_fold_local_aggregates(f, arena);
        if (!ch) break;
        any = true;
    }
    if (ir_opt_mem_rewrite_load_proj(m, f, arena)) any = true;
    return any;
}
