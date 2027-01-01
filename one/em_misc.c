#include "em_internal.h"
#include "em_peephole.h"
#include "em_regalloc.h"
#include "em_value.h"

typedef struct AddrExpr {
    const IrValue *base;
    const IrValue *idx;
    uint32_t stride;
    int64_t offset;
    bool is_frame_addr;
    bool has_idx;
} AddrExpr;

static bool is_same_block_no_clobber_call(const EmFn *e, const IrInst *i) {
    switch (i->op) {
    case IR_ALLOC_STACK_OP:
        return i->result_count == 1 && i->results[0] &&
               i->results[0]->id < e->f->value_count &&
               e->homes[i->results[0]->id].kind == EM_HOME_FRAME_ADDR;
    case IR_DEALLOC_STACK_OP:
        return i->operand_count >= 1 && i->operands[0] &&
               i->operands[0]->id < e->f->value_count &&
               e->homes[i->operands[0]->id].kind == EM_HOME_FRAME_ADDR;
    case IR_BEGIN_ACCESS_OP:
        return !(i->at.flags & IR_F_DYNAMIC);
    case IR_END_ACCESS_OP: {
        const IrValue *v = i->operand_count ? i->operands[0] : NULL;
        return v && v->def && v->def->op == IR_BEGIN_ACCESS_OP &&
               !(v->def->at.flags & IR_F_DYNAMIC);
    }
    case IR_INTEGER_LITERAL_OP:
    case IR_FLOAT_LITERAL_OP:
    case IR_FUNCTION_REF_OP:
    case IR_STRUCT_OP: case IR_STRUCT_EXTRACT_OP:
    case IR_TUPLE_OP: case IR_TUPLE_EXTRACT_OP:
    case IR_DESTRUCTURE_STRUCT_OP: case IR_DESTRUCTURE_TUPLE_OP:
    case IR_MOVE_VALUE_OP: case IR_BEGIN_BORROW_OP: case IR_END_BORROW_OP:
    case IR_UNCHECKED_OWNERSHIP_OP: case IR_MARK_DEPENDENCE_OP:
    case IR_DEBUG_VALUE_OP: case IR_FIX_LIFETIME_OP: case IR_BIND_MEMORY_OP:
    case IR_UNDEF_OP: case IR_COND_FAIL_OP:
    case IR_INDEX_RAW_POINTER_OP:
    case IR_POINTER_TO_ADDRESS_OP: case IR_ADDRESS_TO_POINTER_OP:
    case IR_UNCHECKED_ADDR_CAST_OP:
        return true;
    case IR_COPY_VALUE_OP: case IR_DESTROY_VALUE_OP: case IR_END_LIFETIME_OP:
        if (!i->operand_count || !i->operands[0] || !i->operands[0]->ty) return false;
        {
            const TlInfo *info = tl_info(e->cx, i->operands[0]->ty, e->f->generics);
            return info && info->is.known && info->fixed && info->is.trivial;
        }
    case IR_STRUCT_ELEMENT_ADDR_OP: {
        uint32_t off = 0;
        return i->operand_count >= 1 &&
               tl_field_offset(e->cx, i->operands[0]->ty, i->at.decl, 0, e->f->generics, &off);
    }
    case IR_TUPLE_ELEMENT_ADDR_OP: {
        uint32_t off = 0;
        return i->operand_count >= 1 &&
               tl_field_offset(e->cx, i->operands[0]->ty, NULL, i->at.index, e->f->generics, &off);
    }
    case IR_INDEX_ADDR_OP: {
        if (!i->operand_count || !i->operands[0]) return false;
        const TlInfo *t = tl_info(e->cx, i->operands[0]->ty, e->f->generics);
        return t && t->is.known && t->fixed && t->stride;
    }
    case IR_LOAD_OP: case IR_STORE_OP:
        return (i->at.flags & IR_F_TRIVIAL) != 0;
    case IR_BUILTIN_OP: {
        IrBuiltin id = ir_find_builtin(i->at.text);
        return id != IR_BI_NONE && !(ir_builtins[id].flags & IR_BIF_CALL) &&
               id != IR_BI_STACK_ALLOC && id != IR_BI_STACK_ALLOC_U &&
               id != IR_BI_FP_DOT && id != IR_BI_FP_MATVEC && id != IR_BI_FP_AFFINE_MAP;
    }
    default:
        return false;
    }
}

static bool small_index(const IrValue *v, uint32_t stride, uint32_t *offset) {
    if (!v || !v->def || v->def->op != IR_INTEGER_LITERAL_OP) return false;
    StrView sv = v->def->at.text;
    if (!sv.ptr || !sv.len || sv.len > 4) return false;
    uint32_t val = 0;
    for (uint32_t k = 0; k < sv.len; ++k) {
        char c = sv.ptr[k];
        if (c < '0' || c > '9') return false;
        val = val * 10u + (uint32_t)(c - '0');
    }
    if (!stride || val > 4095u / stride) return false;
    *offset = val * stride;
    return true;
}

static bool slots_overlap_bytes(uint32_t off1, uint32_t sz1, uint32_t off2, uint32_t sz2) {
    if (!sz1 || !sz2) return false;
    if (off1 > UINT32_MAX - sz1 || off2 > UINT32_MAX - sz2) return true;
    return off1 < off2 + sz2 && off2 < off1 + sz1;
}

static bool inst_clobbers_leaf(const EmFn *e, const IrInst *it, const IrValue *leaf) {
    if (!it || !leaf || leaf->id >= e->f->value_count) return true;
    const EmHome *lh = &e->homes[leaf->id];
    int lreg = em_reg_of(e, leaf);
    if (lh->kind == EM_HOME_FRAME_ADDR)
        return it->op == IR_DEALLOC_STACK_OP && it->operand_count >= 1 && it->operands[0] == leaf;
    if (lreg) {
        if (!(lreg >= 19 && lreg <= 28) && !is_same_block_no_clobber_call(e, it)) return true;
        if (it->op == IR_STORE_OP && it->operand_count >= 2 &&
            em_slot_reg_of(e, it->operands[1]) == lreg)
            return true;
        for (uint32_t j = 0; j < it->result_count; ++j)
            if (it->results[j] && em_reg_of(e, it->results[j]) == lreg)
                return true;
        return false;
    }
    if (lh->kind == EM_HOME_SLOT) {
        if (it->op == IR_ALLOC_STACK_OP && it->result_count == 1 && it->results[0] &&
            e->homes[it->results[0]->id].kind != EM_HOME_FRAME_ADDR)
            return true;
        for (uint32_t j = 0; j < it->result_count; ++j) {
            const IrValue *r = it->results[j];
            if (!r || r->id >= e->f->value_count) continue;
            if (em_reg_of(e, r) || em_fp_reg_of(e, r)) continue;
            const EmHome *rh = &e->homes[r->id];
            if (rh->kind == EM_HOME_SLOT && slots_overlap_bytes(lh->offset, lh->size, rh->offset, rh->size))
                return true;
        }
    }
    return false;
}

static bool leaf_unclobbered(const EmFn *e, const IrInst *after, const IrInst *before, const IrValue *leaf) {
    if (!leaf || !e || !e->f || leaf->id >= e->f->value_count || !after || !before) return false;
    if (after->block != before->block) return false;
    const EmHome *lh = &e->homes[leaf->id];
    int lreg = em_reg_of(e, leaf);
    if (lh->kind != EM_HOME_FRAME_ADDR && !lreg) {
        if (lh->kind != EM_HOME_SLOT || lh->size != 8) return false;
        if (e->plan->dynamic_sp || e->frame != EM_SYNC) return false;
    }
    /* Check `after` itself in case its result was coalesced into leaf's reg or slot! */
    if (after != before && inst_clobbers_leaf(e, after, leaf)) return false;
    for (const IrInst *it = after->next; it; it = it->next) {
        if (it == before) return true;
        if (inst_clobbers_leaf(e, it, leaf)) return false;
    }
    return false;
}

static bool is_fwd_addr_op(IrOp op) {
    return op == IR_BEGIN_BORROW_OP || op == IR_MOVE_VALUE_OP ||
           op == IR_COPY_VALUE_OP || op == IR_UNCHECKED_OWNERSHIP_OP ||
           op == IR_MARK_DEPENDENCE_OP;
}

static bool is_scaled_stride_ok(uint32_t stride, uint32_t access_sz) {
    if (access_sz != 1 && access_sz != 2 && access_sz != 4 && access_sz != 8) return false;
    return stride == 1 || (stride == access_sz && access_sz > 1);
}

static bool size_log2_of(uint32_t sz, uint32_t *out) {
    if (sz == 1) { *out = 0; return true; }
    if (sz == 2) { *out = 1; return true; }
    if (sz == 4) { *out = 2; return true; }
    if (sz == 8) { *out = 3; return true; }
    return false;
}

static bool resolve_addr_expr(EmFn *e, const IrInst *use_inst, const IrValue *addr,
                              uint32_t access_sz, bool is_trivial, AddrExpr *out) {
    if (!e || !e->plan || !use_inst || !addr || !addr->def) return false;
    if (e->frame != EM_SYNC || e->plan->dynamic_sp || e->plan->fast_tail) return false;
    if (e->em && e->em->dbg) return false;
    const IrBlock *bb = use_inst->block;
    if (!bb) return false;

    const IrValue *cur = addr;
    const IrInst *earliest = NULL;
    int64_t off = 0;
    const IrValue *idx = NULL;
    uint32_t stride = 0;

    for (int depth = 0; depth < 6 && cur && cur->def && cur->def->block == bb; ++depth) {
        const IrInst *d = cur->def;
        if (d->op == IR_STRUCT_ELEMENT_ADDR_OP || d->op == IR_TUPLE_ELEMENT_ADDR_OP) {
            uint32_t fo = 0;
            if (!d->operand_count ||
                !tl_field_offset(e->cx, d->operands[0]->ty,
                                 d->op == IR_STRUCT_ELEMENT_ADDR_OP ? d->at.decl : NULL,
                                 d->op == IR_TUPLE_ELEMENT_ADDR_OP ? d->at.index : 0,
                                 e->f->generics, &fo))
                break;
            if (off > INT64_MAX - (int64_t)fo) break;
            off += (int64_t)fo;
            earliest = d;
            cur = d->operands[0];
            continue;
        }
        if (d->op == IR_POINTER_TO_ADDRESS_OP && d->operand_count == 1 &&
            d->operands[0]->id < e->f->value_count &&
            e->homes[d->operands[0]->id].size == 8 && e->homes[cur->id].size == 8) {
            earliest = d;
            cur = d->operands[0];
            continue;
        }
        if (is_fwd_addr_op(d->op) && d->operand_count == 1) {
            earliest = d;
            cur = d->operands[0];
            continue;
        }
        if (d->op == IR_BEGIN_ACCESS_OP && !(d->at.flags & IR_F_DYNAMIC) && d->operand_count == 1) {
            earliest = d;
            cur = d->operands[0];
            continue;
        }
        /* A buffer header often has a constant byte offset followed by a
         * fixed field projection. Use one displacement for both. */
        uint32_t delta;
        if (!idx && is_trivial && d->op == IR_INDEX_RAW_POINTER_OP &&
            d->operand_count == 2 && small_index(d->operands[1], 1, &delta) &&
            off <= UINT32_MAX - delta) {
            off += delta;
            earliest = d;
            cur = d->operands[0];
            continue;
        }
        if (!idx && is_trivial && off == 0 && d->op == IR_INDEX_RAW_POINTER_OP &&
            d->operand_count == 2) {
            const IrValue *bp = d->operands[0], *ov = d->operands[1];
            if (bp->id < e->f->value_count && ov->id < e->f->value_count &&
                e->homes[bp->id].size == 8 && e->homes[ov->id].size == 8) {
                /* Peel trivial same-block forwards on the byte offset to expose shl. */
                const IrValue *ov_p = ov;
                for (int pd = 0; pd < 3 && ov_p->def && ov_p->def->block == bb &&
                     is_fwd_addr_op(ov_p->def->op) && ov_p->def->operand_count == 1; ++pd) {
                    ov_p = ov_p->def->operands[0];
                }
                uint32_t sh = 0;
                if (ov_p->def && ov_p->def->block == bb && ov_p->def->op == IR_BUILTIN_OP &&
                    ir_find_builtin(ov_p->def->at.text) == IR_BI_SHL &&
                    ov_p->def->operand_count == 2 &&
                    small_index(ov_p->def->operands[1], 1, &sh) && sh >= 1 && sh <= 3 &&
                    ov_p->def->operands[0]->id < e->f->value_count &&
                    e->homes[ov_p->def->operands[0]->id].size == 8 &&
                    (1u << sh) == access_sz) {
                    const IrValue *sh_idx = ov_p->def->operands[0];
                    int sh_r = em_reg_of(e, ov_p);
                    int idx_r = em_reg_of(e, sh_idx);
                    bool in_place_clobber = (sh_r && idx_r && sh_r == idx_r);
                    if (!in_place_clobber && !(sh_r == 0 && idx_r == 0 &&
                        e->homes[ov_p->id].kind == EM_HOME_SLOT &&
                        e->homes[sh_idx->id].kind == EM_HOME_SLOT &&
                        slots_overlap_bytes(e->homes[ov_p->id].offset, e->homes[ov_p->id].size,
                                            e->homes[sh_idx->id].offset, e->homes[sh_idx->id].size)) &&
                        leaf_unclobbered(e, ov_p->def, use_inst, sh_idx)) {
                        idx = sh_idx;
                        stride = 1u << sh;
                        earliest = d;
                        cur = bp;
                        continue;
                    }
                }
                if (access_sz == 1 || access_sz == 2 || access_sz == 4 || access_sz == 8) {
                    idx = ov;
                    stride = 1u;
                    earliest = d;
                    cur = bp;
                    continue;
                }
            }
        }
        if (!idx && is_trivial && d->op == IR_INDEX_ADDR_OP &&
            d->operand_count == 2) {
            const IrValue *bp = d->operands[0], *iv = d->operands[1];
            const TlInfo *t = tl_info(e->cx, bp->ty, e->f->generics);
            if (t && t->is.known && t->fixed && small_index(iv, t->stride, &delta) &&
                off <= UINT32_MAX - delta) {
                off += delta;
                earliest = d;
                cur = bp;
                continue;
            }
            if (t && t->is.known && t->fixed && t->stride &&
                iv->id < e->f->value_count && e->homes[iv->id].size == 8 &&
                (access_sz == 1 || access_sz == 2 || access_sz == 4 || access_sz == 8) &&
                ((off == 0 && is_scaled_stride_ok(t->stride, access_sz)) ||
                 cur->uses == 1)) {
                idx = iv;
                stride = t->stride;
                earliest = d;
                cur = bp;
                continue;
            }
        }
        break;
    }

    if (!earliest || !cur || cur == addr) return false;
    if (cur->id >= e->f->value_count) return false;
    if (!leaf_unclobbered(e, earliest, use_inst, cur)) return false;
    if (idx && !leaf_unclobbered(e, earliest, use_inst, idx)) return false;
    bool is_fa = e->homes[cur->id].kind == EM_HOME_FRAME_ADDR;
    if (!is_fa && e->homes[cur->id].size != 8) return false;
    *out = (AddrExpr){
        .base = cur,
        .idx = idx,
        .stride = stride,
        .offset = off,
        .is_frame_addr = is_fa,
        .has_idx = idx != NULL,
    };
    return true;
}

/* A borrow of a fixed stack field can read its bytes directly even if
 * the field address was formed in a predecessor. Use the final frame
 * offsets so compaction and register assignment see the same decision. */
static bool fixed_frame_field(EmFn *e, const IrValue *v, uint32_t size, EmMem *mem) {
    if (e->frame != EM_SYNC || !e->plan || e->plan->dynamic_sp || e->plan->fast_tail ||
        (e->em && e->em->dbg)) return false;
    uint32_t offset = 0;
    for (unsigned k = 0; k < 8 && v && v->def; ++k) {
        const IrInst *i = v->def;
        if (i->op == IR_ALLOC_STACK_OP && e->homes[v->id].kind == EM_HOME_FRAME_ADDR) {
            const uint32_t available = e->homes[v->id].size;
            if (size > available || offset > available - size) return false;
            if (mem) *mem = em_at(em_home(e, v), offset);
            return true;
        }
        if (i->op != IR_STRUCT_ELEMENT_ADDR_OP && i->op != IR_TUPLE_ELEMENT_ADDR_OP) return false;
        uint32_t field;
        v = i->operands[0];
        if (!tl_field_offset(e->cx, v->ty, i->at.decl, i->at.index, e->f->generics, &field) ||
            field > UINT32_MAX - offset) return false;
        offset += field;
    }
    return false;
}

static bool all_uses_fold_in_block(EmFn *e, const IrValue *root_v, const IrValue *v,
                                   const IrInst *def_inst, int depth) {
    if (!v || !def_inst || !def_inst->block || depth > 6) return false;
    if (!v->uses) return true;
    uint32_t found = 0;
    for (const IrInst *it = def_inst->next; it; it = it->next) {
        for (uint32_t k = 0; k < it->operand_count; ++k) {
            if (it->operands[k] != v) continue;
            found++;
            if (it->op == IR_END_BORROW_OP || it->op == IR_END_LIFETIME_OP ||
                it->op == IR_FIX_LIFETIME_OP || it->op == IR_DEBUG_VALUE_OP) {
                continue;
            }
            if (it->op == IR_END_ACCESS_OP) {
                if (v->def && v->def->op == IR_BEGIN_ACCESS_OP && !(v->def->at.flags & IR_F_DYNAMIC))
                    continue;
                return false;
            }
            if (it->op == IR_LOAD_BORROW_OP && k == 0 &&
                fixed_frame_field(e, v, e->homes[it->results[0]->id].size, NULL)) continue;
            if (it->op == IR_LOAD_OP && k == 0 && it->result_count == 1) {
                uint32_t sz = e->homes[it->results[0]->id].size;
                bool triv = (it->at.flags & IR_F_TRIVIAL) != 0;
                AddrExpr expr;
                if (!resolve_addr_expr(e, it, v, sz, triv, &expr)) return false;
                if (expr.base == root_v || expr.idx == root_v ||
                    expr.base == v || expr.idx == v)
                    return false;
                continue;
            }
            if (it->op == IR_STORE_OP && k == 1 && it->operand_count >= 2 && it->operands[0] != v) {
                uint32_t sz = e->homes[it->operands[0]->id].size;
                bool triv = (it->at.flags & IR_F_TRIVIAL) != 0;
                AddrExpr expr;
                if (!resolve_addr_expr(e, it, v, sz, triv, &expr)) return false;
                if (expr.base == root_v || expr.idx == root_v ||
                    expr.base == v || expr.idx == v)
                    return false;
                continue;
            }
            if ((it->op == IR_STRUCT_ELEMENT_ADDR_OP || it->op == IR_TUPLE_ELEMENT_ADDR_OP) &&
                k == 0 && it->result_count == 1) {
                uint32_t fo = 0;
                if (!tl_field_offset(e->cx, v->ty,
                                     it->op == IR_STRUCT_ELEMENT_ADDR_OP ? it->at.decl : NULL,
                                     it->op == IR_TUPLE_ELEMENT_ADDR_OP ? it->at.index : 0,
                                     e->f->generics, &fo))
                    return false;
                if (!all_uses_fold_in_block(e, root_v, it->results[0], it, depth + 1)) return false;
                continue;
            }
            if (it->op == IR_POINTER_TO_ADDRESS_OP && k == 0 && it->result_count == 1 &&
                e->homes[v->id].size == 8 && e->homes[it->results[0]->id].size == 8) {
                if (!all_uses_fold_in_block(e, root_v, it->results[0], it, depth + 1)) return false;
                continue;
            }
            if ((is_fwd_addr_op(it->op) ||
                 (it->op == IR_BEGIN_ACCESS_OP && !(it->at.flags & IR_F_DYNAMIC))) &&
                k == 0 && it->result_count == 1) {
                if (!all_uses_fold_in_block(e, root_v, it->results[0], it, depth + 1)) return false;
                continue;
            }
            return false;
        }
    }
    return found == v->uses;
}

bool em_addr_is_dead_after_fold(EmFn *e, const IrValue *v) {
    if (!e || !e->plan || !e->f || !v || !v->def || !v->def->block) return false;
    if (e->frame != EM_SYNC || e->plan->dynamic_sp || e->plan->fast_tail) return false;
    if (e->em && e->em->dbg) return false;
    if (v->id >= e->f->value_count || !v->uses) return false;
    const IrInst *d = v->def;
    if (d->op == IR_STRUCT_ELEMENT_ADDR_OP || d->op == IR_TUPLE_ELEMENT_ADDR_OP) {
        uint32_t fo = 0;
        if (!d->operand_count ||
            !tl_field_offset(e->cx, d->operands[0]->ty,
                             d->op == IR_STRUCT_ELEMENT_ADDR_OP ? d->at.decl : NULL,
                             d->op == IR_TUPLE_ELEMENT_ADDR_OP ? d->at.index : 0,
                             e->f->generics, &fo))
            return false;
    } else if (d->op == IR_INDEX_RAW_POINTER_OP) {
        if (d->operand_count != 2 || e->homes[d->operands[0]->id].size != 8 ||
            e->homes[d->operands[1]->id].size != 8)
            return false;
    } else if (d->op == IR_INDEX_ADDR_OP) {
        if (d->operand_count != 2) return false;
        const TlInfo *t = tl_info(e->cx, d->operands[0]->ty, e->f->generics);
        if (!t || !t->is.known || !t->fixed || !t->stride) return false;
        if (t->stride != 1 && t->stride != 2 && t->stride != 4 && t->stride != 8 && v->uses != 1)
            return false;
    } else if (d->op == IR_POINTER_TO_ADDRESS_OP) {
        if (d->operand_count != 1 || e->homes[d->operands[0]->id].size != 8 ||
            e->homes[v->id].size != 8)
            return false;
    } else if (is_fwd_addr_op(d->op)) {
        if (d->operand_count != 1) return false;
    } else if (d->op == IR_BEGIN_ACCESS_OP && !(d->at.flags & IR_F_DYNAMIC)) {
        if (d->operand_count != 1) return false;
    } else {
        return false;
    }
    return all_uses_fold_in_block(e, v, v, d, 0);
}

static bool materialize_addr_base(EmFn *e, const AddrExpr *expr, uint8_t *base_reg_out) {
    if (expr->is_frame_addr) {
        em_lea(e, 9, em_home(e, expr->base));
        *base_reg_out = 9;
        return true;
    }
    int br = em_reg_of(e, expr->base);
    if (br && br != 18 && br != 31) {
        *base_reg_out = (uint8_t)br;
        return true;
    }
    em_get(e, 9, expr->base);
    *base_reg_out = 9;
    return true;
}

static bool emit_folded_mem(EmFn *e, const AddrExpr *expr, uint32_t sz, bool is_load,
                            bool is_fp, int rt) {
    if (expr->has_idx) {
        if (expr->offset == 0 && is_scaled_stride_ok(expr->stride, sz)) {
            uint32_t sz_log2 = 0;
            if (!size_log2_of(sz, &sz_log2)) return false;
            uint8_t br = 9;
            materialize_addr_base(e, expr, &br);
            int ir = em_reg_of(e, expr->idx);
            uint8_t idx_r = 10;
            if (ir && ir != 18 && ir != 31) idx_r = (uint8_t)ir;
            else em_get(e, 10, expr->idx);
            bool scale = (expr->stride > 1u);
            uint32_t w = is_load ? em_a64_ldr_scaled(sz_log2, is_fp, rt, (int)br, (int)idx_r, scale)
                                 : em_a64_str_scaled(sz_log2, is_fp, rt, (int)br, (int)idx_r, scale);
            em_word(e, w);
            return true;
        }
        /* Non-scaled single-use index_addr (e.g. struct stride 56) + fixed field offset. */
        uint8_t br = 9;
        materialize_addr_base(e, expr, &br);
        int ir = em_reg_of(e, expr->idx);
        uint8_t idx_r = 10;
        if (ir && ir != 18 && ir != 31) idx_r = (uint8_t)ir;
        else em_get(e, 10, expr->idx);
        em_const(e, 11, expr->stride);
        /* madd x9, x_idx, x11, x_base */
        em_word(e, 0x9b000000u | (11u << 16) | ((uint32_t)br << 10) | ((uint32_t)idx_r << 5) | 9u);
        EmMem m = (EmMem){9, expr->offset};
        if (is_fp) { if (is_load) em_load_fp(e, rt, m, sz); else em_store_fp(e, rt, m, sz); }
        else { if (is_load) em_load(e, rt, m, sz); else em_store(e, rt, m, sz); }
        return true;
    }
    if (expr->is_frame_addr) {
        EmMem m = em_at(em_home(e, expr->base), (uint32_t)expr->offset);
        if (is_fp) { if (is_load) em_load_fp(e, rt, m, sz); else em_store_fp(e, rt, m, sz); }
        else { if (is_load) em_load(e, rt, m, sz); else em_store(e, rt, m, sz); }
        return true;
    }
    uint8_t br = 9;
    materialize_addr_base(e, expr, &br);
    EmMem m = (EmMem){br, expr->offset};
    if (is_fp) { if (is_load) em_load_fp(e, rt, m, sz); else em_store_fp(e, rt, m, sz); }
    else { if (is_load) em_load(e, rt, m, sz); else em_store(e, rt, m, sz); }
    return true;
}

static bool transfer(EmFn *e, const IrInst *i, const Ty *type, EmValueOp op, EmMem to, EmMem from) {
    const TlInfo *info = tl_info(e->cx, type, e->f->generics);
    if (!info || !info->is.known)
        return em_refuse(e, ONE_WHY_UNKNOWN, ONE_CAP_BASE, i, "unknown value operation");
    if (info->fixed && (info->is.trivial || (info->takable && op == EM_TAKE))) {
        em_copy_bytes(e, to, from, info->size);
        return em_ok(e);
    }
    return em_value_op(e, op, type, to, from);
}

static EmMem indirect(EmFn *e, const IrValue *v, uint8_t reg) {
    if (e->homes[v->id].kind == EM_HOME_FRAME_ADDR) return em_home(e, v);
    int br = em_reg_of(e, v);
    if (br && br != 18 && br != 31) return (EmMem){(uint8_t)br, 0};
    em_get_addr(e, reg, v);
    return (EmMem){reg, 0};
}

bool em_op_alloc_stack(EmFn *e, const IrInst *i) {
    const IrValue *v = i->results[0];
    if (e->homes[v->id].kind == EM_HOME_FRAME_ADDR) return true;
    const TlInfo *layout = tl_info(e->cx, v->ty, e->f->generics);
    if (layout && layout->is.known && layout->fixed) {
        em_const(e, 0, layout->size);
        em_const(e, 1, layout->align - 1);
    } else {
        const Ty *type = tl_layout_type(e->cx, v->ty);
        if (!type || !em_size_align(e, 0, 1, type)) return false;
        em_word(e, 0xd1000421u); /* sub x1, x1, #1 */
    }
    if (!em_dynamic_alloc(e, v)) return false;
    em_put(e, 0, v);
    return em_ok(e);
}

bool em_op_dealloc_stack(EmFn *e, const IrInst *i) {
    IrValue *v = i->operands[0];
    if (e->homes[v->id].kind == EM_HOME_FRAME_ADDR) return true;
    if (v->def && v->def->op == IR_PARTIAL_APPLY_OP && (v->def->at.flags & IR_F_ON_STACK) &&
        e->plan->owners && e->plan->owners[v->id]) return true;
    if (!v->def || v->def->op != IR_ALLOC_STACK_OP)
        return em_refuse(e, ONE_WHY_UNSUPPORTED, ONE_CAP_BASE, i, "stack storage owner is unknown");
    return em_dynamic_free(e, v);
}

bool em_op_load(EmFn *e, const IrInst *i) {
    if (e->plan->fast_tail) return em_ok(e);
    const IrValue *v = i->results[0];
    int sr = em_slot_reg_of(e, i->operands[0]);
    if (sr) {
        int dr = em_reg_of(e, v);
        if (dr) em_regalloc_mov(e, dr, sr);
        else em_put(e, sr, v);
        return em_ok(e);
    }
    int fsr = em_fp_slot_reg_of(e, i->operands[0]);
    if (fsr) {
        uint32_t sz = e->homes[v->id].size;
        int fdr = em_fp_reg_of(e, v);
        if (fdr) em_regalloc_fmov(e, fdr, fsr, sz);
        else em_store_fp(e, fsr, em_home(e, v), sz);
        return em_ok(e);
    }
    int frh = em_fp_reg_of(e, v);
    uint32_t v_sz = e->homes[v->id].size;
    bool is_triv = (i->at.flags & IR_F_TRIVIAL) != 0;
    AddrExpr expr;
    bool has_expr = resolve_addr_expr(e, i, i->operands[0], v_sz, is_triv, &expr);
    if (frh) {
        if (has_expr) emit_folded_mem(e, &expr, v_sz, true, true, frh);
        else em_load_fp(e, frh, indirect(e, i->operands[0], 9), v_sz);
        return em_ok(e);
    }
    EmValueOp op = i->at.flags & IR_F_COPY ? EM_COPY : EM_TAKE;
    int rh = em_reg_of(e, v);
    if (rh) {
        if (has_expr) emit_folded_mem(e, &expr, v_sz, true, false, rh);
        else em_load(e, rh, indirect(e, i->operands[0], 9), v_sz);
        return em_ok(e);
    }
    if (has_expr && expr.has_idx && is_triv && (v_sz == 1 || v_sz == 2 || v_sz == 4 || v_sz == 8)) {
        uint32_t fp_sz = 0;
        if ((v_sz == 4 || v_sz == 8) && em_is_scalar_fp_type(e, v->ty, &fp_sz) && fp_sz == v_sz) {
            emit_folded_mem(e, &expr, v_sz, true, true, 0);
            em_store_fp(e, 0, em_home(e, v), v_sz);
            return em_ok(e);
        }
        emit_folded_mem(e, &expr, v_sz, true, false, 11);
        em_store(e, 11, em_home(e, v), v_sz);
        return em_ok(e);
    }
    if (has_expr && !expr.has_idx) {
        EmMem src_m;
        if (expr.is_frame_addr) src_m = em_at(em_home(e, expr.base), (uint32_t)expr.offset);
        else { uint8_t br = 9; materialize_addr_base(e, &expr, &br); src_m = (EmMem){br, expr.offset}; }
        uint32_t fp_sz = 0;
        if (is_triv && (v_sz == 4 || v_sz == 8) && em_is_scalar_fp_type(e, v->ty, &fp_sz) && fp_sz == v_sz) {
            em_load_fp(e, 0, src_m, v_sz);
            em_store_fp(e, 0, em_home(e, v), v_sz);
            return em_ok(e);
        }
        return transfer(e, i, v->ty, op, em_home(e, v), src_m);
    }
    {
        uint32_t fp_sz = 0;
        if (is_triv && (v_sz == 4 || v_sz == 8) && em_is_scalar_fp_type(e, v->ty, &fp_sz) && fp_sz == v_sz) {
            em_load_fp(e, 0, indirect(e, i->operands[0], 9), v_sz);
            em_store_fp(e, 0, em_home(e, v), v_sz);
            return em_ok(e);
        }
    }
    return transfer(e, i, v->ty, op, em_home(e, v), indirect(e, i->operands[0], 9));
}

bool em_op_store(EmFn *e, const IrInst *i) {
    IrValue *v = i->operands[0];
    int dr = em_slot_reg_of(e, i->operands[1]);
    if (dr) {
        int sr = em_reg_of(e, v);
        if (sr) em_regalloc_mov(e, dr, sr);
        else em_get(e, dr, v);
        return em_ok(e);
    }
    int fdr = em_fp_slot_reg_of(e, i->operands[1]);
    if (fdr) {
        uint32_t sz = e->homes[v->id].size;
        int fsr = em_fp_reg_of(e, v);
        if (fsr) em_regalloc_fmov(e, fdr, fsr, sz);
        else em_load_fp(e, fdr, em_home(e, v), sz);
        return em_ok(e);
    }
    uint32_t v_sz = e->homes[v->id].size;
    bool is_triv = (i->at.flags & IR_F_TRIVIAL) != 0;
    AddrExpr expr;
    bool has_expr = resolve_addr_expr(e, i, i->operands[1], v_sz, is_triv, &expr);
    int frh = em_fp_reg_of(e, v);
    if (frh) {
        if (has_expr) emit_folded_mem(e, &expr, v_sz, false, true, frh);
        else em_store_fp(e, frh, indirect(e, i->operands[1], 9), v_sz);
        return em_ok(e);
    }
    EmValueOp op = i->at.flags & IR_F_ASSIGN ? EM_TAKE_ASSIGN : EM_TAKE;
    int rh = em_reg_of(e, v);
    if (rh) {
        if (has_expr) emit_folded_mem(e, &expr, v_sz, false, false, rh);
        else em_store(e, rh, indirect(e, i->operands[1], 9), v_sz);
        return em_ok(e);
    }
    if (has_expr && expr.has_idx && is_triv && (v_sz == 1 || v_sz == 2 || v_sz == 4 || v_sz == 8)) {
        uint32_t fp_sz = 0;
        bool is_fp = (v_sz == 4 || v_sz == 8) && em_is_scalar_fp_type(e, v->ty, &fp_sz) && fp_sz == v_sz;
        if (expr.offset == 0 && is_scaled_stride_ok(expr.stride, v_sz)) {
            if (is_fp) {
                em_load_fp(e, 0, em_home(e, v), v_sz);
                emit_folded_mem(e, &expr, v_sz, false, true, 0);
            } else {
                em_get(e, 11, v);
                emit_folded_mem(e, &expr, v_sz, false, false, 11);
            }
        } else {
            uint8_t br = 9;
            materialize_addr_base(e, &expr, &br);
            int ir = em_reg_of(e, expr.idx);
            uint8_t idx_r = 10;
            if (ir && ir != 18 && ir != 31) idx_r = (uint8_t)ir;
            else em_get(e, 10, expr.idx);
            em_const(e, 11, expr.stride);
            em_word(e, 0x9b000000u | (11u << 16) | ((uint32_t)br << 10) | ((uint32_t)idx_r << 5) | 9u);
            if (is_fp) {
                em_load_fp(e, 0, em_home(e, v), v_sz);
                em_store_fp(e, 0, (EmMem){9, expr.offset}, v_sz);
            } else {
                em_get(e, 11, v);
                em_store(e, 11, (EmMem){9, expr.offset}, v_sz);
            }
        }
        return em_ok(e);
    }
    if (has_expr && !expr.has_idx) {
        EmMem dst_m;
        if (expr.is_frame_addr) dst_m = em_at(em_home(e, expr.base), (uint32_t)expr.offset);
        else { uint8_t br = 9; materialize_addr_base(e, &expr, &br); dst_m = (EmMem){br, expr.offset}; }
        uint32_t fp_sz = 0;
        if (is_triv && (v_sz == 4 || v_sz == 8) && em_is_scalar_fp_type(e, v->ty, &fp_sz) && fp_sz == v_sz) {
            em_load_fp(e, 0, em_home(e, v), v_sz);
            em_store_fp(e, 0, dst_m, v_sz);
            return em_ok(e);
        }
        return transfer(e, i, v->ty, op, dst_m, em_home(e, v));
    }
    {
        uint32_t fp_sz = 0;
        if (is_triv && (v_sz == 4 || v_sz == 8) && em_is_scalar_fp_type(e, v->ty, &fp_sz) && fp_sz == v_sz) {
            em_load_fp(e, 0, em_home(e, v), v_sz);
            em_store_fp(e, 0, indirect(e, i->operands[1], 9), v_sz);
            return em_ok(e);
        }
    }
    return transfer(e, i, v->ty, op, indirect(e, i->operands[1], 9), em_home(e, v));
}

/* Borrowed values share ownership, not the home. Relocating the bits
 * into another home must not change their reference counts. */
static bool forward(EmFn *e, const IrInst *i) {
    IrValue *src = i->operands[0], *dst = i->results[0];
    if (src->is_addr) {
        if (em_addr_is_dead_after_fold(e, dst)) return em_ok(e);
        int sr = em_reg_of(e, src);
        if (sr) em_put(e, sr, dst);
        else {
            em_get_addr(e, 9, src);
            em_put(e, 9, dst);
        }
    } else if (em_fp_reg_of(e, src) || em_fp_reg_of(e, dst)) {
        int sr = em_fp_reg_of(e, src), dr = em_fp_reg_of(e, dst);
        uint32_t sz = e->homes[dst->id].size;
        if (sr && dr) em_regalloc_fmov(e, dr, sr, sz);
        else if (sr) em_store_fp(e, sr, em_home(e, dst), sz);
        else em_load_fp(e, dr, em_home(e, src), sz);
    } else if (em_reg_of(e, src) || em_reg_of(e, dst)) {
        int sr = em_reg_of(e, src), dr = em_reg_of(e, dst);
        if (sr && dr) em_regalloc_mov(e, dr, sr);
        else if (sr) em_put(e, sr, dst);
        else {
            em_get(e, dr, src);
        }
    } else {
        uint32_t size = e->homes[src->id].size;
        if (e->homes[dst->id].size != size)
            return em_refuse(e, ONE_WHY_BUG, ONE_CAP_BASE, i, "incompatible forwarding homes");
        em_copy_bytes(e, em_home(e, dst), em_home(e, src), size);
    }
    return em_ok(e);
}

bool em_op_begin_borrow(EmFn *e, const IrInst *i) { return forward(e, i); }
bool em_op_move_value(EmFn *e, const IrInst *i) { return forward(e, i); }
bool em_op_mark_dependence(EmFn *e, const IrInst *i) { return forward(e, i); }
bool em_op_unchecked_ownership_conversion(EmFn *e, const IrInst *i) { return forward(e, i); }

bool em_op_store_borrow(EmFn *e, const IrInst *i) {
    const IrValue *value = i->operands[0];
    /* The address result aliases the allocation until end_borrow. Its
     * bytes have a separate home, but the source owns the references. */
    em_get_addr(e, 9, i->operands[1]);
    em_put(e, 9, i->results[0]);
    em_copy_bytes(e, (EmMem){9, 0}, em_home(e, value), e->homes[value->id].size);
    return em_ok(e);
}

bool em_op_load_borrow(EmFn *e, const IrInst *i) {
    IrValue *v = i->results[0];
    int reg = em_reg_of(e, v);
    EmMem from;
    if (!fixed_frame_field(e, i->operands[0], e->homes[v->id].size, &from))
        from = indirect(e, i->operands[0], 9);
    if (reg) em_load(e, reg, from, 8);
    else em_copy_bytes(e, em_home(e, v), from, e->homes[v->id].size);
    return em_ok(e);
}

/* True when copying a value of type `t` executes only non-reentrant byte
 * copies and native/bridge reference count increments (cannot run deinit,
 * allocate via _Block_copy, invoke ObjC -retain, or touch exclusivity state). */
static bool type_copy_is_non_reentrant(const EmFn *e, const Ty *t, int depth) {
    if (!e || !t || depth > 6) return false;
    const TlInfo *info = tl_info(e->cx, t, e->f->generics);
    if (!info || !info->is.known || !info->fixed || info->is.address_only || !info->is.copyable)
        return false;
    if (info->is.trivial) return true;
    switch (t->kind) {
    case TY_BUILTIN:
        return sv_eq_cstr(t->as.builtin, "NativeObject") ||
               sv_eq_cstr(t->as.builtin, "BridgeObject");
    case TY_LFUNC:
        return t->as.lfunc && t->as.lfunc->rep != IR_REP_BLOCK &&
               t->as.lfunc->rep != IR_REP_OBJC_METHOD;
    case TY_NOMINAL: {
        const Dcl *d = ty_decl(t);
        if (!d) return false;
        if (d->kind == DCL_CLASS || d->kind == DCL_ACTOR) {
            const Ty *cur = t;
            for (int cdepth = 0; cdepth < 16 && cur; cdepth++) {
                const Dcl *cd = ty_decl(cur);
                if (!cd) return false;
                if (cd->kind == DCL_ACTOR) return true;
                if (cd->kind != DCL_CLASS || dcl_foreign(e->cx, cd) ||
                    dcl_reach(e->cx, cd) == DCL_OBJC)
                    return false;
                cur = ty_superclass(e->cx, cur, e->f->generics);
            }
            return cur == NULL;
        }
        if (d->kind == DCL_ENUM) {
            const TlEnum *en = tl_enum(e->cx, t, e->f->generics);
            if (!en || en->open) return false;
            for (uint32_t k = 0; k < en->case_count; k++) {
                if (en->cases[k].payload &&
                    !type_copy_is_non_reentrant(e, en->cases[k].payload, depth + 1))
                    return false;
            }
            return true;
        }
        if (d->kind != DCL_STRUCT) return false;
        break;
    }
    case TY_TUPLE:
        break;
    default:
        return false;
    }
    const Ty *const *types = NULL;
    uint32_t count = 0;
    if (!tl_parts(e->cx, t, e->f->generics, &types, &count)) return false;
    for (uint32_t k = 0; k < count; k++) {
        if (!type_copy_is_non_reentrant(e, types[k], depth + 1)) return false;
    }
    return true;
}

/* Additional ops permitted inside a single-block READ-ONLY dynamic access
 * scope without AccessSet tracking (0x20) or swift_endAccess: they only read
 * memory and/or perform native/bridge retains, so they cannot mutate the
 * accessed storage or start/end any competing exclusivity access. */
static bool is_readonly_nonreentrant_op(const EmFn *e, const IrInst *i) {
    switch (i->op) {
    case IR_LOAD_OP:
        return (i->at.flags & IR_F_COPY) != 0 && !(i->at.flags & IR_F_TAKE) &&
               i->result_count == 1 && i->results[0] &&
               type_copy_is_non_reentrant(e, i->results[0]->ty, 0);
    case IR_LOAD_BORROW_OP:
        return true;
    case IR_COPY_VALUE_OP:
    case IR_RETAIN_VALUE_OP:
        return i->operand_count == 1 && i->operands[0] &&
               type_copy_is_non_reentrant(e, i->operands[0]->ty, 0);
    case IR_REF_ELEMENT_ADDR_OP: {
        uint32_t off = 0;
        return i->operand_count >= 1 && i->operands[0] &&
               tl_field_offset(e->cx, i->operands[0]->ty, i->at.decl, 0, e->f->generics, &off);
    }
    case IR_SELECT_ENUM_OP:
    case IR_ENUM_OP:
    case IR_UNCHECKED_BITCAST_OP:
        return true;
    case IR_STORE_BORROW_OP:
        return i->operand_count == 2 && i->operands[1] &&
               i->operands[1]->id < e->f->value_count &&
               e->homes[i->operands[1]->id].kind == EM_HOME_FRAME_ADDR;
    case IR_COPY_ADDR_OP:
        return (i->at.flags & IR_F_INIT) != 0 && !(i->at.flags & IR_F_TAKE) &&
               i->operand_count == 2 && i->operands[0] && i->operands[0]->ty &&
               type_copy_is_non_reentrant(e, i->operands[0]->ty, 0);
    default:
        return false;
    }
}

/* True when releasing/destroying a value of type `t` cannot run arbitrary Swift
 * code (custom deinit, ObjC -release, _Block_release, unknown subclass deinit)
 * or touch dynamic exclusivity tracking state. */
static bool type_release_is_non_reentrant(const EmFn *e, const Ty *t,
                                          const Dcl **seen, uint32_t *nseen,
                                          int depth) {
    if (!e || !t || depth > 8 || ty_is_dependent(t)) return false;
    const TlInfo *info = tl_info(e->cx, t, e->f->generics);
    if (!info || !info->is.known || !info->fixed || info->is.address_only)
        return false;
    if (info->is.trivial) return true;
    switch (t->kind) {
    case TY_NOMINAL: {
        const Dcl *d = ty_decl(t);
        if (!d) return false;
        if (d->kind == DCL_CLASS) {
            if (!(d->flags & DCL_F_FINAL)) return false;
            for (uint32_t k = 0; k < *nseen; k++) {
                if (seen[k] == d) return true;
            }
            if (*nseen >= 16) return false;
            seen[(*nseen)++] = d;
            const Ty *cur = t;
            for (int cdepth = 0; cdepth < 16 && cur; cdepth++) {
                const Dcl *cd = ty_decl(cur);
                if (!cd || cd->kind != DCL_CLASS || dcl_foreign(e->cx, cd) ||
                    dcl_reach(e->cx, cd) == DCL_OBJC)
                    return false;
                DclList members = {0};
                if (!dcl_members(e->cx, cd, &members)) return false;
                for (uint32_t k = 0; k < members.count; k++) {
                    if (members.items[k] && members.items[k]->kind == DCL_DEINIT &&
                        !(members.items[k]->flags & DCL_F_IMPLICIT))
                        return false;
                }
                DclList fields = {0};
                if (!dcl_fields(e->cx, cd, &fields)) return false;
                for (uint32_t k = 0; k < fields.count; k++) {
                    const Ty *ft = ty_of_member(e->cx, cur, fields.items[k], e->f->generics);
                    if (!ft) return false;
                    if (!type_release_is_non_reentrant(e, ft, seen, nseen, depth + 1))
                        return false;
                }
                cur = ty_superclass(e->cx, cur, e->f->generics);
            }
            return cur == NULL;
        }
        if (d->kind == DCL_ENUM) {
            if (d->flags & DCL_F_NONCOPYABLE) {
                DclList members = {0};
                if (!dcl_members(e->cx, d, &members)) return false;
                for (uint32_t k = 0; k < members.count; k++) {
                    if (members.items[k] && members.items[k]->kind == DCL_DEINIT)
                        return false;
                }
            }
            const TlEnum *en = tl_enum(e->cx, t, e->f->generics);
            if (!en || en->open) return false;
            for (uint32_t k = 0; k < en->case_count; k++) {
                if (en->cases[k].payload &&
                    !type_release_is_non_reentrant(e, en->cases[k].payload, seen, nseen, depth + 1))
                    return false;
            }
            return true;
        }
        if (d->kind == DCL_STRUCT) {
            if (d->flags & DCL_F_NONCOPYABLE) {
                DclList members = {0};
                if (!dcl_members(e->cx, d, &members)) return false;
                for (uint32_t k = 0; k < members.count; k++) {
                    if (members.items[k] && members.items[k]->kind == DCL_DEINIT)
                        return false;
                }
            }
            break;
        }
        return false;
    }
    case TY_TUPLE:
        break;
    default:
        return false;
    }
    const Ty *const *types = NULL;
    uint32_t count = 0;
    if (!tl_parts(e->cx, t, e->f->generics, &types, &count)) return false;
    for (uint32_t k = 0; k < count; k++) {
        if (!type_release_is_non_reentrant(e, types[k], seen, nseen, depth + 1))
            return false;
    }
    return true;
}

/* Additional ops permitted inside a single-block MODIFY dynamic access scope
 * without AccessSet tracking (0x20) or swift_endAccess: they only read/write
 * memory and perform non-reentrant retain/release on final classes with no
 * custom deinit (and recursively safe fields), so they cannot re-enter user
 * code or start/end any competing exclusivity access. */
static bool is_modify_nonreentrant_op(const EmFn *e, const IrInst *i) {
    switch (i->op) {
    case IR_LOAD_OP:
        if (i->at.flags & IR_F_TRIVIAL) return true;
        if ((i->at.flags & IR_F_TAKE) && !(i->at.flags & IR_F_COPY)) return true;
        return (i->at.flags & IR_F_COPY) != 0 && !(i->at.flags & IR_F_TAKE) &&
               i->result_count == 1 && i->results[0] &&
               type_copy_is_non_reentrant(e, i->results[0]->ty, 0);
    case IR_LOAD_BORROW_OP:
        return true;
    case IR_STORE_OP:
        if (i->operand_count != 2 || !i->operands[0] || !i->operands[0]->ty) return false;
        if (i->at.flags & (IR_F_TRIVIAL | IR_F_INIT)) return true;
        if (i->at.flags & IR_F_ASSIGN) {
            const Dcl *seen[16];
            uint32_t nseen = 0;
            return type_release_is_non_reentrant(e, i->operands[0]->ty, seen, &nseen, 0);
        }
        return false;
    case IR_COPY_VALUE_OP:
    case IR_RETAIN_VALUE_OP:
        return i->operand_count == 1 && i->operands[0] &&
               type_copy_is_non_reentrant(e, i->operands[0]->ty, 0);
    case IR_DESTROY_VALUE_OP:
    case IR_RELEASE_VALUE_OP: {
        if (i->operand_count != 1 || !i->operands[0] || !i->operands[0]->ty) return false;
        const Dcl *seen[16];
        uint32_t nseen = 0;
        return type_release_is_non_reentrant(e, i->operands[0]->ty, seen, &nseen, 0);
    }
    case IR_REF_ELEMENT_ADDR_OP: {
        uint32_t off = 0;
        return i->operand_count >= 1 && i->operands[0] &&
               tl_field_offset(e->cx, i->operands[0]->ty, i->at.decl, 0, e->f->generics, &off);
    }
    case IR_SELECT_ENUM_OP:
    case IR_ENUM_OP:
    case IR_UNCHECKED_BITCAST_OP:
        return true;
    default:
        return false;
    }
}

static bool tok_scope_nonreentrant(const EmFn *e, const IrInst *start,
                                   const IrValue *tok, bool is_read, bool is_mod,
                                   bool allow_branch, uint32_t *seen_uses) {
    for (const IrInst *it = start; it; it = it->next) {
        if (it->op == IR_END_ACCESS_OP && it->operand_count == 1 && it->operands[0] == tok) {
            (*seen_uses)++;
            return true;
        }
        for (uint32_t k = 0; k < it->operand_count; ++k)
            if (it->operands[k] == tok) (*seen_uses)++;
        if (it->op == IR_STORE_OP && it->operand_count >= 1 &&
            (it->operands[0] == tok || (is_read && it->operand_count >= 2 && it->operands[1] == tok)))
            return false;
        if (it->op == IR_COPY_ADDR_OP && it->operand_count >= 2 &&
            is_read && it->operands[1] == tok)
            return false;
        if (allow_branch && it->op == IR_COND_BR_OP && it->at.succ_count == 2) {
            const IrBlock *s0 = it->at.succs[0].block;
            const IrBlock *s1 = it->at.succs[1].block;
            if (!s0 || !s1 || s0 == s1 || s0 == it->block || s1 == it->block)
                return false;
            if (s0->preds.count != 1 || s1->preds.count != 1)
                return false;
            if (!tok_scope_nonreentrant(e, s0->first, tok, is_read, is_mod, false, seen_uses))
                return false;
            if (!tok_scope_nonreentrant(e, s1->first, tok, is_read, is_mod, false, seen_uses))
                return false;
            return true;
        }
        if (!is_same_block_no_clobber_call(e, it) &&
            !(is_read && is_readonly_nonreentrant_op(e, it)) &&
            !(is_mod && is_modify_nonreentrant_op(e, it)))
            return false;
    }
    return false;
}

/* True when a dynamic begin_access must pass ExclusivityFlags::Tracking (0x20)
 * and pair with swift_endAccess. If the scope closes in the same basic block
 * (or a single non-reentrant conditional diamond whose arms each close it)
 * using only non-reentrant operations (no calls, no nested dynamic accesses,
 * no reentrant releases or writes; read-only scopes also allow native/bridge
 * retain copies, copy_addr [init], and load_borrow; modify scopes also allow
 * store [assign]/destroy of final classes with no custom deinit) and its token
 * cannot escape, omitting 0x20 preserves conflict checking against outer
 * tracked accesses while skipping AccessSet push/pop and swift_endAccess. */
static bool access_needs_tracking(const EmFn *e, const IrInst *begin) {
    if (!e || !begin || begin->op != IR_BEGIN_ACCESS_OP || !(begin->at.flags & IR_F_DYNAMIC))
        return false;
    if (!begin->block || begin->result_count != 1 || !begin->results[0])
        return true;
    const IrValue *tok = begin->results[0];
    bool is_read = (begin->at.number == IR_ACCESS_READ);
    bool is_mod = (begin->at.number == IR_ACCESS_MODIFY);
    uint32_t seen_uses = 0;
    if (!tok_scope_nonreentrant(e, begin->next, tok, is_read, is_mod, true, &seen_uses))
        return true;
    return seen_uses != tok->uses;
}

bool em_op_begin_access(EmFn *e, const IrInst *i) {
    if (em_slot_reg_of(e, i->operands[0]) || em_fp_slot_reg_of(e, i->operands[0])) return em_ok(e);
    if (!(i->at.flags & IR_F_DYNAMIC) && em_addr_is_dead_after_fold(e, i->results[0])) return em_ok(e);
    if (!forward(e, i)) return false;
    if (!(i->at.flags & IR_F_DYNAMIC)) return true;
    uint32_t offset = e->plan->accesses[i->results[0]->id];
    if (!offset || i->at.number > IR_ACCESS_DEINIT)
        return em_refuse(e, ONE_WHY_BUG, ONE_CAP_BASE, i, "invalid access record");
    em_get_addr(e, 0, i->operands[0]);
    em_lea(e, 1, em_slot(e, offset));
    /* With 0x20 the runtime writes the record, which endAccess reads. */
    uint64_t track = access_needs_tracking(e, i) ? 0x20u : 0u;
    em_const(e, 2, track | (i->at.number != IR_ACCESS_READ));
    em_const(e, 3, 0);
    em_runtime(e, "swift_beginAccess");
    return em_ok(e);
}

bool em_op_end_access(EmFn *e, const IrInst *i) {
    if (em_slot_reg_of(e, i->operands[0]) || em_fp_slot_reg_of(e, i->operands[0])) return em_ok(e);
    const IrValue *v = i->operands[0];
    if (!v->def || v->def->op != IR_BEGIN_ACCESS_OP)
        return em_refuse(e, ONE_WHY_UNSUPPORTED, ONE_CAP_BASE, i, "unidentified access scope");
    if (!(v->def->at.flags & IR_F_DYNAMIC)) return true;
    if (!access_needs_tracking(e, v->def)) return true;
    em_lea(e, 0, em_slot(e, e->plan->accesses[v->id]));
    em_runtime(e, "swift_endAccess");
    return em_ok(e);
}

bool em_op_init_flag_set(EmFn *e, const IrInst *i) {
    em_get(e, 10, i->operands[1]);
    em_store(e, 10, indirect(e, i->operands[0], 9), 1);
    return em_ok(e);
}

bool em_op_init_flag_get(EmFn *e, const IrInst *i) {
    em_load(e, 10, indirect(e, i->operands[0], 9), 1);
    em_put(e, 10, i->results[0]);
    return em_ok(e);
}

/* x9 = base + index * x11 */
static bool put_index(EmFn *e, const IrInst *i) {
    em_word(e, 0x9b0b2549u); /* madd x9, x10, x11, x9 */
    em_put(e, 9, i->results[0]);
    return em_ok(e);
}

static bool index_pointer(EmFn *e, const IrInst *i, uint32_t stride) {
    if (em_addr_is_dead_after_fold(e, i->results[0])) return em_ok(e);
    int br = em_reg_of(e, i->operands[0]);
    int ir = em_reg_of(e, i->operands[1]);
    int dr = em_reg_of(e, i->results[0]);
    uint8_t r0 = (br && br != 18 && br != 31) ? (uint8_t)br : 9u;
    uint8_t r1 = (ir && ir != 18 && ir != 31) ? (uint8_t)ir : 10u;
    uint8_t rd = (dr && dr != 18 && dr != 31) ? (uint8_t)dr : 9u;
    if (r0 == 9u) em_get(e, 9, i->operands[0]);
    uint32_t delta;
    if (small_index(i->operands[1], stride, &delta)) {
        em_lea(e, rd, (EmMem){r0, delta});
        if (rd == 9u) em_put(e, 9, i->results[0]);
        return em_ok(e);
    }
    if (r1 == 10u) em_get(e, 10, i->operands[1]);
    if (stride != 1) {
        em_const(e, 11, stride);
        /* madd x_rd, x_r1, x11, x_r0 */
        em_word(e, 0x9b000000u | (11u << 16) | ((uint32_t)r0 << 10) | ((uint32_t)r1 << 5) | rd);
    } else {
        /* add x_rd, x_r0, x_r1 */
        em_word(e, 0x8b000000u | ((uint32_t)r1 << 16) | ((uint32_t)r0 << 5) | rd);
    }
    if (rd == 9u) em_put(e, 9, i->results[0]);
    return em_ok(e);
}

bool em_op_index_raw_pointer(EmFn *e, const IrInst *i) { return index_pointer(e, i, 1); }

bool em_op_index_addr(EmFn *e, const IrInst *i) {
    const Ty *element = i->operands[0]->ty;
    const TlInfo *t = tl_info(e->cx, element, e->f->generics);
    if (t && t->is.known && t->fixed && t->stride) return index_pointer(e, i, t->stride);
    if (!t || !t->is.known || t->fixed)
        return em_refuse(e, ONE_WHY_UNKNOWN, ONE_CAP_BASE, i, "element stride is unavailable");
    if (!ev_metadata(e, 11, element)) return false;
    em_load(e, 11, (EmMem){11, EV_VWT}, 8);
    em_load(e, 11, (EmMem){11, EV_VW_STRIDE}, 8);
    em_get(e, 9, i->operands[0]);
    em_get(e, 10, i->operands[1]);
    return put_index(e, i);
}

bool em_op_undef(EmFn *e, const IrInst *i) {
    if (i->results[0]->uses)
        return em_refuse(e, ONE_WHY_BUG, ONE_CAP_BASE, i, "read of an undefined value");
    return true;
}

/* Their lifetime and binding rules have already been checked in IR. */
bool em_op_end_borrow(EmFn *e, const IrInst *i) { (void)i; return em_ok(e); }
bool em_op_end_lifetime(EmFn *e, const IrInst *i) { (void)i; return em_ok(e); }
bool em_op_fix_lifetime(EmFn *e, const IrInst *i) { (void)i; return em_ok(e); }
bool em_op_bind_memory(EmFn *e, const IrInst *i) { (void)i; return em_ok(e); }
bool em_op_debug_value(EmFn *e, const IrInst *i) { (void)i; return em_ok(e); }
