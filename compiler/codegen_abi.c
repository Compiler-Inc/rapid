/*
 * codegen_abi.c — Swift 6.4.4 ABI layout, mangling, and arm64 Mach-O helpers.
 */
#include "codegen_abi.h"
#include <stdio.h>
#include <string.h>

CgType cg_ty_void(void) {
    CgType t = { CG_TY_VOID, "Void", -1, 0, 1, 1, 0, false };
    return t;
}
CgType cg_ty_int(void) {
    CgType t = { CG_TY_INT, "Int", -1, 8, 8, 8, 0, false };
    return t;
}
CgType cg_ty_double(void) {
    CgType t = { CG_TY_DOUBLE, "Double", -1, 8, 8, 8, 0, false };
    return t;
}
CgType cg_ty_cgfloat(void) {
    CgType t = { CG_TY_CGFLOAT, "CGFloat", -1, 8, 8, 8, 0, false };
    return t;
}
CgType cg_ty_bool(void) {
    CgType t = { CG_TY_BOOL, "Bool", -1, 1, 1, 1, 254, false };
    return t;
}
CgType cg_ty_string(void) {
    CgType t = { CG_TY_STRING, "String", -1, 16, 16, 8, 0x7FFFFFFFu, true };
    return t;
}
CgType cg_ty_struct(const CgModule *mod, int struct_idx) {
    const CgStructDesc *s = &mod->structs[struct_idx];
    CgType t = { CG_TY_STRUCT, s->name, struct_idx, s->size, s->stride, s->align, s->xi_count, s->is_nontrivial };
    return t;
}
CgType cg_ty_enum(const CgModule *mod, int enum_idx) {
    const CgEnumDesc *e = &mod->enums[enum_idx];
    CgType t = { CG_TY_ENUM, e->name, enum_idx, e->size, e->stride, e->align, e->xi_count, e->is_nontrivial };
    return t;
}

bool cg_ty_is_float(CgType t) {
    return t.kind == CG_TY_DOUBLE || t.kind == CG_TY_CGFLOAT;
}
bool cg_ty_is_int_like(CgType t) {
    return t.kind == CG_TY_INT || t.kind == CG_TY_BOOL;
}
bool cg_ty_is_aggregate(CgType t) {
    return t.kind == CG_TY_STRUCT || t.kind == CG_TY_ENUM;
}

static void cg_count_scalar_regs(const CgModule *mod, CgType t, int *gp, int *fp) {
    switch (t.kind) {
    case CG_TY_VOID:
        break;
    case CG_TY_INT:
    case CG_TY_BOOL:
        *gp += 1;
        break;
    case CG_TY_DOUBLE:
    case CG_TY_CGFLOAT:
        *fp += 1;
        break;
    case CG_TY_STRING:
        *gp += 2;
        break;
    case CG_TY_STRUCT: {
        if (!mod || t.type_idx < 0 || t.type_idx >= mod->nstructs) { *gp += 5; return; }
        const CgStructDesc *s = &mod->structs[t.type_idx];
        for (int i = 0; i < s->nfields; i++) {
            cg_count_scalar_regs(mod, s->fields[i].type, gp, fp);
        }
        break;
    }
    case CG_TY_ENUM: {
        if (!mod || t.type_idx < 0 || t.type_idx >= mod->nenums) { *gp += 5; return; }
        const CgEnumDesc *e = &mod->enums[t.type_idx];
        if (e->kind == CG_ENUM_NO_PAYLOAD) {
            *gp += 1;
        } else if (e->kind == CG_ENUM_SINGLE_PAYLOAD) {
            for (int i = 0; i < e->ncases; i++) {
                if (e->cases[i].has_payload) {
                    cg_count_scalar_regs(mod, e->cases[i].payload_ty, gp, fp);
                    if (e->tag_bytes > 0) *gp += 1;
                    break;
                }
            }
        } else {
            /* Multi-payload: ceil(size/8) GP words */
            *gp += (int)((e->payload_size + 7) / 8) + (e->tag_bytes > 0 ? 1 : 0);
        }
        break;
    }
    }
}

int cg_ty_direct_regs(const CgModule *mod, CgType t, int *out_gp, int *out_fp) {
    int gp = 0, fp = 0;
    cg_count_scalar_regs(mod, t, &gp, &fp);
    if (out_gp) *out_gp = gp;
    if (out_fp) *out_fp = fp;
    return gp + fp;
}

bool cg_ty_uses_sret(const CgModule *mod, CgType t) {
    if (!cg_ty_is_aggregate(t)) return false;
    if (t.size > 32) return true;
    int gp = 0, fp = 0;
    int total = cg_ty_direct_regs(mod, t, &gp, &fp);
    return total > 4;
}

bool cg_ty_uses_indirect_param(const CgModule *mod, CgType t) {
    return cg_ty_uses_sret(mod, t);
}

uint32_t cg_log2_u32(uint32_t x) {
    uint32_t p = 0;
    while ((1u << p) < x) p++;
    return p;
}

void cg_struct_compute_layout(const CgModule *mod, CgStructDesc *s) {
    uint32_t off = 0;
    uint32_t max_align = 1;
    bool nontrivial = false;
    uint32_t best_xi = 0;
    uint32_t best_xi_off = 0;
    int best_xi_kind = 0;

    for (int i = 0; i < s->nfields; i++) {
        CgField *f = &s->fields[i];
        CgType ft = f->type;
        if (ft.kind == CG_TY_STRUCT && mod && ft.type_idx >= 0 && ft.type_idx < mod->nstructs) {
            const CgStructDesc *sub = &mod->structs[ft.type_idx];
            ft.size = sub->size; ft.stride = sub->stride; ft.align = sub->align;
            ft.xi_count = sub->xi_count; ft.is_nontrivial = sub->is_nontrivial;
            f->type = ft;
        } else if (ft.kind == CG_TY_ENUM && mod && ft.type_idx >= 0 && ft.type_idx < mod->nenums) {
            const CgEnumDesc *sub = &mod->enums[ft.type_idx];
            ft.size = sub->size; ft.stride = sub->stride; ft.align = sub->align;
            ft.xi_count = sub->xi_count; ft.is_nontrivial = sub->is_nontrivial;
            f->type = ft;
        }
        uint32_t a = ft.align ? ft.align : 1;
        off = (uint32_t)me_align_up(off, a);
        f->offset = off;
        off += ft.size;
        if (a > max_align) max_align = a;
        if (ft.is_nontrivial) nontrivial = true;
        if (ft.kind == CG_TY_STRING && best_xi < 0x7FFFFFFFu) {
            best_xi = 0x7FFFFFFFu;
            best_xi_off = f->offset;
            best_xi_kind = 2;
        } else if (ft.kind == CG_TY_BOOL && best_xi < 254u) {
            best_xi = 254u;
            best_xi_off = f->offset;
            best_xi_kind = 1;
        }
    }
    s->size = off;
    s->align = max_align;
    s->stride = (uint32_t)me_align_up(off, max_align);
    s->is_nontrivial = nontrivial;
    s->xi_count = best_xi;
    s->xi_offset = best_xi_off;
    s->xi_kind = best_xi_kind;
}

void cg_enum_compute_layout(const CgModule *mod, CgEnumDesc *e) {
    int np = 0, ne = 0;
    uint32_t max_psize = 0, max_palign = 1;
    bool nontrivial = false;
    int first_payload_idx = -1;

    /* Assign Swift runtime tags: payload cases get 0..P-1, empty cases get P..P+E-1 */
    for (int i = 0; i < e->ncases; i++) {
        e->cases[i].decl_index = i;
        if (e->cases[i].has_payload) {
            CgType pt = e->cases[i].payload_ty;
            if (pt.kind == CG_TY_STRUCT && mod && pt.type_idx >= 0 && pt.type_idx < mod->nstructs) {
                const CgStructDesc *sub = &mod->structs[pt.type_idx];
                pt.size = sub->size; pt.stride = sub->stride; pt.align = sub->align;
                pt.xi_count = sub->xi_count; pt.is_nontrivial = sub->is_nontrivial;
                e->cases[i].payload_ty = pt;
            } else if (pt.kind == CG_TY_ENUM && mod && pt.type_idx >= 0 && pt.type_idx < mod->nenums) {
                const CgEnumDesc *sub = &mod->enums[pt.type_idx];
                pt.size = sub->size; pt.stride = sub->stride; pt.align = sub->align;
                pt.xi_count = sub->xi_count; pt.is_nontrivial = sub->is_nontrivial;
                e->cases[i].payload_ty = pt;
            }
            if (first_payload_idx < 0) first_payload_idx = i;
            e->cases[i].rt_tag = (uint32_t)np++;
            if (pt.size > max_psize) max_psize = pt.size;
            if (pt.align > max_palign) max_palign = pt.align;
            if (pt.is_nontrivial) nontrivial = true;
        }
    }
    int e_idx = np;
    for (int i = 0; i < e->ncases; i++) {
        if (!e->cases[i].has_payload) {
            e->cases[i].rt_tag = (uint32_t)e_idx++;
            ne++;
        }
    }

    e->num_payload = np;
    e->num_empty = ne;
    e->payload_size = max_psize;
    e->payload_align = max_palign;
    e->is_nontrivial = nontrivial;

    if (np == 0) {
        e->kind = CG_ENUM_NO_PAYLOAD;
        if (ne <= 1) {
            e->size = 0; e->stride = 1; e->align = 1; e->tag_bytes = 0; e->tag_offset = 0; e->xi_count = 0;
        } else if (ne <= 256) {
            e->size = 1; e->stride = 1; e->align = 1; e->tag_bytes = 1; e->tag_offset = 0;
            e->xi_count = (uint32_t)(256 - ne);
        } else {
            e->size = 2; e->stride = 2; e->align = 2; e->tag_bytes = 2; e->tag_offset = 0;
            e->xi_count = (uint32_t)(65536 - ne);
        }
        e->xi_offset = 0;
        e->xi_strategy = 2;
        return;
    }

    if (np == 1) {
        e->kind = CG_ENUM_SINGLE_PAYLOAD;
        CgType pt = e->cases[first_payload_idx].payload_ty;
        uint32_t p_xi = pt.xi_count;
        if ((uint32_t)ne <= p_xi) {
            /* All empty cases fit inside payload's extra inhabitants! */
            e->size = pt.size;
            e->align = pt.align;
            e->stride = (uint32_t)me_align_up(e->size, e->align);
            e->tag_offset = 0;
            e->tag_bytes = 0;
            e->xi_count = p_xi - (uint32_t)ne;
            e->xi_offset = (pt.kind == CG_TY_STRING) ? 8u : 0u;
            e->xi_strategy = (e->xi_count > 0) ? 1 : 0;
        } else {
            /* Need explicit tag byte(s) after payload. */
            uint32_t rem = (uint32_t)ne - p_xi;
            uint32_t tb = (rem <= 255) ? 1u : (rem <= 65535 ? 2u : 4u);
            e->size = pt.size + tb;
            e->align = pt.align;
            e->stride = (uint32_t)me_align_up(e->size, e->align);
            e->tag_offset = pt.size;
            e->tag_bytes = tb;
            e->xi_count = 0;
            e->xi_offset = e->tag_offset;
            e->xi_strategy = 0;
        }
        return;
    }

    /* Multi-payload enum: tag byte(s) appended after max payload size.
     * Matches Swift 6.4.4 layout for non-spare-bit multi-payload enums such as
     * Status { case idle; case count(Int); case error(String); case ratio(Double) }
     * => payload_size=16, align=8, tag_offset=16, tag_bytes=1, size=17, stride=24, xi=252. */
    e->kind = CG_ENUM_MULTI_PAYLOAD;
    uint32_t total_tag_vals = (uint32_t)(np + (ne > 0 ? 1 : 0));
    uint32_t tb = (total_tag_vals <= 255u) ? 1u : (total_tag_vals <= 65535u ? 2u : 4u);
    e->tag_offset = max_psize;
    e->tag_bytes = tb;
    e->size = max_psize + tb;
    e->align = max_palign;
    e->stride = (uint32_t)me_align_up(e->size, e->align);
    if (tb == 1 && total_tag_vals < 256u) {
        e->xi_count = 256u - total_tag_vals;
        e->xi_offset = e->tag_offset;
        e->xi_strategy = 2;
    } else if (tb == 2 && total_tag_vals < 65536u) {
        e->xi_count = 65536u - total_tag_vals;
        e->xi_offset = e->tag_offset;
        e->xi_strategy = 2;
    } else {
        e->xi_count = 0;
        e->xi_offset = 0;
        e->xi_strategy = 0;
    }
}

/* ---- Exact Swift 6.4.4 arm64 ABI layout & call-classification engine ---- */

static uint32_t cg_popcount64(uint64_t x) {
    uint32_t c = 0;
    while (x) { x &= (x - 1u); c++; }
    return c;
}

static uint32_t cg_bits_needed(uint32_t vals) {
    if (vals <= 1u) return 0u;
    uint32_t b = 0;
    uint32_t cap = 1u;
    while (cap < vals && b < 32u) { cap <<= 1; b++; }
    return b;
}

/* Clear the top `k` set bits from a mask (leaving remaining spare bits). */
static uint64_t cg_spare_clear_low_n(uint64_t mask, uint32_t n) {
    while (n > 0 && mask != 0) {
        mask &= (mask - 1u);
        n--;
    }
    return mask;
}

CgAbiLayout cg_abi_layout_of(const CgAbiType *t) {
    CgAbiLayout l;
    memset(&l, 0, sizeof(l));
    if (!t) {
        l.stride = 1; l.align = 1; l.is_empty = true;
        return l;
    }
    switch (t->kind) {
    case CG_ABI_VOID:
        l.stride = 1; l.align = 1; l.is_empty = true;
        break;
    case CG_ABI_BOOL:
        l.size = 1; l.stride = 1; l.align = 1;
        l.xi_count = 254u; l.xi_byte_size = 1;
        l.spare_mask_lo = 0xFEULL; l.spare_bits_count = 7u;
        l.gp_regs = 1;
        break;
    case CG_ABI_INT8:
    case CG_ABI_UINT8:
        l.size = 1; l.stride = 1; l.align = 1;
        l.gp_regs = 1;
        break;
    case CG_ABI_INT16:
    case CG_ABI_UINT16:
        l.size = 2; l.stride = 2; l.align = 2;
        l.gp_regs = 1;
        break;
    case CG_ABI_INT32:
    case CG_ABI_UINT32:
    case CG_ABI_UNICODE_SCALAR:
        l.size = 4; l.stride = 4; l.align = 4;
        l.gp_regs = 1;
        break;
    case CG_ABI_FLOAT:
        l.size = 4; l.stride = 4; l.align = 4;
        l.is_hfa = true; l.hfa_elem_kind = 1; l.hfa_count = 1;
        l.fp_regs = 1;
        break;
    case CG_ABI_INT:
    case CG_ABI_INT64:
    case CG_ABI_UINT:
    case CG_ABI_UINT64:
        l.size = 8; l.stride = 8; l.align = 8;
        l.gp_regs = 1;
        break;
    case CG_ABI_DOUBLE:
    case CG_ABI_CGFLOAT:
        l.size = 8; l.stride = 8; l.align = 8;
        l.is_hfa = true; l.hfa_elem_kind = 2; l.hfa_count = 1;
        l.fp_regs = 1;
        break;
    case CG_ABI_POINTER:
        /* UnsafeRawPointer / UnsafePointer: only NULL (0) is an extra inhabitant. */
        l.size = 8; l.stride = 8; l.align = 8;
        l.xi_count = 1u; l.xi_offset = 0; l.xi_byte_size = 8;
        l.gp_regs = 1;
        break;
    case CG_ABI_CLASS:
        /* Native Swift class ref on Darwin arm64: 7 spare bits
         * (0xF800000000000007 minus bit 63 ObjC tagged-pointer reserve). */
        l.size = 8; l.stride = 8; l.align = 8;
        l.xi_count = 0x7FFFFFFFu; l.xi_offset = 0; l.xi_byte_size = 8;
        l.spare_mask_lo = 0x7800000000000007ULL;
        l.spare_bits_count = cg_popcount64(l.spare_mask_lo);
        l.is_nontrivial = true;
        l.gp_regs = 1;
        break;
    case CG_ABI_ANYOBJECT:
    case CG_ABI_ARRAY:
    case CG_ABI_DICT:
    case CG_ABI_SET:
        l.size = 8; l.stride = 8; l.align = 8;
        l.xi_count = 0x7FFFFFFFu; l.xi_offset = 0; l.xi_byte_size = 8;
        l.is_nontrivial = true;
        l.gp_regs = 1;
        break;
    case CG_ABI_STRING:
        /* Swift String: 16B, bridgeObject at +8 holds xi; 0 multi-payload spare bits. */
        l.size = 16; l.stride = 16; l.align = 8;
        l.xi_count = 0x7FFFFFFFu; l.xi_offset = 8; l.xi_byte_size = 8;
        l.is_nontrivial = true;
        l.has_vwt_bit25 = true;
        l.gp_regs = 2;
        break;
    case CG_ABI_STATIC_STRING:
        l.size = 17; l.stride = 24; l.align = 8;
        l.gp_regs = 3;
        break;
    case CG_ABI_CLOSURE:
        l.size = 16; l.stride = 16; l.align = 8;
        l.xi_count = 0x7FFFFFFFu; l.xi_offset = 0; l.xi_byte_size = 8;
        l.is_nontrivial = true;
        l.gp_regs = 2;
        break;
    case CG_ABI_ANY:
        l.size = 32; l.stride = 32; l.align = 8;
        l.xi_count = 0x7FFFFFFFu; l.xi_offset = 24; l.xi_byte_size = 8;
        l.is_nontrivial = true;
        l.gp_regs = 4;
        break;
    case CG_ABI_PROTO_EXIST:
        l.size = 40; l.stride = 40; l.align = 8;
        l.xi_count = 0x7FFFFFFFu; l.xi_offset = 24; l.xi_byte_size = 8;
        l.is_nontrivial = true;
        l.gp_regs = 5;
        break;
    case CG_ABI_CLASS_EXIST:
        l.size = 16; l.stride = 16; l.align = 8;
        l.xi_count = 0x7FFFFFFFu; l.xi_offset = 0; l.xi_byte_size = 8;
        l.is_nontrivial = true;
        l.gp_regs = 2;
        break;
    case CG_ABI_STRUCT:
    case CG_ABI_ENUM:
        l = t->layout;
        if (l.align == 0) l.align = 1;
        if (l.stride == 0) l.stride = (l.size == 0) ? 1u : (uint32_t)me_align_up(l.size, l.align);
        break;
    }
    return l;
}

CgAbiType cg_abi_type_prim(CgAbiKind kind) {
    CgAbiType t;
    memset(&t, 0, sizeof(t));
    t.kind = kind;
    t.layout = cg_abi_layout_of(&t);
    return t;
}

CgAbiType cg_abi_type_struct_val(const CgAbiLayout *layout) {
    CgAbiType t;
    memset(&t, 0, sizeof(t));
    t.kind = CG_ABI_STRUCT;
    if (layout) t.layout = *layout;
    return t;
}

CgAbiType cg_abi_type_enum_val(const CgAbiLayout *layout) {
    CgAbiType t;
    memset(&t, 0, sizeof(t));
    t.kind = CG_ABI_ENUM;
    if (layout) t.layout = *layout;
    return t;
}

CgAbiType cg_abi_type_resilient(void) {
    CgAbiType t;
    memset(&t, 0, sizeof(t));
    t.kind = CG_ABI_STRUCT;
    t.layout.align = 1;
    t.layout.stride = 0;
    t.layout.is_resilient = true;
    t.layout.resilience = CG_ABI_RESILIENT;
    return t;
}

uint32_t cg_abi_vwt_flags(const CgAbiLayout *l) {
    if (!l) return 0;
    uint32_t align = (l->align > 0) ? l->align : 1u;
    uint32_t flags = (align - 1u) & CG_ABI_VWT_ALIGN_MASK;
    if (l->is_resilient) {
        flags |= CG_ABI_VWT_INCOMPLETE | CG_ABI_VWT_NON_INLINE;
        if (l->is_nontrivial) flags |= CG_ABI_VWT_NON_POD;
        if (l->is_enum) flags |= CG_ABI_VWT_HAS_ENUM_WITNESSES;
        return flags;
    }
    if (l->is_nontrivial) flags |= CG_ABI_VWT_NON_POD;
    /* Darwin arm64 inline value buffer size is 24 bytes (3 pointers). */
    if (l->size > 24u || l->is_non_bitwise_takable) flags |= CG_ABI_VWT_NON_INLINE;
    if (l->is_non_bitwise_takable) flags |= CG_ABI_VWT_NON_BITWISE_TAKABLE;
    if (l->is_enum) flags |= CG_ABI_VWT_HAS_ENUM_WITNESSES;
    if (l->has_vwt_bit25) flags |= CG_ABI_VWT_NON_TRIVIAL_BORROW;
    return flags;
}

void cg_abi_layout_tuple(CgAbiType *elems, int nelems, CgAbiLayout *out) {
    cg_abi_layout_struct(elems, nelems, out);
}

void cg_abi_layout_struct(CgAbiType *fields, int nfields, CgAbiLayout *out) {
    memset(out, 0, sizeof(*out));
    uint32_t off = 0;
    uint32_t max_align = 1;
    bool nontrivial = false;
    bool has_bit25 = false;
    bool non_bt = false;
    bool resilient = false;
    uint32_t best_xi = 0, best_xi_off = 0, best_xi_bsz = 0;
    uint64_t spare_lo = 0;
    bool all_hfa = false;
    uint8_t hfa_kind = 0;
    uint32_t hfa_total = 0;
    uint32_t gp = 0, fp = 0;
    bool hfa_ok = true;

    for (int i = 0; i < nfields; i++) {
        CgAbiLayout fl = cg_abi_layout_of(&fields[i]);
        fields[i].layout = fl;
        if (fl.is_resilient) resilient = true;
        uint32_t a = fl.align ? fl.align : 1u;
        off = (uint32_t)me_align_up(off, a);
        fields[i].offset = off;
        if (fl.size > 0u && fl.size <= 8u && off + fl.size <= 8u) {
            spare_lo |= (fl.spare_mask_lo << (off * 8u));
        }
        off += fl.size;
        if (a > max_align) max_align = a;
        if (fl.is_nontrivial) nontrivial = true;
        if (fl.has_vwt_bit25) has_bit25 = true;
        if (fl.is_non_bitwise_takable) non_bt = true;
        if (fl.xi_count > best_xi) {
            best_xi = fl.xi_count;
            best_xi_off = fields[i].offset + fl.xi_offset;
            best_xi_bsz = fl.xi_byte_size;
        }
        gp += fl.gp_regs;
        fp += fl.fp_regs;
        if (hfa_ok) {
            if (fl.is_empty || fl.size == 0) {
                /* Empty fields do not disqualify an HFA. */
            } else if (!fl.is_hfa) {
                hfa_ok = false;
            } else if (hfa_kind == 0) {
                hfa_kind = fl.hfa_elem_kind;
                hfa_total += fl.hfa_count;
                all_hfa = true;
            } else if (fl.hfa_elem_kind != hfa_kind) {
                hfa_ok = false;
            } else {
                hfa_total += fl.hfa_count;
            }
        }
    }

    out->size = off;
    out->align = max_align;
    out->stride = (off == 0) ? 1u : (uint32_t)me_align_up(off, max_align);
    out->is_empty = (off == 0 && !resilient);
    out->is_nontrivial = nontrivial;
    out->has_vwt_bit25 = has_bit25;
    out->is_non_bitwise_takable = non_bt;
    out->is_resilient = resilient;
    out->resilience = resilient ? CG_ABI_RESILIENT : CG_ABI_FIXED;
    out->xi_count = resilient ? 0u : best_xi;
    out->xi_offset = best_xi_off;
    out->xi_byte_size = best_xi_bsz;
    if (!resilient && off <= 8u) {
        out->spare_mask_lo = spare_lo;
        out->spare_bits_count = cg_popcount64(spare_lo);
    }
    uint32_t elem_sz = (hfa_kind == 1) ? 4u : (hfa_kind == 2 ? 8u : 0u);
    if (!resilient && hfa_ok && all_hfa && hfa_kind != 0 && hfa_total >= 1u && hfa_total <= 4u &&
        off == hfa_total * elem_sz) {
        out->is_hfa = true;
        out->hfa_elem_kind = hfa_kind;
        out->hfa_count = (uint8_t)hfa_total;
    }
    out->gp_regs = (gp > 255u) ? 255u : (uint8_t)gp;
    out->fp_regs = (fp > 255u) ? 255u : (uint8_t)fp;
}

void cg_abi_layout_enum(const CgAbiEnumCase *cases, int ncases, CgAbiLayout *out) {
    memset(out, 0, sizeof(*out));
    out->is_enum = true;
    int np = 0, ne = 0;
    uint32_t max_psize = 0, max_palign = 1;
    bool nontrivial = false;
    bool has_bit25 = false;
    bool non_bt = false;
    bool resilient = false;
    int first_payload_idx = -1;
    uint64_t common_spare = 0xFFFFFFFFFFFFFFFFULL;
    bool have_spare = true;

    for (int i = 0; i < ncases; i++) {
        if (!cases[i].has_payload) {
            ne++;
            continue;
        }
        CgAbiLayout pl = cg_abi_layout_of(&cases[i].payload);
        if (pl.is_resilient) resilient = true;
        if (first_payload_idx < 0) first_payload_idx = i;
        np++;
        if (pl.size > max_psize) max_psize = pl.size;
        if (pl.align > max_palign) max_palign = pl.align;
        if (pl.is_nontrivial) nontrivial = true;
        if (pl.has_vwt_bit25) has_bit25 = true;
        if (pl.is_non_bitwise_takable) non_bt = true;
        if (pl.size > 0 && pl.size <= 8u && pl.spare_bits_count > 0) {
            common_spare &= pl.spare_mask_lo;
        } else {
            have_spare = false;
            common_spare = 0;
        }
    }

    out->payload_size = max_psize;
    out->payload_align = max_palign;
    out->is_nontrivial = nontrivial;
    out->has_vwt_bit25 = has_bit25;
    out->is_non_bitwise_takable = non_bt;
    out->is_resilient = resilient;
    out->resilience = resilient ? CG_ABI_RESILIENT : CG_ABI_FIXED;

    if (resilient) {
        out->align = max_palign;
        return;
    }

    if (np == 0) {
        if (ne <= 1) {
            out->size = 0; out->stride = 1; out->align = 1;
            out->is_empty = true;
        } else if (ne <= 256) {
            out->size = 1; out->stride = 1; out->align = 1;
            out->tag_bytes = 1; out->tag_offset = 0;
            out->xi_count = (uint32_t)(256 - ne);
            out->xi_byte_size = 1;
            uint32_t used_bits = cg_bits_needed((uint32_t)ne);
            uint64_t used_mask = (used_bits >= 8u) ? 0xFFULL : ((1ULL << used_bits) - 1ULL);
            out->spare_mask_lo = 0xFFULL & ~used_mask;
            out->spare_bits_count = cg_popcount64(out->spare_mask_lo);
            out->gp_regs = 1;
        } else {
            out->size = 2; out->stride = 2; out->align = 2;
            out->tag_bytes = 2; out->tag_offset = 0;
            out->xi_count = (uint32_t)(65536 - ne);
            out->xi_byte_size = 2;
            uint32_t used_bits = cg_bits_needed((uint32_t)ne);
            uint64_t used_mask = (used_bits >= 16u) ? 0xFFFFULL : ((1ULL << used_bits) - 1ULL);
            out->spare_mask_lo = 0xFFFFULL & ~used_mask;
            out->spare_bits_count = cg_popcount64(out->spare_mask_lo);
            out->gp_regs = 1;
        }
        return;
    }

    if (np == 1) {
        out->is_single_payload_enum = true;
        CgAbiLayout pl = cg_abi_layout_of(&cases[first_payload_idx].payload);
        uint32_t p_xi = pl.xi_count;
        if ((uint32_t)ne <= p_xi) {
            out->size = pl.size;
            out->align = pl.align ? pl.align : 1u;
            out->stride = (out->size == 0) ? 1u : (uint32_t)me_align_up(out->size, out->align);
            out->tag_offset = 0;
            out->tag_bytes = 0;
            out->xi_count = p_xi - (uint32_t)ne;
            out->xi_offset = pl.xi_offset;
            out->xi_byte_size = pl.xi_byte_size;
            out->gp_regs = pl.gp_regs;
            out->fp_regs = pl.fp_regs;
            out->is_hfa = pl.is_hfa;
            out->hfa_elem_kind = pl.hfa_elem_kind;
            out->hfa_count = pl.hfa_count;
        } else {
            /* Swift 6.4.4 SinglePayloadEnumImpl: extra tag byte(s) appended, xi=0. */
            uint32_t rem = (uint32_t)ne - p_xi;
            uint32_t tb = (rem <= 255u) ? 1u : (rem <= 65535u ? 2u : 4u);
            out->size = pl.size + tb;
            out->align = pl.align ? pl.align : 1u;
            out->stride = (uint32_t)me_align_up(out->size, out->align);
            out->tag_offset = pl.size;
            out->tag_bytes = tb;
            out->xi_count = 0;
            out->gp_regs = (uint8_t)(pl.gp_regs + 1u);
            out->fp_regs = pl.fp_regs;
        }
        return;
    }

    /* Multi-payload enum. */
    out->is_multi_payload_enum = true;
    uint32_t avail_bits = (have_spare && max_psize <= 8u) ? cg_popcount64(common_spare) : 0u;

    /* Case A: all payloads share enough spare bits (exact Swift 6.4.4 formula verified vs live VWT):
     *   non_spare_bits = max_psize * 8 - avail_bits
     *   empty_per_tag  = 2 ^ non_spare_bits
     *   empty_tags     = ceil(ne / empty_per_tag)
     *   total_tags     = np + empty_tags
     *   xi_count       = 2 ^ avail_bits - total_tags
     */
    if (have_spare && max_psize <= 8u && avail_bits > 0u) {
        uint32_t non_spare_bits = max_psize * 8u - avail_bits;
        uint64_t empty_per_tag = (non_spare_bits >= 32u) ? (1ULL << 32) : (1ULL << non_spare_bits);
        uint32_t empty_tags = (ne == 0) ? 0u : (uint32_t)(((uint64_t)ne + empty_per_tag - 1u) / empty_per_tag);
        uint32_t total_tags = (uint32_t)np + empty_tags;
        uint32_t needed_bits = cg_bits_needed(total_tags);
        if (needed_bits <= avail_bits) {
            out->size = max_psize;
            out->align = max_palign;
            out->stride = (uint32_t)me_align_up(out->size, out->align);
            out->tag_offset = 0;
            out->tag_bytes = 0;
            uint32_t rem_bits = avail_bits - needed_bits;
            out->spare_mask_lo = cg_spare_clear_low_n(common_spare, needed_bits);
            out->spare_bits_count = rem_bits;
            uint64_t total_space = (avail_bits >= 31u) ? 0x7FFFFFFFULL : (1ULL << avail_bits);
            out->xi_count = (total_space > total_tags) ? (uint32_t)(total_space - total_tags) : 0u;
            out->xi_byte_size = (max_psize >= 8u) ? 8u : max_psize;
            out->gp_regs = (uint8_t)((out->size + 7u) / 8u);
            return;
        }
    }

    /* Case B: explicit trailing tag byte(s). */
    uint32_t total_tag_vals = (uint32_t)(np + (ne > 0 ? 1 : 0));
    uint32_t tb = (total_tag_vals <= 255u) ? 1u : (total_tag_vals <= 65535u ? 2u : 4u);
    out->tag_offset = max_psize;
    out->tag_bytes = tb;
    out->size = max_psize + tb;
    out->align = max_palign;
    out->stride = (uint32_t)me_align_up(out->size, out->align);
    if (tb == 1u && total_tag_vals < 256u) {
        out->xi_count = 256u - total_tag_vals;
        out->xi_offset = out->tag_offset;
        out->xi_byte_size = 1;
    } else if (tb == 2u && total_tag_vals < 65536u) {
        out->xi_count = 65536u - total_tag_vals;
        out->xi_offset = out->tag_offset;
        out->xi_byte_size = 2;
    }
    out->gp_regs = (uint8_t)((max_psize + 7u) / 8u + 1u);
}

void cg_abi_layout_optional(const CgAbiType *wrapped, CgAbiLayout *out) {
    CgAbiEnumCase cases[2];
    cases[0].has_payload = true;
    cases[0].payload = wrapped ? *wrapped : cg_abi_type_prim(CG_ABI_VOID);
    cases[1].has_payload = false;
    memset(&cases[1].payload, 0, sizeof(cases[1].payload));
    cg_abi_layout_enum(cases, 2, out);
}

void cg_abi_layout_existential(int num_protocols, bool is_class_constrained,
                               bool is_error, CgAbiLayout *out) {
    memset(out, 0, sizeof(*out));
    if (num_protocols < 0) num_protocols = 0;
    if (is_error) {
        /* Error existential box is a single ARC pointer (8B / 8A). */
        out->size = 8;
        out->stride = 8;
        out->align = 8;
        out->xi_count = 0x7FFFFFFFu;
        out->xi_offset = 0;
        out->xi_byte_size = 8;
        out->is_nontrivial = true;
        out->gp_regs = 1;
        return;
    }
    if (is_class_constrained) {
        uint32_t words = (uint32_t)(1 + num_protocols);
        out->size = words * 8u;
        out->stride = out->size;
        out->align = 8;
        out->xi_count = 0x7FFFFFFFu;
        out->xi_offset = 0;
        out->xi_byte_size = 8;
        out->is_nontrivial = true;
        out->gp_regs = (words > 255u) ? 255u : (uint8_t)words;
        return;
    }
    uint32_t sz = 32u + (uint32_t)num_protocols * 8u;
    uint32_t words = sz / 8u;
    out->size = sz;
    out->stride = sz;
    out->align = 8;
    out->xi_count = 0x7FFFFFFFu;
    out->xi_offset = 24;
    out->xi_byte_size = 8;
    out->is_nontrivial = true;
    out->gp_regs = (words > 255u) ? 255u : (uint8_t)words;
}

static bool cg_abi_type_is_indirect(const CgAbiLayout *l) {
    if (l->is_resilient) return true;
    if (l->is_empty || l->size == 0) return false;
    if (l->size > 32u) return true;
    return ((uint32_t)l->gp_regs + (uint32_t)l->fp_regs) > 4u;
}

bool cg_abi_classify_call_v6(const CgAbiType *ret_ty,
                             bool is_sending_ret, bool is_opaque_ret,
                             const CgAbiParamDesc *params,
                             const CgAbiOwnership *param_ownerships,
                             int nparams,
                             CgAbiErrorKind err_kind, const CgAbiType *error_ty,
                             bool is_async,
                             CgAbiCallClass *out) {
    if (!out || nparams < 0 || nparams > CG_MAX_PARAMS) return false;
    memset(out, 0, sizeof(*out));
    /* throws(Never) (empty concrete error type) erases to non-throwing. */
    if (err_kind == CG_ERR_TYPED_DIRECT && error_ty) {
        CgAbiLayout el = cg_abi_layout_of(error_ty);
        if (el.is_empty && !el.is_resilient) {
            err_kind = CG_ERR_NONE;
        } else if (el.is_resilient) {
            err_kind = CG_ERR_TYPED_INDIRECT;
        }
    }
    bool is_throwing = (err_kind != CG_ERR_NONE);
    out->error_kind = err_kind;
    out->is_typed_throws = (err_kind == CG_ERR_TYPED_DIRECT || err_kind == CG_ERR_TYPED_INDIRECT);
    out->is_error_indirect = (err_kind == CG_ERR_TYPED_INDIRECT);
    out->is_sending_ret = is_sending_ret;
    out->has_opaque_ret = is_opaque_ret;
    out->is_async = is_async;
    out->has_async_x22 = is_async;
    out->has_swifterror = is_throwing;
    out->self_reg = 0xFFu;
    out->error_reg = 0xFFu;
    out->async_reg = 0xFFu;
    if (is_throwing) {
        out->error_loc.loc = CG_LOC_ERROR_X21;
        out->error_loc.reg_idx = 21;
        out->error_loc.is_indirect = true;
        out->error_loc.is_indirect_error = out->is_error_indirect;
        out->error_loc.size = 8;
        out->error_loc.align = 8;
        out->error_reg = 21;
    }
    if (is_async) {
        out->async_loc.loc = CG_LOC_ASYNC_X22;
        out->async_loc.reg_idx = 22;
        out->async_loc.is_indirect = true;
        out->async_loc.size = 8;
        out->async_loc.align = 8;
        out->async_reg = 22;
    }

    /* Classify return value (sret in x8, or direct in x0..x3 / v0..v3). */
    CgAbiLayout rl = cg_abi_layout_of(ret_ty);
    if (rl.is_resilient) out->is_resilient_sig = true;
    out->ret.size = rl.size;
    out->ret.align = rl.align;
    out->ret.is_sending = is_sending_ret;
    if (!rl.is_resilient && (rl.is_empty || rl.size == 0)) {
        out->ret.loc = CG_LOC_NONE;
    } else if (cg_abi_type_is_indirect(&rl)) {
        out->ret.loc = CG_LOC_INDIRECT_SRET;
        out->ret.reg_idx = 8; /* x8 */
        out->ret.is_indirect = true;
        out->has_sret = true;
    } else if (rl.is_hfa) {
        out->ret.loc = CG_LOC_DIRECT_FP;
        out->ret.reg_idx = 0;
        out->ret.fp_reg_idx = 0;
        out->ret.fp_count = rl.hfa_count;
        out->ret.hfa_elem_kind = rl.hfa_elem_kind;
        out->ret.hfa_count = rl.hfa_count;
    } else if (rl.gp_regs > 0 && rl.fp_regs == 0) {
        out->ret.loc = CG_LOC_DIRECT_GP;
        out->ret.reg_idx = 0;
        out->ret.gp_count = rl.gp_regs;
    } else if (rl.fp_regs > 0 && rl.gp_regs == 0) {
        out->ret.loc = CG_LOC_DIRECT_FP;
        out->ret.reg_idx = 0;
        out->ret.fp_reg_idx = 0;
        out->ret.fp_count = rl.fp_regs;
    } else {
        out->ret.loc = CG_LOC_DIRECT_MIXED;
        out->ret.reg_idx = 0;
        out->ret.fp_reg_idx = 0;
        out->ret.gp_count = rl.gp_regs;
        out->ret.fp_count = rl.fp_regs;
    }

    uint8_t next_gp = 0;
    uint8_t next_fp = 0;
    uint32_t stack_off = 0;
    out->nparams = nparams;

    for (int i = 0; i < nparams; i++) {
        const CgAbiParamDesc *pd = &params[i];
        CgAbiArgLoc *al = &out->params[i];
        CgAbiLayout pl = cg_abi_layout_of(&pd->type);
        if (pl.is_resilient) out->is_resilient_sig = true;
        al->size = pl.size;
        al->align = pl.align;
        CgAbiOwnership ow = param_ownerships ? param_ownerships[i] : CG_OWN_DEFAULT;
        bool is_inout = pd->is_inout || (ow == CG_OWN_INOUT);
        al->is_inout = is_inout;
        al->ownership = ow;
        if (is_inout && al->ownership == CG_OWN_DEFAULT) {
            al->ownership = CG_OWN_INOUT;
        }
        al->is_sending = (ow == CG_OWN_SENDING);

        /* Swift ABI: self parameter (mutating, large, class, or method self) goes in x20. */
        if (pd->is_self) {
            al->loc = CG_LOC_SELF_X20;
            al->reg_idx = 20;
            al->is_indirect = pd->is_mutating_self || is_inout || cg_abi_type_is_indirect(&pl);
            out->has_self_x20 = true;
            out->self_reg = 20;
            continue;
        }

        if (!pl.is_resilient && (pl.is_empty || pl.size == 0)) {
            if (!is_inout) {
                al->loc = CG_LOC_NONE;
                continue;
            }
        }

        bool indirect = is_inout || cg_abi_type_is_indirect(&pl);
        if (indirect) {
            al->is_indirect = true;
            if (next_gp < 8u) {
                al->loc = CG_LOC_INDIRECT_PTR;
                al->reg_idx = next_gp++;
                al->gp_count = 1;
            } else {
                stack_off = (uint32_t)me_align_up(stack_off, 8u);
                al->loc = CG_LOC_STACK;
                al->stack_offset = stack_off;
                stack_off += 8u;
            }
            continue;
        }

        if (pl.is_hfa) {
            if (next_fp + pl.hfa_count <= 8u) {
                al->loc = CG_LOC_DIRECT_FP;
                al->reg_idx = next_fp;
                al->fp_reg_idx = next_fp;
                al->fp_count = pl.hfa_count;
                al->hfa_elem_kind = pl.hfa_elem_kind;
                al->hfa_count = pl.hfa_count;
                next_fp = (uint8_t)(next_fp + pl.hfa_count);
            } else {
                uint32_t a = (pl.align > 8u) ? pl.align : 8u;
                stack_off = (uint32_t)me_align_up(stack_off, a);
                al->loc = CG_LOC_STACK;
                al->stack_offset = stack_off;
                stack_off += (uint32_t)me_align_up(pl.size, 8u);
            }
            continue;
        }

        if (next_gp + pl.gp_regs <= 8u && next_fp + pl.fp_regs <= 8u) {
            if (pl.gp_regs > 0 && pl.fp_regs == 0) {
                al->loc = CG_LOC_DIRECT_GP;
                al->reg_idx = next_gp;
                al->gp_count = pl.gp_regs;
            } else if (pl.fp_regs > 0 && pl.gp_regs == 0) {
                al->loc = CG_LOC_DIRECT_FP;
                al->reg_idx = next_fp;
                al->fp_reg_idx = next_fp;
                al->fp_count = pl.fp_regs;
            } else {
                al->loc = CG_LOC_DIRECT_MIXED;
                al->reg_idx = next_gp;
                al->fp_reg_idx = next_fp;
                al->gp_count = pl.gp_regs;
                al->fp_count = pl.fp_regs;
            }
            next_gp = (uint8_t)(next_gp + pl.gp_regs);
            next_fp = (uint8_t)(next_fp + pl.fp_regs);
        } else {
            uint32_t a = (pl.align > 8u) ? pl.align : 8u;
            stack_off = (uint32_t)me_align_up(stack_off, a);
            al->loc = CG_LOC_STACK;
            al->stack_offset = stack_off;
            stack_off += (uint32_t)me_align_up(pl.size, 8u);
        }
    }

    /* Generic typed throws (@error_indirect E) passes an indirect error-out pointer after params. */
    if (out->is_error_indirect) {
        out->indirect_error_loc.is_indirect = true;
        out->indirect_error_loc.is_indirect_error = true;
        out->indirect_error_loc.size = 8;
        out->indirect_error_loc.align = 8;
        if (next_gp < 8u) {
            out->indirect_error_loc.loc = CG_LOC_INDIRECT_PTR;
            out->indirect_error_loc.reg_idx = next_gp++;
            out->indirect_error_loc.gp_count = 1;
        } else {
            stack_off = (uint32_t)me_align_up(stack_off, 8u);
            out->indirect_error_loc.loc = CG_LOC_STACK;
            out->indirect_error_loc.stack_offset = stack_off;
            stack_off += 8u;
        }
    }

    out->gp_used = next_gp;
    out->fp_used = next_fp;
    out->stack_bytes = stack_off;
    return true;
}

bool cg_abi_classify_call(const CgAbiType *ret_ty,
                          const CgAbiParamDesc *params, int nparams,
                          bool is_throwing, bool is_async,
                          CgAbiCallClass *out) {
    return cg_abi_classify_call_v6(ret_ty, false, false, params, NULL, nparams,
                                   is_throwing ? CG_ERR_UNTYPED : CG_ERR_NONE,
                                   NULL, is_async, out);
}

void cg_mod_init(CgModule *mod, const char *module_name) {
    memset(mod, 0, sizeof(*mod));
    mod->module_name = module_name;
    me_init(&mod->me);
    mod->me.subsections_via_symbols = true;

    MeBuilder *m = &mod->me;
    mod->secs.text           = me_sec(m, "__TEXT", "__text",            2, S_REGULAR | S_ATTR_PURE_INSTRUCTIONS | S_ATTR_SOME_INSTRUCTIONS);
    mod->secs.data           = me_sec(m, "__DATA", "__data",            3, S_REGULAR);
    mod->secs.bss            = me_sec(m, "__DATA", "__bss",             4, S_ZEROFILL);
    mod->secs.text_const     = me_sec(m, "__TEXT", "__const",           2, S_REGULAR);
    mod->secs.constg_swiftt  = me_sec(m, "__TEXT", "__constg_swiftt",   2, S_REGULAR);
    mod->secs.data_const     = me_sec(m, "__DATA", "__const",           3, S_REGULAR);
    mod->secs.typeref        = me_sec(m, "__TEXT", "__swift5_typeref",  1, S_REGULAR);
    mod->secs.reflstr        = me_sec(m, "__TEXT", "__swift5_reflstr",  0, S_REGULAR);
    mod->secs.fieldmd        = me_sec(m, "__TEXT", "__swift5_fieldmd",  2, S_REGULAR);
    mod->secs.builtin        = me_sec(m, "__TEXT", "__swift5_builtin",  2, S_REGULAR);
    mod->secs.mpenum         = me_sec(m, "__TEXT", "__swift5_mpenum",   2, S_REGULAR);
    mod->secs.proto          = me_sec(m, "__TEXT", "__swift5_proto",    2, S_REGULAR | S_ATTR_NO_DEAD_STRIP);
    mod->secs.types          = me_sec(m, "__TEXT", "__swift5_types",    2, S_REGULAR);
    mod->secs.cstring        = me_sec(m, "__TEXT", "__cstring",         0, S_CSTRING_LITERALS);
    mod->secs.objc_imageinfo = me_sec(m, "__DATA", "__objc_imageinfo",  0, S_REGULAR | S_ATTR_NO_DEAD_STRIP);
}

void cg_mod_free(CgModule *mod) {
    me_free(&mod->me);
    memset(mod, 0, sizeof(*mod));
}

void cg_mod_ensure_header(CgModule *mod) {
    if (mod->header_emitted) return;
    mod->header_emitted = true;
    MeBuilder *m = &mod->me;

    /* Module context descriptor: _$s<mod>MXM */
    char mod_str_sym[128];
    snprintf(mod_str_sym, sizeof(mod_str_sym), "l_.str.%zu.%s", strlen(mod->module_name), mod->module_name);
    if (me_find_sym(m, mod_str_sym) < 0) {
        me_def_here(m, mod_str_sym, mod->secs.text_const, false, false, false);
        me_emit_cstr(m, mod->secs.text_const, mod->module_name);
    }

    char mxm_sym[CG_SYM_CAP];
    snprintf(mxm_sym, sizeof(mxm_sym), "_$s%zu%sMXM", strlen(mod->module_name), mod->module_name);
    if (me_find_sym(m, mxm_sym) < 0) {
        me_align(m, mod->secs.constg_swiftt, 2);
        me_def_here(m, mxm_sym, mod->secs.constg_swiftt, true, true, true);
        me_emit_u32(m, mod->secs.constg_swiftt, 0); /* ContextDescriptorFlags::Module */
        me_emit_u32(m, mod->secs.constg_swiftt, 0); /* Parent = 0 */
        me_emit_rel32(m, mod->secs.constg_swiftt, mod_str_sym, mxm_sym, -8);
    }

    /* ___swift_reflection_version = 3 */
    if (me_find_sym(m, "___swift_reflection_version") < 0) {
        me_align(m, mod->secs.text_const, 1);
        me_def_here(m, "___swift_reflection_version", mod->secs.text_const, true, true, true);
        me_emit_u16(m, mod->secs.text_const, 3);
    }

    /* __DATA,__objc_imageinfo matching Swift 6.4.4 ABI (version 0, Swift 6 flags 0x06040740) */
    if (mod->secs.objc_imageinfo >= 0 && m->secs[mod->secs.objc_imageinfo].len == 0) {
        me_emit_u32(m, mod->secs.objc_imageinfo, 0);
        me_emit_u32(m, mod->secs.objc_imageinfo, 100927296u);
    }
}

int cg_mod_add_struct(CgModule *mod, const CgStructDesc *desc) {
    if (mod->nstructs >= CG_MAX_TYPES) return -1;
    int idx = mod->nstructs++;
    mod->structs[idx] = *desc;
    cg_struct_compute_layout(mod, &mod->structs[idx]);
    return idx;
}

int cg_mod_add_enum(CgModule *mod, const CgEnumDesc *desc) {
    if (mod->nenums >= CG_MAX_TYPES) return -1;
    int idx = mod->nenums++;
    mod->enums[idx] = *desc;
    cg_enum_compute_layout(mod, &mod->enums[idx]);
    return idx;
}

int cg_mod_find_struct(const CgModule *mod, const char *name) {
    for (int i = 0; i < mod->nstructs; i++) {
        if (strcmp(mod->structs[i].name, name) == 0) return i;
    }
    return -1;
}

int cg_mod_find_enum(const CgModule *mod, const char *name) {
    for (int i = 0; i < mod->nenums; i++) {
        if (strcmp(mod->enums[i].name, name) == 0) return i;
    }
    return -1;
}

bool cg_mod_write_obj(CgModule *mod, const char *path, CgPlatform plat) {
    cg_mod_ensure_header(mod);
    bool is_ios = (plat == CG_PLAT_IOS || plat == CG_PLAT_IOS_SIM);
    uint32_t minos = is_ios ? 0x00110000u : 0x000E0000u; /* iOS 17.0 / macOS 14.0 */
    uint32_t sdk   = is_ios ? 0x001B0300u : 0x001B0000u; /* 27.3 / 27.0 */
    return me_write_obj_plat(&mod->me, path, (uint32_t)plat, minos, sdk);
}

/* ---- Mangling ---- */

bool cg_mangle_module_prefix(char *buf, size_t cap, const char *mod) {
    int w = snprintf(buf, cap, "_$s%zu%s", strlen(mod), mod);
    return w > 0 && (size_t)w < cap;
}

bool cg_mangle_type_nominal(char *buf, size_t cap, const char *mod, const char *name, char kind_ch, const char *suffix) {
    SmWordTable wt;
    sm_init(&wt);
    size_t pos = 0;
    int w = snprintf(buf, cap, "_$s");
    if (w < 0 || (size_t)w >= cap) return false;
    pos = (size_t)w;
    if (!sm_append_ident(buf, cap, &pos, &wt, mod)) return false;
    if (!sm_append_ident(buf, cap, &pos, &wt, name)) return false;
    if (pos + 2 >= cap) return false;
    buf[pos++] = kind_ch;
    if (suffix && *suffix) {
        size_t sl = strlen(suffix);
        if (pos + sl >= cap) return false;
        memcpy(buf + pos, suffix, sl);
        pos += sl;
    }
    buf[pos] = '\0';
    return true;
}

bool cg_mangle_type_code(char *buf, size_t cap, size_t *pos, SmWordTable *wt, CgType t, const char *mod) {
    const char *code = NULL;
    switch (t.kind) {
    case CG_TY_VOID:    code = "y";  break;
    case CG_TY_INT:     code = "Si"; break;
    case CG_TY_DOUBLE:  code = "Sd"; break;
    case CG_TY_CGFLOAT: code = "12CoreGraphics7CGFloatV"; break;
    case CG_TY_BOOL:    code = "Sb"; break;
    case CG_TY_STRING:  code = "SS"; break;
    case CG_TY_STRUCT:
    case CG_TY_ENUM: {
        if (!sm_append_ident(buf, cap, pos, wt, mod)) return false;
        if (!sm_append_ident(buf, cap, pos, wt, t.name)) return false;
        if (*pos + 1 >= cap) return false;
        buf[(*pos)++] = (t.kind == CG_TY_STRUCT) ? 'V' : 'O';
        buf[*pos] = '\0';
        return true;
    }
    }
    size_t cl = strlen(code);
    if (*pos + cl >= cap) return false;
    memcpy(buf + *pos, code, cl);
    *pos += cl;
    buf[*pos] = '\0';
    return true;
}

bool cg_mangle_symbolic_type(char *buf, size_t cap, CgType t) {
    const char *s = NULL;
    switch (t.kind) {
    case CG_TY_INT:     s = "Si"; break;
    case CG_TY_DOUBLE:  s = "Sd"; break;
    case CG_TY_CGFLOAT: s = "Sd"; break;
    case CG_TY_BOOL:    s = "Sb"; break;
    case CG_TY_STRING:  s = "SS"; break;
    default: return false;
    }
    size_t l = strlen(s);
    if (l >= cap) return false;
    memcpy(buf, s, l + 1);
    return true;
}

const char *cg_stdlib_metadata_sym(CgType t) {
    switch (t.kind) {
    case CG_TY_INT:     return "_$sSiN";
    case CG_TY_DOUBLE:  return "_$sSdN";
    case CG_TY_CGFLOAT: return "_$sSdN";
    case CG_TY_BOOL:    return "_$sSbN";
    case CG_TY_STRING:  return "_$sSSN";
    default: return NULL;
    }
}

const char *cg_stdlib_hashable_wp_sym(CgType t) {
    switch (t.kind) {
    case CG_TY_INT:     return "_$sSiSHsWP";
    case CG_TY_DOUBLE:  return "_$sSdSHsWP";
    case CG_TY_CGFLOAT: return "_$sSdSHsWP";
    case CG_TY_BOOL:    return "_$sSbSHsWP";
    case CG_TY_STRING:  return "_$sSSSHsWP";
    default: return NULL;
    }
}

/* ---- Mach-O / arm64 ABI emission helpers ---- */

size_t cg_emit_got_load_x(MeBuilder *m, int si, int rt, const char *sym_name) {
    int sym = me_undef(m, sym_name);
    size_t off = me_emit_u32(m, si, 0x90000000u | (uint32_t)rt); /* adrp rt, sym@GOTPAGE */
    me_add_reloc(m, si, (uint32_t)off, sym, 1, 2, 1, ARM64_RELOC_GOT_LOAD_PAGE21);
    size_t off2 = me_emit_u32(m, si, 0xF9400000u | ((uint32_t)rt << 5) | (uint32_t)rt); /* ldr rt, [rt, sym@GOTPAGEOFF] */
    me_add_reloc(m, si, (uint32_t)off2, sym, 0, 2, 1, ARM64_RELOC_GOT_LOAD_PAGEOFF12);
    return off;
}

void cg_emit_got_slot(CgModule *mod, const char *target_sym, char *out_slot_sym, size_t cap) {
    snprintf(out_slot_sym, cap, "l_got.%s", target_sym + 1); /* strip leading '_' */
    if (me_find_sym(&mod->me, out_slot_sym) >= 0) return;
    me_align(&mod->me, mod->secs.data_const, 3);
    me_def_here(&mod->me, out_slot_sym, mod->secs.data_const, false, false, false);
    me_emit_ptr(&mod->me, mod->secs.data_const, target_sym);
}

void cg_emit_align_text(CgModule *mod) {
    me_align(&mod->me, mod->secs.text, 2);
}

void cg_emit_noop_void(CgModule *mod) {
    if (me_find_sym(&mod->me, "___swift_noop_void_return") >= 0) return;
    cg_emit_align_text(mod);
    me_def_here(&mod->me, "___swift_noop_void_return", mod->secs.text, true, true, true);
    me_emit_u32(&mod->me, mod->secs.text, 0xD65F03C0u); /* ret */
}

void cg_emit_memcpy_helper(CgModule *mod, uint32_t size, uint32_t align, char *out_sym, size_t cap) {
    snprintf(out_sym, cap, "___swift_memcpy%u_%u", size, align);
    if (me_find_sym(&mod->me, out_sym) >= 0) return;
    cg_emit_align_text(mod);
    me_def_here(&mod->me, out_sym, mod->secs.text, true, true, true);
    MeBuilder *m = &mod->me;
    int t = mod->secs.text;
    uint32_t off = 0;
    while (off + 16 <= size && align >= 8) {
        /* ldr q0, [x1, #off]; str q0, [x0, #off] */
        me_emit_u32(m, t, 0x3DC00000u | ((off / 16u) << 10) | (1u << 5) | 0u);
        me_emit_u32(m, t, 0x3D800000u | ((off / 16u) << 10) | (0u << 5) | 0u);
        off += 16;
    }
    while (off + 8 <= size && align >= 8) {
        me_emit_u32(m, t, me_ldr_x_imm(8, 1, off));
        me_emit_u32(m, t, me_str_x_imm(8, 0, off));
        off += 8;
    }
    while (off + 4 <= size && align >= 4) {
        me_emit_u32(m, t, me_ldrw_imm(8, 1, off));
        me_emit_u32(m, t, me_strw_imm(8, 0, off));
        off += 4;
    }
    while (off + 2 <= size && align >= 2) {
        me_emit_u32(m, t, me_ldrh_imm(8, 1, off));
        me_emit_u32(m, t, me_strh_imm(8, 0, off));
        off += 2;
    }
    while (off < size) {
        me_emit_u32(m, t, me_ldrb_imm(8, 1, off));
        me_emit_u32(m, t, me_strb_imm(8, 0, off));
        off += 1;
    }
    me_emit_u32(m, t, 0xD65F03C0u); /* ret */
}

void cg_emit_symbolic_type(CgModule *mod, CgType t, const char *mod_name, char *out_sym, size_t cap) {
    char code[64];
    if (cg_mangle_symbolic_type(code, sizeof(code), t)) {
        snprintf(out_sym, cap, "_symbolic %s", code);
        if (me_find_sym(&mod->me, out_sym) >= 0) return;
        me_align(&mod->me, mod->secs.typeref, 1);
        me_def_here(&mod->me, out_sym, mod->secs.typeref, true, true, true);
        me_emit(&mod->me, mod->secs.typeref, code, strlen(code) + 1);
        return;
    }
    char mn[CG_SYM_CAP];
    char kc = (t.kind == CG_TY_STRUCT) ? 'V' : 'O';
    cg_mangle_type_nominal(mn, sizeof(mn), mod_name, t.name, kc, "Mn");
    cg_emit_symbolic_nominal_ref(mod, t.name, kc, mn, out_sym, cap);
}

void cg_emit_symbolic_payload(CgModule *mod, CgType t, const char *label, const char *mod_name, char *out_sym, size_t cap) {
    if (!label) { cg_emit_symbolic_type(mod, t, mod_name, out_sym, cap); return; }
    char code[64], mn[CG_SYM_CAP], end[CG_SYM_CAP];
    int in = mod->secs.typeref;
    bool plain = cg_mangle_symbolic_type(code, sizeof(code), t);
    if (!plain) cg_mangle_type_nominal(mn, sizeof(mn), mod_name, t.name, t.kind == CG_TY_STRUCT ? 'V' : 'O', "Mn");
    snprintf(end, sizeof(end), "%zu%s_t", strlen(label), label);
    snprintf(out_sym, cap, "_symbolic %s %s", plain ? code : mn + 3, end); /* without _$s */
    if (me_find_sym(&mod->me, out_sym) >= 0) return;
    me_align(&mod->me, in, 1);
    me_def_here(&mod->me, out_sym, in, true, true, true);
    if (plain) {
        me_emit(&mod->me, in, code, strlen(code));
    } else {
        me_emit_u8(&mod->me, in, 1);
        me_emit_rel32(&mod->me, in, mn, out_sym, -1);
    }
    me_emit(&mod->me, in, end, strlen(end) + 1);
}

void cg_emit_symbolic_nominal_ref(CgModule *mod, const char *type_name, char kind_ch, const char *mn_sym, char *out_sym, size_t cap) {
    snprintf(out_sym, cap, "_symbolic _____ %zu%s%zu%s%c",
             strlen(mod->module_name), mod->module_name, strlen(type_name), type_name, kind_ch);
    if (me_find_sym(&mod->me, out_sym) >= 0) return;
    me_align(&mod->me, mod->secs.typeref, 1);
    me_def_here(&mod->me, out_sym, mod->secs.typeref, true, true, true);
    me_emit_u8(&mod->me, mod->secs.typeref, 1);
    me_emit_rel32(&mod->me, mod->secs.typeref, mn_sym, out_sym, -1);
    me_emit_u8(&mod->me, mod->secs.typeref, 0);
}

void cg_emit_reflstr(CgModule *mod, const char *s, char *out_sym, size_t cap) {
    snprintf(out_sym, cap, "l_reflstr.%s", s);
    if (me_find_sym(&mod->me, out_sym) >= 0) return;
    me_def_here(&mod->me, out_sym, mod->secs.reflstr, false, false, false);
    me_emit_cstr(&mod->me, mod->secs.reflstr, s);
}

void cg_emit_cstring(CgModule *mod, const char *s, size_t len, char *out_sym, size_t cap) {
    snprintf(out_sym, cap, "l_.cstr.%d", mod->cstr_counter++);
    me_def_here(&mod->me, out_sym, mod->secs.cstring, false, false, false);
    me_emit(&mod->me, mod->secs.cstring, s, len);
    me_emit_u8(&mod->me, mod->secs.cstring, 0);
}

void cg_emit_load_string_lit(CgModule *mod, const char *s, size_t len) {
    MeBuilder *m = &mod->me;
    int t = mod->secs.text;
    uint64_t lo = 0, hi = 0;
    if (me_pack_small_ascii_string(s, len, &lo, &hi)) {
        me_emit_mov_imm64(m, t, 0, lo);
        me_emit_mov_imm64(m, t, 1, hi);
        return;
    }
    char csym[64];
    cg_emit_cstring(mod, s, len, csym, sizeof(csym));
    bool is_ascii = true;
    for (size_t i = 0; i < len; i++) {
        if ((unsigned char)s[i] >= 0x80) { is_ascii = false; break; }
    }
    me_emit_adr_sym(m, t, 0, csym);
    me_emit_mov_imm64(m, t, 1, (uint64_t)len);
    me_emit_u32(m, t, me_movz_w(2, is_ascii ? 1 : 0));
    me_emit_bl(m, t, "_$sSS21_builtinStringLiteral17utf8CodeUnitCount7isASCIISSBp_BwBi1_tcfC");
}

/* ---- Checked Swift integer arithmetic (debug -Onone trap semantics) ---- */

void cg_emit_checked_add(MeBuilder *m, int si, int rd, int rn, int rm) {
    /* adds rd, rn, rm; b.vc +8; brk #1 */
    me_emit_u32(m, si, 0xAB000000u | ((uint32_t)rm << 16) | ((uint32_t)rn << 5) | (uint32_t)rd);
    size_t br = me_emit_bcond_ph(m, si, 0x7); /* VC */
    me_emit_u32(m, si, 0xD4200020u); /* brk #1 */
    me_patch_bcond(m, si, br, m->secs[si].len);
}

void cg_emit_checked_sub(MeBuilder *m, int si, int rd, int rn, int rm) {
    /* subs rd, rn, rm; b.vc +8; brk #1 */
    me_emit_u32(m, si, 0xEB000000u | ((uint32_t)rm << 16) | ((uint32_t)rn << 5) | (uint32_t)rd);
    size_t br = me_emit_bcond_ph(m, si, 0x7); /* VC */
    me_emit_u32(m, si, 0xD4200020u); /* brk #1 */
    me_patch_bcond(m, si, br, m->secs[si].len);
}

void cg_emit_checked_mul(MeBuilder *m, int si, int rd, int rn, int rm) {
    /* mul x16, rn, rm; smulh x17, rn, rm; cmp x17, x16, asr #63; b.eq ok; brk #1; ok: mov rd, x16 */
    me_emit_u32(m, si, 0x9B007C00u | ((uint32_t)rm << 16) | ((uint32_t)rn << 5) | 16u);
    me_emit_u32(m, si, 0x9B407C00u | ((uint32_t)rm << 16) | ((uint32_t)rn << 5) | 17u);
    me_emit_u32(m, si, 0xEB800000u | (16u << 16) | (63u << 10) | (17u << 5) | 31u);
    size_t br = me_emit_bcond_ph(m, si, 0x0); /* EQ */
    me_emit_u32(m, si, 0xD4200020u); /* brk #1 */
    me_patch_bcond(m, si, br, m->secs[si].len);
    if (rd != 16) me_emit_u32(m, si, me_mov_x(rd, 16));
}

void cg_emit_checked_sdiv(MeBuilder *m, int si, int rd, int rn, int rm) {
    /* Check rm == 0 -> brk #1; check rn == INT64_MIN && rm == -1 -> brk #1; sdiv rd, rn, rm */
    size_t b_zero = me_emit_cbz_x_ph(m, si, rm);
    me_emit_u32(m, si, 0xD2F00010u); /* mov x16, #0x8000000000000000 */
    me_emit_u32(m, si, 0xEB10001Fu | ((uint32_t)rn << 5)); /* cmp rn, x16 */
    size_t b_ok1 = me_emit_bcond_ph(m, si, 0x1); /* NE */
    me_emit_u32(m, si, 0xB100041Fu | ((uint32_t)rm << 5)); /* cmn rm, #1 */
    size_t b_ok2 = me_emit_bcond_ph(m, si, 0x1); /* NE */
    me_patch_cb(m, si, b_zero, m->secs[si].len);
    me_emit_u32(m, si, 0xD4200020u); /* brk #1 */
    size_t ok = m->secs[si].len;
    me_patch_bcond(m, si, b_ok1, ok);
    me_patch_bcond(m, si, b_ok2, ok);
    me_emit_u32(m, si, 0x9AC00C00u | ((uint32_t)rm << 16) | ((uint32_t)rn << 5) | (uint32_t)rd); /* sdiv */
}

void cg_emit_checked_srem(MeBuilder *m, int si, int rd, int rn, int rm) {
    /* Check rm == 0 -> brk #1; check rn == INT64_MIN && rm == -1 -> brk #1; sdiv x16, rn, rm; msub rd, x16, rm, rn */
    size_t b_zero = me_emit_cbz_x_ph(m, si, rm);
    me_emit_u32(m, si, 0xD2F00010u);
    me_emit_u32(m, si, 0xEB10001Fu | ((uint32_t)rn << 5));
    size_t b_ok1 = me_emit_bcond_ph(m, si, 0x1);
    me_emit_u32(m, si, 0xB100041Fu | ((uint32_t)rm << 5));
    size_t b_ok2 = me_emit_bcond_ph(m, si, 0x1);
    me_patch_cb(m, si, b_zero, m->secs[si].len);
    me_emit_u32(m, si, 0xD4200020u); /* brk #1 */
    size_t ok = m->secs[si].len;
    me_patch_bcond(m, si, b_ok1, ok);
    me_patch_bcond(m, si, b_ok2, ok);
    me_emit_u32(m, si, 0x9AC00C00u | ((uint32_t)rm << 16) | ((uint32_t)rn << 5) | 16u); /* sdiv x16, rn, rm */
    me_emit_u32(m, si, 0x9B008000u | ((uint32_t)rm << 16) | ((uint32_t)rn << 10) | (16u << 5) | (uint32_t)rd); /* msub */
}

void cg_emit_checked_neg(MeBuilder *m, int si, int rd, int rn) {
    /* subs rd, xzr, rn; b.vc +8; brk #1 */
    me_emit_u32(m, si, 0xEB000000u | ((uint32_t)rn << 16) | (31u << 5) | (uint32_t)rd);
    size_t br = me_emit_bcond_ph(m, si, 0x7); /* VC */
    me_emit_u32(m, si, 0xD4200020u); /* brk #1 */
    me_patch_bcond(m, si, br, m->secs[si].len);
}
