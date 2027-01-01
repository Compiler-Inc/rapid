/*
 * em_struct.c: structs and tuples as values and in memory, and stored properties of classes.
 */
#include "em_regalloc.h"
#include "em_value.h"

static bool part_offset(EmFn *e, const IrInst *i, const Ty *t, const Dcl *field, uint32_t index, uint32_t *offset) {
    return tl_field_offset(e->cx, t, field, index, e->f->generics, offset) ||
           em_refuse(e, ONE_WHY_UNKNOWN, ONE_CAP_BASE, i, "offset of a part of a value is not known");
}

/* ---- Whole values ---- */

static bool put_together(EmFn *e, const IrInst *i) {
    const IrValue *result = i->results[0];
    int dr = em_reg_of(e, result);
    if (dr) {
        if (i->operand_count != 1) return em_refuse(e, ONE_WHY_BUG, ONE_CAP_BASE, i, "invalid register-homed struct");
        int sr = em_reg_of(e, i->operands[0]);
        if (sr) em_regalloc_mov(e, dr, sr);
        else em_get(e, dr, i->operands[0]);
        return em_ok(e);
    }
    int dfr = em_fp_reg_of(e, result);
    if (dfr) {
        if (i->operand_count != 1) return em_refuse(e, ONE_WHY_BUG, ONE_CAP_BASE, i, "invalid FP-homed struct");
        uint32_t sz = e->homes[result->id].size;
        int sfr = em_fp_reg_of(e, i->operands[0]);
        if (sfr) em_regalloc_fmov(e, dfr, sfr, sz);
        else em_load_fp(e, dfr, em_home(e, i->operands[0]), sz);
        return em_ok(e);
    }
    if (i->operand_count == 1 && em_fp_reg_of(e, i->operands[0])) {
        uint32_t sz = e->homes[result->id].size;
        em_store_fp(e, em_fp_reg_of(e, i->operands[0]), em_home(e, result), sz);
        return em_ok(e);
    }
    for (uint32_t k = 0; k < i->operand_count; k++) {
        uint32_t offset;
        if (!ev_size(e, i->operands[k])) continue;
        if (!ev_part_offset(e, result->ty, k, &offset)) return false;
        ev_value_to(e, em_at(em_home(e, result), offset), i->operands[k]);
    }
    return em_ok(e);
}

static bool take_apart(EmFn *e, const IrInst *i) {
    const IrValue *from = i->operands[0];
    for (uint32_t k = 0; k < i->result_count; k++) {
        uint32_t offset;
        if (!ev_size(e, i->results[k])) continue;
        if (!ev_part_offset(e, from->ty, k, &offset)) return false;
        ev_value_from(e, i->results[k], em_at(em_home(e, from), offset));
    }
    return em_ok(e);
}

static bool extract(EmFn *e, const IrInst *i, const Dcl *field, uint32_t index) {
    const IrValue *from = i->operands[0], *result = i->results[0];
    uint32_t offset;
    if (!ev_size(e, result)) return true;
    if (!part_offset(e, i, from->ty, field, index, &offset)) return false;
    int sr = em_reg_of(e, from);
    if (sr) {
        if (offset != 0) return em_refuse(e, ONE_WHY_BUG, ONE_CAP_BASE, i, "invalid register-homed struct extract");
        int dr = em_reg_of(e, result);
        if (dr) em_regalloc_mov(e, dr, sr);
        else em_put(e, sr, result);
        return em_ok(e);
    }
    int sfr = em_fp_reg_of(e, from);
    if (sfr) {
        if (offset != 0) return em_refuse(e, ONE_WHY_BUG, ONE_CAP_BASE, i, "invalid FP-homed struct extract");
        uint32_t sz = e->homes[result->id].size;
        int dfr = em_fp_reg_of(e, result);
        if (dfr) em_regalloc_fmov(e, dfr, sfr, sz);
        else em_store_fp(e, sfr, em_home(e, result), sz);
        return em_ok(e);
    }
    int dfr = em_fp_reg_of(e, result);
    if (dfr) {
        em_load_fp(e, dfr, em_at(em_home(e, from), offset), e->homes[result->id].size);
        return em_ok(e);
    }
    ev_value_from(e, result, em_at(em_home(e, from), offset));
    return em_ok(e);
}

bool em_op_struct(EmFn *e, const IrInst *i) { return put_together(e, i); }
bool em_op_tuple(EmFn *e, const IrInst *i) { return put_together(e, i); }
bool em_op_destructure_struct(EmFn *e, const IrInst *i) { return take_apart(e, i); }
bool em_op_destructure_tuple(EmFn *e, const IrInst *i) { return take_apart(e, i); }
bool em_op_struct_extract(EmFn *e, const IrInst *i) { return extract(e, i, i->at.decl, 0); }
bool em_op_tuple_extract(EmFn *e, const IrInst *i) { return extract(e, i, NULL, i->at.index); }

/* ---- Addresses of parts ---- */

/* x9 holds the address of the aggregate. An offset that only the runtime knows is em_field_addr's. */
static bool field_address(EmFn *e, const IrInst *i, const Ty *t) {
    uint32_t offset;
    if (tl_field_offset(e->cx, t, i->at.decl, 0, e->f->generics, &offset)) {
        em_lea(e, 9, (EmMem){9, offset});
    } else if (!em_field_addr(e, 9, t, i->at.decl, 9)) {
        return false;
    }
    em_put(e, 9, i->results[0]);
    return em_ok(e);
}

bool em_op_struct_element_addr(EmFn *e, const IrInst *i) {
    if (e->homes[i->results[0]->id].kind == EM_HOME_FRAME_ADDR) return em_ok(e);
    if (em_addr_is_dead_after_fold(e, i->results[0])) return em_ok(e);
    const IrValue *base = i->operands[0];
    uint32_t offset;
    if (base->is_addr && base->id < e->f->value_count &&
        e->homes[base->id].kind == EM_HOME_FRAME_ADDR &&
        tl_field_offset(e->cx, base->ty, i->at.decl, 0, e->f->generics, &offset)) {
        em_lea(e, 9, em_at(em_home(e, base), offset));
        em_put(e, 9, i->results[0]);
        return em_ok(e);
    }
    em_get_addr(e, 9, base);
    return field_address(e, i, base->ty);
}

bool em_op_ref_element_addr(EmFn *e, const IrInst *i) {
    int reg = em_reg_of(e, i->operands[0]);
    if (reg) em_regalloc_mov(e, 9, reg);
    else em_load(e, 9, em_home(e, i->operands[0]), 8);
    return field_address(e, i, i->operands[0]->ty);
}

bool em_op_tuple_element_addr(EmFn *e, const IrInst *i) {
    if (e->homes[i->results[0]->id].kind == EM_HOME_FRAME_ADDR) return em_ok(e);
    if (em_addr_is_dead_after_fold(e, i->results[0])) return em_ok(e);
    const IrValue *base = i->operands[0];
    uint32_t offset;
    if (tl_field_offset(e->cx, base->ty, NULL, i->at.index, e->f->generics, &offset)) {
        if (base->is_addr && base->id < e->f->value_count &&
            e->homes[base->id].kind == EM_HOME_FRAME_ADDR) {
            em_lea(e, 9, em_at(em_home(e, base), offset));
        } else {
            em_get_addr(e, 9, base);
            em_lea(e, 9, (EmMem){9, offset});
        }
    } else {
        /* metadata of a tuple: kind, count, labels, then for each element its metadata and a 32-bit offset */
        if (!ev_metadata(e, 10, base->ty)) return false;
        em_load(e, 10, (EmMem){10, 32 + 16 * (int64_t)i->at.index}, 4);
        em_get_addr(e, 9, base);
        em_word(e, 0x8B000000u | 10u << 16 | 9u << 5 | 9u);
    }
    em_put(e, 9, i->results[0]);
    return em_ok(e);
}
