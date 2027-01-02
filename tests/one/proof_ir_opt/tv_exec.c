/*
 * tv_exec.c: concrete multi-seed differential IR evaluator for one/ir_opt.c.
 *
 * Executes IR_before and IR_after across corner-value inputs and deterministic PRNG seeds,
 * checking exact equality of:
 *   - observable calls and exact argument values/identities
 *   - memory writes (canonical address key + exact value) and order
 *   - traps (cond_fail, int_trap, div/rem by zero, signed overflow div) and order
 *   - error throws and thrown error identity
 *   - return values (scalars, structs, tuples, enums, objects)
 *   - last-release / ownership deinit order, leaks, double frees, use-after-free, uninit reads
 */
#include "tv.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

/* ---- Helpers ---- */

static uint32_t e_ty_bits(const Ty *ty) {
    if (!ty) return 64;
    if (ty->kind == TY_BUILTIN) {
        if (sv_eq_cstr(ty->as.builtin, "Int1")) return 1;
        if (sv_eq_cstr(ty->as.builtin, "Int8")) return 8;
        if (sv_eq_cstr(ty->as.builtin, "Int16")) return 16;
        if (sv_eq_cstr(ty->as.builtin, "Int32")) return 32;
    }
    return 64;
}

static uint64_t e_mask(uint64_t v, uint32_t bits) {
    if (bits >= 64) return v;
    return bits ? (v & ((UINT64_C(1) << bits) - 1u)) : 0;
}

static int64_t e_sext(uint64_t v, uint32_t bits) {
    v = e_mask(v, bits);
    if (bits == 0 || bits >= 64) return (int64_t)v;
    uint64_t sign = UINT64_C(1) << (bits - 1u);
    return (int64_t)((v & sign) ? (v | ~((UINT64_C(1) << bits) - 1u)) : v);
}

static uint64_t e_hash64(uint64_t h, uint64_t v) {
    h = (h ^ v) * UINT64_C(0x9e3779b97f4a7c15);
    return h ^ (h >> 29);
}

static uint64_t e_parse_dec(StrView s) {
    uint64_t v = 0;
    bool neg = false;
    uint32_t i = 0;
    if (i < s.len && s.ptr[i] == '-') { neg = true; i++; }
    for (; i < s.len; i++) {
        unsigned char c = (unsigned char)s.ptr[i];
        if (c >= '0' && c <= '9') v = v * 10u + (uint64_t)(c - '0');
    }
    return neg ? (uint64_t)(0u - v) : v;
}

static bool e_sv_prefix(StrView s, const char *p) {
    size_t n = strlen(p);
    return s.len >= n && memcmp(s.ptr, p, n) == 0;
}

static bool e_addr_eq(const TvAddrKey *a, const TvAddrKey *b) {
    if (a->kind != b->kind || a->base_id != b->base_id || a->path_len != b->path_len) return false;
    for (uint32_t i = 0; i < a->path_len; i++) {
        if (a->path[i] != b->path[i]) return false;
    }
    return true;
}

static uint32_t e_field_idx(World *w, const Ty *ty, const Dcl *decl) {
    if (!ty || !decl) return 0;
    DclList fields = {0};
    const Dcl *nom = ty_decl(ty);
    if (nom && dcl_fields(w->cx, nom, &fields)) {
        for (uint32_t i = 0; i < fields.count; i++) {
            if (fields.items[i] == decl) return i;
        }
    }
    return decl->id;
}

static bool e_is_ref_like(World *w, const Ty *ty) {
    if (!ty) return false;
    TlClass tc = tl_class(w->cx, ty, NULL);
    return !tc.trivial && tc.single_ref;
}

/* ---- Concrete runtime state ---- */

typedef enum CValKind {
    CV_NONE = 0,
    CV_INT,
    CV_OBJ,
    CV_ADDR,
    CV_PARTS,
    CV_ENUM,
    CV_FUNC,
} CValKind;

typedef struct CVal {
    CValKind kind;
    uint64_t num;
    uint32_t obj_id;
    TvAddrKey addr;
    struct CVal *parts;
    uint32_t count;
    const Dcl *enum_case;
    const IrFunc *func;
} CVal;

typedef struct CMem {
    const Ty *ty;
    struct CMem *parts;
    uint32_t count;
    bool has_parts, set;
    CVal val;
} CMem;

typedef struct CObj {
    uint32_t id;
    uint32_t alloc_id;
    uint32_t rc;
    bool freed;
    bool is_box;
    bool local_only;
    bool guaranteed_param;
    const Ty *ty;
    CMem *mem;
    struct CObj *next;
} CObj;

typedef struct CSlot {
    TvAddrKey key;
    CMem *mem;
    bool dead;
    bool local_only;
    struct CSlot *next;
} CSlot;

typedef struct CEvent {
    TvEvKind kind;
    const char *label;
    TvAddrKey addr;
    uint32_t obj_id;
    uint32_t arg_count;
    CVal args[TV_MAX_ARGS];
} CEvent;

typedef struct CTrace {
    CEvent *items;
    uint32_t count, cap;
} CTrace;

typedef struct CEnv {
    World *w;
    const IrFunc *f;
    Arena *arena;
    CTrace trace;
    CVal *vals;
    CObj *objs;
    CSlot *slots;
    bool *local_stack;
    uint32_t local_stack_cap;
    uint32_t flags;
    uint32_t next_obj_id;
    uint32_t next_box_id;
    uint32_t next_alloc_id;
    uint32_t next_local_alloc_id;
    uint32_t call_seq;
    uint64_t rng;
    const uint64_t *inputs;
    uint32_t ninputs;
    bool stop, invalid_index;
} CEnv;

static void ctrace_push(CEnv *e, CEvent ev) {
    if (e->trace.count >= e->trace.cap) {
        uint32_t nc = e->trace.cap ? e->trace.cap * 2 : 64;
        CEvent *ni = ONE_NEW_N(e->arena, CEvent, nc);
        if (e->trace.count) memcpy(ni, e->trace.items, sizeof(CEvent) * e->trace.count);
        e->trace.items = ni;
        e->trace.cap = nc;
    }
    e->trace.items[e->trace.count++] = ev;
}

static void cmem_shape(CEnv *e, CMem *m, const Ty *ty) {
    DclList fields = {0};
    *m = (CMem){.ty = ty};
    if (!ty) return;
    if (ty->kind == TY_TUPLE) m->count = ty->as.tuple.count;
    else if (ty_decl(ty) && ty_decl(ty)->kind == DCL_STRUCT && dcl_fields(e->w->cx, ty_decl(ty), &fields)) {
        m->count = fields.count;
    } else {
        return;
    }
    m->has_parts = true;
    m->parts = ONE_NEW_N(e->arena, CMem, m->count + 1);
    for (uint32_t i = 0; i < m->count; i++) {
        const Ty *ft = fields.count ? dcl_type(e->w->cx, fields.items[i]) : ty->as.tuple.elems[i].type;
        cmem_shape(e, &m->parts[i], ft);
    }
}

static CObj *cobj_new(CEnv *e, const Ty *ty, bool is_box, bool guaranteed) {
    CObj *o = ONE_NEW(e->arena, CObj);
    o->id = is_box ? (UINT32_C(0x80000000) | ++e->next_box_id) : ++e->next_obj_id;
    o->rc = 1;
    o->ty = ty;
    o->is_box = is_box;
    o->guaranteed_param = guaranteed;
    if (is_box) {
        o->mem = ONE_NEW(e->arena, CMem);
        cmem_shape(e, o->mem, ty);
    }
    o->next = e->objs;
    e->objs = o;
    return o;
}

static CObj *cobj_find(CEnv *e, uint32_t id) {
    for (CObj *o = e->objs; o; o = o->next) {
        if (o->id == id) return o;
    }
    return NULL;
}

static CSlot *cslot_find(CEnv *e, const TvAddrKey *k) {
    for (CSlot *s = e->slots; s; s = s->next) {
        if (s->key.kind == k->kind && s->key.base_id == k->base_id) return s;
    }
    return NULL;
}

static CMem *cmem_resolve(CEnv *e, const TvAddrKey *k) {
    CMem *m = NULL;
    if (k->kind == 1) {
        CObj *o = cobj_find(e, k->base_id);
        if (!o || o->freed) return NULL;
        m = o->mem;
    } else {
        CSlot *sl = cslot_find(e, k);
        if (!sl || sl->dead) return NULL;
        m = sl->mem;
    }
    for (uint32_t i = 0; m && i < k->path_len; i++) {
        if (!m->has_parts || k->path[i] >= m->count) return NULL;
        m = &m->parts[k->path[i]];
    }
    return m;
}

static void cmem_set_all(CMem *m, bool set) {
    m->set = set;
    if (m->has_parts) {
        for (uint32_t i = 0; i < m->count; i++) cmem_set_all(&m->parts[i], set);
    }
}

static bool cmem_any_obj_set(const CMem *m) {
    if (!m->has_parts) return m->set && m->val.kind == CV_OBJ;
    for (uint32_t i = 0; i < m->count; i++) {
        if (cmem_any_obj_set(&m->parts[i])) return true;
    }
    return false;
}

static void c_retain(CEnv *e, CVal v) {
    if (v.kind == CV_OBJ) {
        CObj *o = cobj_find(e, v.obj_id);
        if (!o || o->freed) {
            ctrace_push(e, (CEvent){.kind = TV_EV_USE_AFTER_FREE, .obj_id = v.obj_id});
            e->stop = true;
            return;
        }
        o->rc++;
    } else if (v.kind == CV_PARTS) {
        for (uint32_t i = 0; i < v.count; i++) c_retain(e, v.parts[i]);
    } else if (v.kind == CV_ENUM && v.count && v.parts) {
        c_retain(e, v.parts[0]);
    }
}

static void cmem_destroy(CEnv *e, CMem *m);

static void c_release(CEnv *e, CVal v) {
    if (v.kind == CV_OBJ) {
        CObj *o = cobj_find(e, v.obj_id);
        if (!o || o->freed || o->rc == 0) {
            ctrace_push(e, (CEvent){.kind = TV_EV_DOUBLE_FREE, .obj_id = v.obj_id});
            e->stop = true;
            return;
        }
        o->rc--;
        if (o->rc == 0) {
            o->freed = true;
            if (!o->is_box) ctrace_push(e, (CEvent){.kind = TV_EV_FREE, .obj_id = o->id});
            else if (o->mem) cmem_destroy(e, o->mem);
        }
    } else if (v.kind == CV_PARTS) {
        for (uint32_t i = 0; i < v.count; i++) c_release(e, v.parts[i]);
    } else if (v.kind == CV_ENUM && v.count && v.parts) {
        c_release(e, v.parts[0]);
    }
}

static void cmem_destroy(CEnv *e, CMem *m) {
    if (m->has_parts) {
        for (uint32_t i = 0; i < m->count; i++) cmem_destroy(e, &m->parts[i]);
        m->set = false;
        return;
    }
    if (!m->set) return;
    CVal v = m->val;
    m->set = false;
    m->val = (CVal){0};
    if (v.kind == CV_OBJ || v.kind == CV_PARTS || v.kind == CV_ENUM) c_release(e, v);
}

static void c_check_leaks(CEnv *e) {
    uint32_t count = 0;
    for (CObj *o = e->objs; o; o = o->next) {
        if (!o->freed && !o->guaranteed_param && o->rc > 0) count++;
    }
    if (!count) return;
    uint32_t *ids = ONE_NEW_N(e->arena, uint32_t, count);
    uint32_t k = 0;
    for (CObj *o = e->objs; o; o = o->next) {
        if (!o->freed && !o->guaranteed_param && o->rc > 0) ids[k++] = o->id;
    }
    for (uint32_t i = 0; i < count; i++) {
        for (uint32_t j = i + 1; j < count; j++) {
            if (ids[j] < ids[i]) { uint32_t t = ids[i]; ids[i] = ids[j]; ids[j] = t; }
        }
    }
    for (uint32_t i = 0; i < count; i++) {
        ctrace_push(e, (CEvent){.kind = TV_EV_LEAK, .obj_id = ids[i]});
    }
}

static CVal c_eval_builtin(CEnv *e, const IrInst *i) {
    IrBuiltin id = ir_find_builtin(i->at.text);
    const Ty *rty = i->result_count ? i->results[0]->ty : NULL;
    uint32_t rbits = e_ty_bits(rty);
    uint32_t obits = i->operand_count ? e_ty_bits(i->operands[0]->ty) : rbits;
    uint64_t a0 = i->operand_count >= 1 ? e_mask(e->vals[i->operands[0]->id].num, obits) : 0;
    uint64_t a1 = i->operand_count >= 2 ? e_mask(e->vals[i->operands[1]->id].num, obits) : 0;
    int64_t sa0 = e_sext(a0, obits), sa1 = e_sext(a1, obits);

    switch (id) {
    case IR_BI_ADD:  return (CVal){.kind = CV_INT, .num = e_mask(a0 + a1, rbits)};
    case IR_BI_SUB:  return (CVal){.kind = CV_INT, .num = e_mask(a0 - a1, rbits)};
    case IR_BI_MUL:  return (CVal){.kind = CV_INT, .num = e_mask(a0 * a1, rbits)};
    case IR_BI_AND:  return (CVal){.kind = CV_INT, .num = a0 & a1};
    case IR_BI_OR:   return (CVal){.kind = CV_INT, .num = a0 | a1};
    case IR_BI_XOR:  return (CVal){.kind = CV_INT, .num = a0 ^ a1};
    case IR_BI_SHL:  return (CVal){.kind = CV_INT, .num = e_mask(a0 << (a1 & (obits ? obits - 1u : 63u)), rbits)};
    case IR_BI_LSHR: return (CVal){.kind = CV_INT, .num = a0 >> (a1 & (obits ? obits - 1u : 63u))};
    case IR_BI_ASHR: return (CVal){.kind = CV_INT, .num = e_mask((uint64_t)(sa0 >> (a1 & (obits ? obits - 1u : 63u))), rbits)};
    case IR_BI_FADD: case IR_BI_FSUB: case IR_BI_FMUL: case IR_BI_FDIV: {
        if (rbits == 64) {
            double x = 0, y = 0, z = 0;
            memcpy(&x, &a0, 8);
            memcpy(&y, &a1, 8);
            z = id == IR_BI_FADD ? (x + y) : id == IR_BI_FSUB ? (x - y) : id == IR_BI_FMUL ? (x * y) : (x / y);
            uint64_t bits = 0;
            memcpy(&bits, &z, 8);
            return (CVal){.kind = CV_INT, .num = bits};
        }
        float x = 0, y = 0, z = 0;
        uint32_t u0 = (uint32_t)a0, u1 = (uint32_t)a1, bits = 0;
        memcpy(&x, &u0, 4);
        memcpy(&y, &u1, 4);
        z = id == IR_BI_FADD ? (x + y) : id == IR_BI_FSUB ? (x - y) : id == IR_BI_FMUL ? (x * y) : (x / y);
        memcpy(&bits, &z, 4);
        return (CVal){.kind = CV_INT, .num = bits};
    }
    case IR_BI_SDIV: {
        int64_t smin = obits == 64 ? INT64_MIN : -(INT64_C(1) << (obits - 1u));
        if (a1 == 0 || (sa0 == smin && sa1 == -1)) {
            ctrace_push(e, (CEvent){.kind = TV_EV_TRAP, .label = "sdiv_trap"});
            e->stop = true;
            return (CVal){0};
        }
        return (CVal){.kind = CV_INT, .num = e_mask((uint64_t)(sa0 / sa1), rbits)};
    }
    case IR_BI_SREM: {
        int64_t smin = obits == 64 ? INT64_MIN : -(INT64_C(1) << (obits - 1u));
        if (a1 == 0 || (sa0 == smin && sa1 == -1)) {
            ctrace_push(e, (CEvent){.kind = TV_EV_TRAP, .label = "srem_trap"});
            e->stop = true;
            return (CVal){0};
        }
        return (CVal){.kind = CV_INT, .num = e_mask((uint64_t)(sa0 % sa1), rbits)};
    }
    case IR_BI_UDIV:
        if (a1 == 0) {
            ctrace_push(e, (CEvent){.kind = TV_EV_TRAP, .label = "udiv_trap"});
            e->stop = true;
            return (CVal){0};
        }
        return (CVal){.kind = CV_INT, .num = a0 / a1};
    case IR_BI_UREM:
        if (a1 == 0) {
            ctrace_push(e, (CEvent){.kind = TV_EV_TRAP, .label = "urem_trap"});
            e->stop = true;
            return (CVal){0};
        }
        return (CVal){.kind = CV_INT, .num = a0 % a1};
    case IR_BI_CMP: {
        bool r = false;
        if (e_sv_prefix(i->at.text, "cmp_eq_")) r = a0 == a1;
        else if (e_sv_prefix(i->at.text, "cmp_ne_")) r = a0 != a1;
        else if (e_sv_prefix(i->at.text, "cmp_slt_")) r = sa0 < sa1;
        else if (e_sv_prefix(i->at.text, "cmp_sle_")) r = sa0 <= sa1;
        else if (e_sv_prefix(i->at.text, "cmp_sgt_")) r = sa0 > sa1;
        else if (e_sv_prefix(i->at.text, "cmp_sge_")) r = sa0 >= sa1;
        else if (e_sv_prefix(i->at.text, "cmp_ult_")) r = a0 < a1;
        else if (e_sv_prefix(i->at.text, "cmp_ule_")) r = a0 <= a1;
        else if (e_sv_prefix(i->at.text, "cmp_ugt_")) r = a0 > a1;
        else if (e_sv_prefix(i->at.text, "cmp_uge_")) r = a0 >= a1;
        return (CVal){.kind = CV_INT, .num = r ? 1u : 0u};
    }
    case IR_BI_SADD_O: case IR_BI_SSUB_O: case IR_BI_SMUL_O:
    case IR_BI_UADD_O: case IR_BI_USUB_O: case IR_BI_UMUL_O: {
        uint64_t val = 0;
        bool ovf = false;
        if (id == IR_BI_SADD_O) {
            int64_t r = 0;
            ovf = __builtin_add_overflow(sa0, sa1, &r);
            val = e_mask((uint64_t)r, obits);
            ovf = ovf || (r != e_sext(val, obits));
        } else if (id == IR_BI_SSUB_O) {
            int64_t r = 0;
            ovf = __builtin_sub_overflow(sa0, sa1, &r);
            val = e_mask((uint64_t)r, obits);
            ovf = ovf || (r != e_sext(val, obits));
        } else if (id == IR_BI_SMUL_O) {
            int64_t r = 0;
            ovf = __builtin_mul_overflow(sa0, sa1, &r);
            val = e_mask((uint64_t)r, obits);
            ovf = ovf || (r != e_sext(val, obits));
        } else if (id == IR_BI_UADD_O) {
            uint64_t r = a0 + a1;
            val = e_mask(r, obits);
            ovf = (obits == 64 ? r < a0 : r > e_mask(UINT64_MAX, obits));
        } else if (id == IR_BI_USUB_O) {
            val = e_mask(a0 - a1, obits);
            ovf = a0 < a1;
        } else {
            __uint128_t r = (__uint128_t)a0 * (__uint128_t)a1;
            val = e_mask((uint64_t)r, obits);
            ovf = obits == 64 ? (r >> 64) != 0 : (uint64_t)r > e_mask(UINT64_MAX, obits);
        }
        CVal *parts = ONE_NEW_N(e->arena, CVal, 2);
        parts[0] = (CVal){.kind = CV_INT, .num = val};
        parts[1] = (CVal){.kind = CV_INT, .num = ovf ? 1u : 0u};
        return (CVal){.kind = CV_PARTS, .parts = parts, .count = 2};
    }
    case IR_BI_BITCAST:
    case IR_BI_ASSUME_NONNEG:
    case IR_BI_ASSUME_ALIGN:
    case IR_BI_EXPECT:
    case IR_BI_PTR_TO_INT:
    case IR_BI_INT_TO_PTR:
        return (CVal){.kind = CV_INT, .num = e_mask(a0, rbits)};
    case IR_BI_TRUNC: case IR_BI_TRUNC_OR:
        return (CVal){.kind = CV_INT, .num = e_mask(a0, rbits)};
    case IR_BI_ZEXT: case IR_BI_ZEXT_OR:
        return (CVal){.kind = CV_INT, .num = e_mask(a0, obits)};
    case IR_BI_SEXT: case IR_BI_SEXT_OR:
        return (CVal){.kind = CV_INT, .num = e_mask((uint64_t)sa0, rbits)};
    case IR_BI_CTLZ:  return (CVal){.kind = CV_INT, .num = a0 ? (uint64_t)(__builtin_clzll(a0) - (int)(64u - obits)) : obits};
    case IR_BI_CTTZ:  return (CVal){.kind = CV_INT, .num = a0 ? (uint64_t)__builtin_ctzll(a0) : obits};
    case IR_BI_CTPOP: return (CVal){.kind = CV_INT, .num = (uint64_t)__builtin_popcountll(a0)};
    case IR_BI_BSWAP: return (CVal){.kind = CV_INT, .num = __builtin_bswap64(a0)};
    case IR_BI_FNEG:  return (CVal){.kind = CV_INT, .num = a0 ^ (UINT64_C(1) << 63)};
    case IR_BI_ZERO:  return (CVal){.kind = CV_INT, .num = 0};
    case IR_BI_IS_SAME: return (CVal){.kind = CV_INT, .num = a0 == a1 ? 1u : 0u};
    case IR_BI_TRAP:
        ctrace_push(e, (CEvent){.kind = TV_EV_TRAP, .label = "int_trap"});
        e->stop = true;
        return (CVal){0};
    default: {
        uint64_t h = e_hash64(UINT64_C(0x6a09e667f3bcc908), ++e->call_seq);
        h = e_hash64(h, a0);
        h = e_hash64(h, a1);
        return (CVal){.kind = CV_INT, .num = e_mask(h, rbits)};
    }
    }
}

static bool c_is_stdlib_addr_apply(const IrInst *i) {
    if (i->op != IR_APPLY_OP || i->result_count != 0) return false;
    uint32_t own = ir_own_operands(i);
    const IrValue *callee = i->operands[0];
    if (!callee || !callee->def) return false;
    const IrInst *cdef = callee->def;
    if (own == 5) {
        if (cdef->op == IR_FUNCTION_REF_OP && cdef->at.func && cdef->at.func->symbol) {
            const char *sym = cdef->at.func->symbol;
            return strcmp(sym, "$ss17FixedWidthIntegerPsE2apoiyxx_xtFZ") == 0 ||
                   strcmp(sym, "$ss17FixedWidthIntegerPsE2asoiyxx_xtFZ") == 0;
        }
        if (cdef->op == IR_WITNESS_METHOD_OP && cdef->at.decl) {
            return sv_eq_cstr(cdef->at.decl->name, "&*") ||
                   sv_eq_cstr(cdef->at.decl->name, ">>") ||
                   sv_eq_cstr(cdef->at.decl->name, "<<");
        }
        return false;
    }
    if (own == 4 && cdef->op == IR_FUNCTION_REF_OP && cdef->at.func && cdef->at.func->symbol) {
        const char *sym = cdef->at.func->symbol;
        return strcmp(sym, "$ss17FixedWidthIntegerPsE3apeoiyyxz_xtFZ") == 0 ||
               strcmp(sym, "$ss17FixedWidthIntegerPsE3aseoiyyxz_xtFZ") == 0 ||
               strcmp(sym, "$ss17FixedWidthIntegerPsE3ameoiyyxz_xtFZ") == 0 ||
               strcmp(sym, "$sSi2peoiyySiz_SitFZ") == 0 ||
               strcmp(sym, "$sSi2seoiyySiz_SitFZ") == 0 ||
               strcmp(sym, "$sSi2meoiyySiz_SitFZ") == 0 ||
               strcmp(sym, "$sSi2aeoiyySiz_SitFZ") == 0 ||
               strcmp(sym, "$sSi2oeoiyySiz_SitFZ") == 0 ||
               strcmp(sym, "$sSi2xeoiyySiz_SitFZ") == 0 ||
               strcmp(sym, "$ss6UInt64V2aeoiyyABz_ABtFZ") == 0 ||
               strcmp(sym, "$ss6UInt64V2oeoiyyABz_ABtFZ") == 0 ||
               strcmp(sym, "$ss6UInt64V2xeoiyyABz_ABtFZ") == 0 ||
               strcmp(sym, "$sSd2peoiyySdz_SdtFZ") == 0 ||
               strcmp(sym, "$sSd2seoiyySdz_SdtFZ") == 0 ||
               strcmp(sym, "$sSd2meoiyySdz_SdtFZ") == 0 ||
               strcmp(sym, "$sSd2deoiyySdz_SdtFZ") == 0 ||
               strcmp(sym, "$sSf2peoiyySfz_SftFZ") == 0 ||
               strcmp(sym, "$sSf2seoiyySfz_SftFZ") == 0 ||
               strcmp(sym, "$sSf2meoiyySfz_SftFZ") == 0 ||
               strcmp(sym, "$sSf2deoiyySfz_SftFZ") == 0;
    }
    return false;
}

static bool c_addr_uses_local(const IrFunc *f, const IrValue *pv, uint32_t flags, uint32_t depth);

static bool *c_find_local_stacks(const IrFunc *f, Arena *arena, uint32_t flags) {
    uint32_t vc = f->value_count;
    bool *loc = ONE_NEW_N(arena, bool, vc ? vc : 1);
    if (!(flags & TV_F_IGNORE_LOCAL_WRITES) || !vc) return loc;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (i->op == IR_ALLOC_STACK_OP && i->result_count == 1) {
                IrValue *sv = i->results[0];
                if (sv->is_addr && sv->own == IR_NONE && sv->id < vc)
                    loc[sv->id] = c_addr_uses_local(f, sv, flags, 0);
            }
        }
    }
    return loc;
}

static bool c_addr_uses_local(const IrFunc *f, const IrValue *pv, uint32_t flags, uint32_t depth) {
    if (!pv || depth > 8) return false;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *j = f->blocks.items[b]->first; j; j = j->next) {
            for (uint32_t m = 0; m < j->operand_count; m++) {
                if (j->operands[m] != pv) continue;
                if ((j->op == IR_STORE_OP && m == 1 && j->operand_count == 2) ||
                    (j->op == IR_LOAD_OP && m == 0 && j->operand_count == 1) ||
                    (j->op == IR_DEALLOC_STACK_OP && m == 0 && j->operand_count == 1) ||
                    (j->op == IR_DESTROY_ADDR_OP && m == 0 && j->operand_count == 1) ||
                    (j->op == IR_END_ACCESS_OP && m == 0 && j->operand_count == 1))
                    continue;
                if ((flags & TV_F_MODEL_STDLIB_INTRINS) && c_is_stdlib_addr_apply(j) &&
                    ((ir_own_operands(j) == 5 && m >= 1 && m <= 3) ||
                     (ir_own_operands(j) == 4 && m >= 1 && m <= 2)))
                    continue;
                if ((j->op == IR_STRUCT_ELEMENT_ADDR_OP || j->op == IR_TUPLE_ELEMENT_ADDR_OP ||
                     j->op == IR_BEGIN_ACCESS_OP) && m == 0 && j->result_count == 1 &&
                    c_addr_uses_local(f, j->results[0], flags, depth + 1))
                    continue;
                return false;
            }
        }
    }
    return true;
}

static bool c_is_local_box_def(const IrFunc *f, const IrValue *bv, uint32_t flags) {
    if (!bv || !bv->def || bv->def->op != IR_ALLOC_BOX_OP) return false;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            for (uint32_t n = 0; n < i->operand_count; n++) {
                if (i->operands[n] != bv) continue;
                if (i->op == IR_PROJECT_BOX_OP && n == 0 && i->result_count == 1) {
                    if (c_addr_uses_local(f, i->results[0], flags, 0)) continue;
                    return false;
                }
                if ((i->op == IR_DEALLOC_BOX_OP || i->op == IR_DESTROY_VALUE_OP) &&
                    n == 0 && i->operand_count == 1)
                    continue;
                return false;
            }
        }
    }
    return true;
}

static TvAddrKey c_norm_ev_addr(CEnv *e, TvAddrKey k) {
    if (k.kind == 1) {
        CObj *o = cobj_find(e, k.base_id);
        if (o && o->is_box && o->alloc_id) {
            k.kind = 0;
            k.base_id = o->alloc_id;
        }
    }
    return k;
}

static bool c_slot_is_local(CEnv *e, const TvAddrKey *k) {
    if (!(e->flags & TV_F_IGNORE_LOCAL_WRITES)) return false;
    if (k->kind == 0) {
        CSlot *sl = cslot_find(e, k);
        return sl && sl->local_only;
    }
    if (k->kind == 1) {
        CObj *o = cobj_find(e, k->base_id);
        return o && o->is_box && o->local_only;
    }
    return false;
}

static bool c_std_int_ty(const Ty *ty, uint32_t *bits_out, bool *signed_out) {
    if (!ty) return false;
    const Dcl *d = ty_decl(ty);
    if (!d || d->kind != DCL_STRUCT || !d->parent || !sv_eq_cstr(d->parent->name, "Swift")) return false;
    if (sv_eq_cstr(d->name, "Int") || sv_eq_cstr(d->name, "Int64")) { *bits_out = 64; *signed_out = true; return true; }
    if (sv_eq_cstr(d->name, "UInt") || sv_eq_cstr(d->name, "UInt64")) { *bits_out = 64; *signed_out = false; return true; }
    if (sv_eq_cstr(d->name, "Int32"))  { *bits_out = 32; *signed_out = true;  return true; }
    if (sv_eq_cstr(d->name, "UInt32")) { *bits_out = 32; *signed_out = false; return true; }
    if (sv_eq_cstr(d->name, "Int16"))  { *bits_out = 16; *signed_out = true;  return true; }
    if (sv_eq_cstr(d->name, "UInt16")) { *bits_out = 16; *signed_out = false; return true; }
    if (sv_eq_cstr(d->name, "Int8"))   { *bits_out = 8;  *signed_out = true;  return true; }
    if (sv_eq_cstr(d->name, "UInt8"))  { *bits_out = 8;  *signed_out = false; return true; }
    return false;
}

static uint64_t c_unwrap_scalar(CVal v, uint32_t bits) {
    if (v.kind == CV_PARTS && v.count >= 1) v = v.parts[0];
    return e_mask(v.num, bits);
}

static CVal c_wrap_scalar(CEnv *e, uint64_t num, uint32_t bits) {
    CVal *parts = ONE_NEW(e->arena, CVal);
    *parts = (CVal){.kind = CV_INT, .num = e_mask(num, bits)};
    return (CVal){.kind = CV_PARTS, .parts = parts, .count = 1};
}

static void c_clobber_nonlocal_mem(CEnv *e) {
    for (CSlot *sl = e->slots; sl; sl = sl->next) {
        if (!sl->local_only && sl->mem) cmem_set_all(sl->mem, false);
    }
    for (CObj *o = e->objs; o; o = o->next) {
        if (!o->local_only && o->mem) cmem_set_all(o->mem, false);
    }
}

static bool c_try_model_stdlib(CEnv *e, const IrInst *i, const IrFunc *callee) {
    if (!(e->flags & TV_F_MODEL_STDLIB_INTRINS)) return false;
    uint32_t own = ir_own_operands(i);
    if (callee && callee->symbol) {
        const char *sym = callee->symbol;
        if (i->result_count == 1 && own == 3) {
            static const struct { const char *sym; uint32_t bits; } lits[] = {
                {"$sSi22_builtinIntegerLiteralSiBI_tcfC",       64},
                {"$sSu22_builtinIntegerLiteralSuBI_tcfC",       64},
                {"$ss4Int8V22_builtinIntegerLiteralABBI_tcfC",   8},
                {"$ss5Int16V22_builtinIntegerLiteralABBI_tcfC", 16},
                {"$ss5Int32V22_builtinIntegerLiteralABBI_tcfC", 32},
                {"$ss5Int64V22_builtinIntegerLiteralABBI_tcfC", 64},
                {"$ss5UInt8V22_builtinIntegerLiteralABBI_tcfC",  8},
                {"$ss6UInt16V22_builtinIntegerLiteralABBI_tcfC",16},
                {"$ss6UInt32V22_builtinIntegerLiteralABBI_tcfC",32},
                {"$ss6UInt64V22_builtinIntegerLiteralABBI_tcfC",64},
                {"$sSb22_builtinBooleanLiteralSbBi1__tcfC",      1},
            };
            for (size_t k = 0; k < sizeof lits / sizeof *lits; k++) {
                if (strcmp(sym, lits[k].sym) == 0) {
                    uint64_t v = c_unwrap_scalar(e->vals[i->operands[1]->id], lits[k].bits);
                    e->vals[i->results[0]->id] = c_wrap_scalar(e, v, lits[k].bits);
                    return true;
                }
            }
        }
        if (i->result_count == 1 && own == 3 && strcmp(sym, "$sSb1nopyS2bFZ") == 0) {
            uint64_t x = c_unwrap_scalar(e->vals[i->operands[1]->id], 1);
            e->vals[i->results[0]->id] = c_wrap_scalar(e, x ^ 1u, 1);
            return true;
        }
        if (i->result_count == 1 && own == 4) {
            uint64_t a = c_unwrap_scalar(e->vals[i->operands[1]->id], 64);
            uint64_t b = c_unwrap_scalar(e->vals[i->operands[2]->id], 64);
            int64_t sa = (int64_t)a, sb = (int64_t)b;
            if (strcmp(sym, "$sSi1poiyS2i_SitFZ") == 0 ||
                strcmp(sym, "$sSi1soiyS2i_SitFZ") == 0 ||
                strcmp(sym, "$sSi1moiyS2i_SitFZ") == 0) {
                int64_t r = 0;
                bool ov = (sym[5] == 'p') ? __builtin_add_overflow(sa, sb, &r)
                        : (sym[5] == 's') ? __builtin_sub_overflow(sa, sb, &r)
                        :                   __builtin_mul_overflow(sa, sb, &r);
                if (ov) {
                    ctrace_push(e, (CEvent){.kind = TV_EV_TRAP, .label = "arithmetic overflow"});
                    e->stop = true;
                    return true;
                }
                e->vals[i->results[0]->id] = c_wrap_scalar(e, (uint64_t)r, 64);
                return true;
            }
            if (strcmp(sym, "$sSi1aoiyS2i_SitFZ") == 0 || strcmp(sym, "$ss6UInt64V1aoiyA2B_ABtFZ") == 0) {
                e->vals[i->results[0]->id] = c_wrap_scalar(e, a & b, 64); return true;
            }
            if (strcmp(sym, "$sSi1ooiyS2i_SitFZ") == 0 || strcmp(sym, "$ss6UInt64V1ooiyA2B_ABtFZ") == 0) {
                e->vals[i->results[0]->id] = c_wrap_scalar(e, a | b, 64); return true;
            }
            if (strcmp(sym, "$sSi1xoiyS2i_SitFZ") == 0 || strcmp(sym, "$ss6UInt64V1xoiyA2B_ABtFZ") == 0) {
                e->vals[i->results[0]->id] = c_wrap_scalar(e, a ^ b, 64); return true;
            }
            if (strcmp(sym, "$sSi2eeoiySbSi_SitFZ") == 0 || strcmp(sym, "$ss6UInt64V2eeoiySbAB_ABtFZ") == 0) {
                e->vals[i->results[0]->id] = c_wrap_scalar(e, a == b, 1); return true;
            }
            if (strcmp(sym, "$sSi2neoiySbSi_SitFZ") == 0 || strcmp(sym, "$ss6UInt64V2neoiySbAB_ABtFZ") == 0) {
                e->vals[i->results[0]->id] = c_wrap_scalar(e, a != b, 1); return true;
            }
            if (strcmp(sym, "$sSi1loiySbSi_SitFZ") == 0)  { e->vals[i->results[0]->id] = c_wrap_scalar(e, sa < sb, 1); return true; }
            if (strcmp(sym, "$sSi2leoiySbSi_SitFZ") == 0) { e->vals[i->results[0]->id] = c_wrap_scalar(e, sa <= sb, 1); return true; }
            if (strcmp(sym, "$sSi1goiySbSi_SitFZ") == 0)  { e->vals[i->results[0]->id] = c_wrap_scalar(e, sa > sb, 1); return true; }
            if (strcmp(sym, "$sSi2geoiySbSi_SitFZ") == 0) { e->vals[i->results[0]->id] = c_wrap_scalar(e, sa >= sb, 1); return true; }
            if (strcmp(sym, "$ss6UInt64V1loiySbAB_ABtFZ") == 0)  { e->vals[i->results[0]->id] = c_wrap_scalar(e, a < b, 1); return true; }
            if (strcmp(sym, "$ss6UInt64V2leoiySbAB_ABtFZ") == 0) { e->vals[i->results[0]->id] = c_wrap_scalar(e, a <= b, 1); return true; }
            if (strcmp(sym, "$ss6UInt64V1goiySbAB_ABtFZ") == 0)  { e->vals[i->results[0]->id] = c_wrap_scalar(e, a > b, 1); return true; }
            if (strcmp(sym, "$ss6UInt64V2geoiySbAB_ABtFZ") == 0) { e->vals[i->results[0]->id] = c_wrap_scalar(e, a >= b, 1); return true; }
            if (strcmp(sym, "$sSi3aggoiyS2i_SitFZ") == 0) {
                e->vals[i->results[0]->id] = c_wrap_scalar(e, (uint64_t)(sa >> (b & 63u)), 64); return true;
            }
            if (strcmp(sym, "$sSi3alloiyS2i_SitFZ") == 0 || strcmp(sym, "$ss6UInt64V3alloiyA2B_ABtFZ") == 0) {
                e->vals[i->results[0]->id] = c_wrap_scalar(e, a << (b & 63u), 64); return true;
            }
            if (strcmp(sym, "$ss6UInt64V3aggoiyA2B_ABtFZ") == 0) {
                e->vals[i->results[0]->id] = c_wrap_scalar(e, a >> (b & 63u), 64); return true;
            }
            if (strcmp(sym, "$ss6UInt32V1aoiyA2B_ABtFZ") == 0 || strcmp(sym, "$ss5Int32V1aoiyA2B_ABtFZ") == 0) {
                e->vals[i->results[0]->id] = c_wrap_scalar(e, (a & b) & 0xffffffffu, 32); return true;
            }
            if (strcmp(sym, "$ss6UInt32V1ooiyA2B_ABtFZ") == 0 || strcmp(sym, "$ss5Int32V1ooiyA2B_ABtFZ") == 0) {
                e->vals[i->results[0]->id] = c_wrap_scalar(e, (a | b) & 0xffffffffu, 32); return true;
            }
            if (strcmp(sym, "$ss6UInt32V1xoiyA2B_ABtFZ") == 0 || strcmp(sym, "$ss5Int32V1xoiyA2B_ABtFZ") == 0) {
                e->vals[i->results[0]->id] = c_wrap_scalar(e, (a ^ b) & 0xffffffffu, 32); return true;
            }
            if (strcmp(sym, "$ss6UInt32V3aggoiyA2B_ABtFZ") == 0) {
                e->vals[i->results[0]->id] = c_wrap_scalar(e, (uint32_t)a >> (b & 31u), 32); return true;
            }
            if (strcmp(sym, "$ss6UInt32V3alloiyA2B_ABtFZ") == 0) {
                e->vals[i->results[0]->id] = c_wrap_scalar(e, ((uint32_t)a << (b & 31u)), 32); return true;
            }
            if (strcmp(sym, "$ss6UInt32V2eeoiySbAB_ABtFZ") == 0 || strcmp(sym, "$ss5Int32V2eeoiySbAB_ABtFZ") == 0) {
                e->vals[i->results[0]->id] = c_wrap_scalar(e, (uint32_t)a == (uint32_t)b, 1); return true;
            }
            if (strcmp(sym, "$ss6UInt32V2neoiySbAB_ABtFZ") == 0 || strcmp(sym, "$ss5Int32V2neoiySbAB_ABtFZ") == 0) {
                e->vals[i->results[0]->id] = c_wrap_scalar(e, (uint32_t)a != (uint32_t)b, 1); return true;
            }
            if (strcmp(sym, "$ss6UInt32V1loiySbAB_ABtFZ") == 0)  { e->vals[i->results[0]->id] = c_wrap_scalar(e, (uint32_t)a < (uint32_t)b, 1); return true; }
            if (strcmp(sym, "$ss6UInt32V2leoiySbAB_ABtFZ") == 0) { e->vals[i->results[0]->id] = c_wrap_scalar(e, (uint32_t)a <= (uint32_t)b, 1); return true; }
            if (strcmp(sym, "$ss6UInt32V1goiySbAB_ABtFZ") == 0)  { e->vals[i->results[0]->id] = c_wrap_scalar(e, (uint32_t)a > (uint32_t)b, 1); return true; }
            if (strcmp(sym, "$ss6UInt32V2geoiySbAB_ABtFZ") == 0) { e->vals[i->results[0]->id] = c_wrap_scalar(e, (uint32_t)a >= (uint32_t)b, 1); return true; }
            if (strcmp(sym, "$ss5Int32V1loiySbAB_ABtFZ") == 0)   { e->vals[i->results[0]->id] = c_wrap_scalar(e, (int32_t)a < (int32_t)b, 1); return true; }
            if (strcmp(sym, "$ss5Int32V2leoiySbAB_ABtFZ") == 0)  { e->vals[i->results[0]->id] = c_wrap_scalar(e, (int32_t)a <= (int32_t)b, 1); return true; }
            if (strcmp(sym, "$ss5Int32V1goiySbAB_ABtFZ") == 0)   { e->vals[i->results[0]->id] = c_wrap_scalar(e, (int32_t)a > (int32_t)b, 1); return true; }
            if (strcmp(sym, "$ss5Int32V2geoiySbAB_ABtFZ") == 0)  { e->vals[i->results[0]->id] = c_wrap_scalar(e, (int32_t)a >= (int32_t)b, 1); return true; }
            if (strcmp(sym, "$ss5UInt8V1aoiyA2B_ABtFZ") == 0)   { e->vals[i->results[0]->id] = c_wrap_scalar(e, (uint8_t)a & (uint8_t)b, 8); return true; }
            if (strcmp(sym, "$ss5UInt8V1ooiyA2B_ABtFZ") == 0)   { e->vals[i->results[0]->id] = c_wrap_scalar(e, (uint8_t)a | (uint8_t)b, 8); return true; }
            if (strcmp(sym, "$ss5UInt8V1xoiyA2B_ABtFZ") == 0)   { e->vals[i->results[0]->id] = c_wrap_scalar(e, (uint8_t)a ^ (uint8_t)b, 8); return true; }
            if (strcmp(sym, "$ss5UInt8V2eeoiySbAB_ABtFZ") == 0) { e->vals[i->results[0]->id] = c_wrap_scalar(e, (uint8_t)a == (uint8_t)b, 1); return true; }
            if (strcmp(sym, "$ss5UInt8V2neoiySbAB_ABtFZ") == 0) { e->vals[i->results[0]->id] = c_wrap_scalar(e, (uint8_t)a != (uint8_t)b, 1); return true; }
            if (strcmp(sym, "$ss5UInt8V1loiySbAB_ABtFZ") == 0)  { e->vals[i->results[0]->id] = c_wrap_scalar(e, (uint8_t)a < (uint8_t)b, 1); return true; }
            if (strcmp(sym, "$ss5UInt8V2leoiySbAB_ABtFZ") == 0) { e->vals[i->results[0]->id] = c_wrap_scalar(e, (uint8_t)a <= (uint8_t)b, 1); return true; }
            if (strcmp(sym, "$ss5UInt8V1goiySbAB_ABtFZ") == 0)  { e->vals[i->results[0]->id] = c_wrap_scalar(e, (uint8_t)a > (uint8_t)b, 1); return true; }
            if (strcmp(sym, "$ss5UInt8V2geoiySbAB_ABtFZ") == 0) { e->vals[i->results[0]->id] = c_wrap_scalar(e, (uint8_t)a >= (uint8_t)b, 1); return true; }
            if (strcmp(sym, "$sSd1poiyS2d_SdtFZ") == 0 || strcmp(sym, "$sSd1soiyS2d_SdtFZ") == 0 ||
                strcmp(sym, "$sSd1moiyS2d_SdtFZ") == 0 || strcmp(sym, "$sSd1doiyS2d_SdtFZ") == 0) {
                double x = 0, y = 0, z = 0;
                memcpy(&x, &a, 8); memcpy(&y, &b, 8);
                z = sym[5] == 'p' ? (x + y) : sym[5] == 's' ? (x - y) : sym[5] == 'm' ? (x * y) : (x / y);
                uint64_t rb = 0; memcpy(&rb, &z, 8);
                e->vals[i->results[0]->id] = c_wrap_scalar(e, rb, 64); return true;
            }
            if (strcmp(sym, "$sSf1poiyS2f_SftFZ") == 0 || strcmp(sym, "$sSf1soiyS2f_SftFZ") == 0 ||
                strcmp(sym, "$sSf1moiyS2f_SftFZ") == 0 || strcmp(sym, "$sSf1doiyS2f_SftFZ") == 0) {
                float x = 0, y = 0, z = 0;
                uint32_t u0 = (uint32_t)a, u1 = (uint32_t)b, rb = 0;
                memcpy(&x, &u0, 4); memcpy(&y, &u1, 4);
                z = sym[5] == 'p' ? (x + y) : sym[5] == 's' ? (x - y) : sym[5] == 'm' ? (x * y) : (x / y);
                memcpy(&rb, &z, 4);
                e->vals[i->results[0]->id] = c_wrap_scalar(e, rb, 32); return true;
            }
            if (strcmp(sym, "$sSb2eeoiySbSb_SbtFZ") == 0) { e->vals[i->results[0]->id] = c_wrap_scalar(e, (a & 1u) == (b & 1u), 1); return true; }
            if (strcmp(sym, "$sSb2neoiySbSb_SbtFZ") == 0) { e->vals[i->results[0]->id] = c_wrap_scalar(e, (a & 1u) != (b & 1u), 1); return true; }
        }
    }
    if (i->result_count == 0 && own == 5 && c_is_stdlib_addr_apply(i)) {
        const IrInst *cdef = i->operands[0]->def;
        IrValue *out_a = i->operands[1], *lhs_a = i->operands[2], *rhs_a = i->operands[3];
        uint32_t bits = 0, rbits = 0;
        bool is_signed = false, rsigned = false;
        if (!c_std_int_ty(out_a->ty, &bits, &is_signed)) return false;
        CMem *ml = cmem_resolve(e, &e->vals[lhs_a->id].addr);
        CMem *mr = cmem_resolve(e, &e->vals[rhs_a->id].addr);
        CMem *mo = cmem_resolve(e, &e->vals[out_a->id].addr);
        if (!ml || !mr || !mo || !ml->set || !mr->set) return false;
        uint64_t a = c_unwrap_scalar(ml->val, bits);
        uint64_t b = c_unwrap_scalar(mr->val, bits);
        uint64_t r = 0;
        if (cdef->op == IR_FUNCTION_REF_OP && cdef->at.func && cdef->at.func->symbol) {
            if (strcmp(cdef->at.func->symbol, "$ss17FixedWidthIntegerPsE2apoiyxx_xtFZ") == 0) r = e_mask(a + b, bits);
            else if (strcmp(cdef->at.func->symbol, "$ss17FixedWidthIntegerPsE2asoiyxx_xtFZ") == 0) r = e_mask(a - b, bits);
            else return false;
        } else if (cdef->op == IR_WITNESS_METHOD_OP && cdef->at.decl) {
            if (sv_eq_cstr(cdef->at.decl->name, "&*")) r = e_mask(a * b, bits);
            else if (sv_eq_cstr(cdef->at.decl->name, "<<") || sv_eq_cstr(cdef->at.decl->name, ">>")) {
                if (!c_std_int_ty(rhs_a->ty, &rbits, &rsigned)) return false;
                uint64_t sh = c_unwrap_scalar(mr->val, rbits);
                if (rsigned && e_sext(sh, rbits) < 0) return false;
                if (sh >= bits) return false;
                if (sv_eq_cstr(cdef->at.decl->name, "<<")) r = e_mask(a << sh, bits);
                else r = is_signed ? e_mask((uint64_t)(e_sext(a, bits) >> sh), bits) : (a >> sh);
            } else return false;
        } else {
            return false;
        }
        CVal res = c_wrap_scalar(e, r, bits);
        TvAddrKey ok = e->vals[out_a->id].addr;
        if (!c_slot_is_local(e, &ok)) {
            CEvent ev = {.kind = TV_EV_WRITE, .addr = ok, .arg_count = 1};
            ev.args[0] = res;
            ctrace_push(e, ev);
        }
        mo->val = res;
        cmem_set_all(mo, true);
        return true;
    }
    if (i->result_count == 0 && own == 4 && c_is_stdlib_addr_apply(i)) {
        const char *sym = i->operands[0]->def->at.func->symbol;
        IrValue *lhs_a = i->operands[1], *rhs = i->operands[2];
        CMem *ml = cmem_resolve(e, &e->vals[lhs_a->id].addr);
        if (!ml || !ml->set) return false;
        uint32_t bits = 0;
        bool is_signed = false;
        bool is_addr_rhs = strcmp(sym, "$ss17FixedWidthIntegerPsE3apeoiyyxz_xtFZ") == 0 ||
                           strcmp(sym, "$ss17FixedWidthIntegerPsE3aseoiyyxz_xtFZ") == 0 ||
                           strcmp(sym, "$ss17FixedWidthIntegerPsE3ameoiyyxz_xtFZ") == 0;
        CVal rv;
        if (is_addr_rhs) {
            if (!c_std_int_ty(lhs_a->ty, &bits, &is_signed)) return false;
            CMem *mr = cmem_resolve(e, &e->vals[rhs->id].addr);
            if (!mr || !mr->set) return false;
            rv = mr->val;
        } else {
            bits = (sym[3] == 'S' && sym[4] == 'f') ? 32u : 64u;
            rv = e->vals[rhs->id];
        }
        uint64_t a = c_unwrap_scalar(ml->val, bits);
        uint64_t b = c_unwrap_scalar(rv, bits);
        uint64_t r = 0;
            if (is_addr_rhs) {
            if (strcmp(sym, "$ss17FixedWidthIntegerPsE3apeoiyyxz_xtFZ") == 0) r = e_mask(a + b, bits);
            else if (strcmp(sym, "$ss17FixedWidthIntegerPsE3aseoiyyxz_xtFZ") == 0) r = e_mask(a - b, bits);
            else r = e_mask(a * b, bits);
        } else if (strcmp(sym, "$sSi2peoiyySiz_SitFZ") == 0 || strcmp(sym, "$sSi2seoiyySiz_SitFZ") == 0 ||
                   strcmp(sym, "$sSi2meoiyySiz_SitFZ") == 0) {
            int64_t sr = 0;
            bool ov = (strcmp(sym, "$sSi2peoiyySiz_SitFZ") == 0) ? __builtin_add_overflow((int64_t)a, (int64_t)b, &sr)
                    : (strcmp(sym, "$sSi2seoiyySiz_SitFZ") == 0) ? __builtin_sub_overflow((int64_t)a, (int64_t)b, &sr)
                    :                                              __builtin_mul_overflow((int64_t)a, (int64_t)b, &sr);
            if (ov) {
                ctrace_push(e, (CEvent){.kind = TV_EV_TRAP, .label = "arithmetic overflow"});
                e->stop = true;
                return true;
            }
            r = (uint64_t)sr;
        } else if (strcmp(sym, "$sSi2aeoiyySiz_SitFZ") == 0 || strcmp(sym, "$ss6UInt64V2aeoiyyABz_ABtFZ") == 0) {
            r = a & b;
        } else if (strcmp(sym, "$sSi2oeoiyySiz_SitFZ") == 0 || strcmp(sym, "$ss6UInt64V2oeoiyyABz_ABtFZ") == 0) {
            r = a | b;
        } else if (strcmp(sym, "$sSi2xeoiyySiz_SitFZ") == 0 || strcmp(sym, "$ss6UInt64V2xeoiyyABz_ABtFZ") == 0) {
            r = a ^ b;
        } else if (strcmp(sym, "$sSd2peoiyySdz_SdtFZ") == 0 || strcmp(sym, "$sSd2seoiyySdz_SdtFZ") == 0 ||
                   strcmp(sym, "$sSd2meoiyySdz_SdtFZ") == 0 || strcmp(sym, "$sSd2deoiyySdz_SdtFZ") == 0) {
            double x = 0, y = 0, z = 0;
            memcpy(&x, &a, 8); memcpy(&y, &b, 8);
            z = (strcmp(sym, "$sSd2peoiyySdz_SdtFZ") == 0) ? (x + y)
              : (strcmp(sym, "$sSd2seoiyySdz_SdtFZ") == 0) ? (x - y)
              : (strcmp(sym, "$sSd2meoiyySdz_SdtFZ") == 0) ? (x * y)
              :                                              (x / y);
            memcpy(&r, &z, 8);
        } else if (strcmp(sym, "$sSf2peoiyySfz_SftFZ") == 0 || strcmp(sym, "$sSf2seoiyySfz_SftFZ") == 0 ||
                   strcmp(sym, "$sSf2meoiyySfz_SftFZ") == 0 || strcmp(sym, "$sSf2deoiyySfz_SftFZ") == 0) {
            float x = 0, y = 0, z = 0;
            uint32_t u0 = (uint32_t)a, u1 = (uint32_t)b, rb = 0;
            memcpy(&x, &u0, 4); memcpy(&y, &u1, 4);
            z = (strcmp(sym, "$sSf2peoiyySfz_SftFZ") == 0) ? (x + y)
              : (strcmp(sym, "$sSf2seoiyySfz_SftFZ") == 0) ? (x - y)
              : (strcmp(sym, "$sSf2meoiyySfz_SftFZ") == 0) ? (x * y)
              :                                              (x / y);
            memcpy(&rb, &z, 4);
            r = rb;
        } else {
            return false;
        }
        CVal res = c_wrap_scalar(e, r, bits);
        TvAddrKey ok = e->vals[lhs_a->id].addr;
        if (!c_slot_is_local(e, &ok)) {
            CEvent ev = {.kind = TV_EV_WRITE, .addr = ok, .arg_count = 1};
            ev.args[0] = res;
            ctrace_push(e, ev);
        }
        ml->val = res;
        cmem_set_all(ml, true);
        return true;
    }
    return false;
}

/* Tests can provide a fixed buffer as a tuple of equally spaced elements.
 * Normalize nested indices to the same locations as direct projections. */
static bool c_tuple_index(CEnv *e, const IrInst *i) {
    CVal base = e->vals[i->operands[0]->id], offset = e->vals[i->operands[1]->id];
    if (base.kind != CV_ADDR || !base.addr.path_len || offset.kind != CV_INT) return false;
    TvAddrKey k = base.addr;
    uint32_t first = k.path[--k.path_len];
    CMem *parent = cmem_resolve(e, &k);
    if (!parent || !ty_is(parent->ty, TY_TUPLE) || first >= parent->count ||
        offset.num >= parent->count - first) return false;
    for (uint32_t j = 0; j < parent->count; ++j)
        if (parent->parts[j].ty != i->results[0]->ty) return false;
    k.path[k.path_len++] = first + (uint32_t)offset.num;
    e->vals[i->results[0]->id] = (CVal){.kind = CV_ADDR, .addr = k};
    return true;
}

static void c_run_func(CEnv *e) {
    const IrFunc *f = e->f;
    if (!f || !f->blocks.count) return;
    e->vals = ONE_NEW_N(e->arena, CVal, f->value_count + 1);
    e->local_stack = c_find_local_stacks(f, e->arena, e->flags);
    e->local_stack_cap = f->value_count;
    e->next_local_alloc_id = 0x80000000u;

    IrBlock *bb = f->blocks.items[0];
    bool have_first_addr = false;
    bool aliased_second = false;
    TvAddrKey first_addr_key = {0};
    const Ty *first_addr_ty = NULL;
    for (uint32_t p = 0; p < bb->params.count; p++) {
        IrValue *pv = bb->params.items[p];
        if (pv->is_addr) {
            if ((e->flags & TV_F_ALIAS_FIRST_TWO_ADDRS) && have_first_addr && !aliased_second &&
                pv->ty == first_addr_ty) {
                aliased_second = true;
                e->vals[pv->id] = (CVal){.kind = CV_ADDR, .addr = first_addr_key};
                continue;
            }
            TvAddrKey k = {.kind = 3, .base_id = p + 1};
            if (!have_first_addr) {
                have_first_addr = true;
                first_addr_key = k;
                first_addr_ty = pv->ty;
            }
            CSlot *sl = ONE_NEW(e->arena, CSlot);
            sl->key = k;
            sl->mem = ONE_NEW(e->arena, CMem);
            cmem_shape(e, sl->mem, pv->ty);
            sl->next = e->slots;
            e->slots = sl;
            e->vals[pv->id] = (CVal){.kind = CV_ADDR, .addr = k};
        } else if (pv->own == IR_OWNED) {
            CObj *o = cobj_new(e, pv->ty, false, false);
            e->vals[pv->id] = (CVal){.kind = CV_OBJ, .obj_id = o->id};
        } else if (pv->own == IR_GUARANTEED) {
            CObj *o = cobj_new(e, pv->ty, false, true);
            e->vals[pv->id] = (CVal){.kind = CV_OBJ, .obj_id = o->id};
        } else {
            uint64_t iv = p < e->ninputs ? e->inputs[p] : tv_rng_next(&e->rng);
            uint32_t sbits = 0; bool ssigned = false;
            if (c_std_int_ty(pv->ty, &sbits, &ssigned)) {
                e->vals[pv->id] = c_wrap_scalar(e, iv, sbits);
            } else if (pv->ty && ty_decl(pv->ty) && ty_decl(pv->ty)->kind == DCL_STRUCT &&
                       ty_decl(pv->ty)->parent && sv_eq_cstr(ty_decl(pv->ty)->parent->name, "Swift") &&
                       sv_eq_cstr(ty_decl(pv->ty)->name, "Bool")) {
                e->vals[pv->id] = c_wrap_scalar(e, iv, 1);
            } else {
                e->vals[pv->id] = (CVal){.kind = CV_INT, .num = e_mask(iv, e_ty_bits(pv->ty))};
            }
        }
    }

    uint32_t steps = 0;
    while (bb && !e->stop) {
        if (++steps > 2000) {
            ctrace_push(e, (CEvent){.kind = TV_EV_TIMEOUT});
            return;
        }
        IrBlock *next = NULL;
        for (const IrInst *i = bb->first; i && !e->stop; i = i->next) {
            switch (i->op) {
            case IR_INTEGER_LITERAL_OP:
                e->vals[i->results[0]->id] = (CVal){
                    .kind = CV_INT, .num = e_mask(e_parse_dec(i->at.text), e_ty_bits(i->results[0]->ty))
                };
                break;
            case IR_FLOAT_LITERAL_OP:
                e->vals[i->results[0]->id] = (CVal){.kind = CV_INT, .num = i->at.number};
                break;
            case IR_STRING_LITERAL_OP: {
                uint64_t h = e_hash64(UINT64_C(0xcbf29ce484222325), i->at.number);
                for (uint32_t k = 0; k < i->at.text.len; k++) {
                    h = (h ^ (uint8_t)i->at.text.ptr[k]) * UINT64_C(1099511628211);
                }
                e->vals[i->results[0]->id] = (CVal){.kind = CV_INT, .num = h};
                break;
            }
            case IR_METATYPE_OP:
                e->vals[i->results[0]->id] = (CVal){
                    .kind = CV_INT, .num = e_hash64((uint64_t)(uintptr_t)i->at.ty, i->at.number)
                };
                break;
            case IR_FUNCTION_REF_OP:
                e->vals[i->results[0]->id] = (CVal){.kind = CV_FUNC, .func = i->at.func};
                break;
            case IR_UNDEF_OP:
                e->vals[i->results[0]->id] = (CVal){.kind = CV_INT, .num = 0};
                break;
            case IR_COPY_VALUE_OP: {
                CVal v = e->vals[i->operands[0]->id];
                if (i->results[0]->own != IR_NONE) c_retain(e, v);
                e->vals[i->results[0]->id] = v;
                break;
            }
            case IR_BEGIN_BORROW_OP: {
                CVal v = e->vals[i->operands[0]->id];
                if (v.kind == CV_OBJ) {
                    CObj *o = cobj_find(e, v.obj_id);
                    if (!o || o->freed) {
                        ctrace_push(e, (CEvent){.kind = TV_EV_USE_AFTER_FREE, .obj_id = v.obj_id});
                        e->stop = true;
                    }
                }
                e->vals[i->results[0]->id] = v;
                break;
            }
            case IR_END_BORROW_OP:
            case IR_END_ACCESS_OP:
            case IR_DEBUG_VALUE_OP:
            case IR_FIX_LIFETIME_OP:
                break;
            case IR_MOVE_VALUE_OP:
            case IR_UPCAST_OP:
            case IR_UNCHECKED_REF_CAST_OP:
            case IR_UNCHECKED_ADDR_CAST_OP:
            case IR_UNCHECKED_BITCAST_OP:
            case IR_UNCHECKED_OWNERSHIP_OP:
            case IR_VALUE_CAST_OP:
            case IR_CONVERT_FUNCTION_OP:
            case IR_BEGIN_ACCESS_OP:
                e->vals[i->results[0]->id] = e->vals[i->operands[0]->id];
                break;
            case IR_DESTROY_VALUE_OP:
                c_release(e, e->vals[i->operands[0]->id]);
                break;
            case IR_ALLOC_STACK_OP: {
                bool is_loc = (e->flags & TV_F_IGNORE_LOCAL_WRITES) &&
                              i->results[0]->id < e->local_stack_cap &&
                              e->local_stack[i->results[0]->id];
                TvAddrKey k = {.kind = 0, .base_id = is_loc ? ++e->next_local_alloc_id : ++e->next_alloc_id};
                CSlot *sl = ONE_NEW(e->arena, CSlot);
                sl->key = k;
                sl->local_only = is_loc;
                sl->mem = ONE_NEW(e->arena, CMem);
                cmem_shape(e, sl->mem, i->at.ty);
                sl->next = e->slots;
                e->slots = sl;
                e->vals[i->results[0]->id] = (CVal){.kind = CV_ADDR, .addr = k};
                break;
            }
            case IR_DEALLOC_STACK_OP: {
                CVal av = e->vals[i->operands[0]->id];
                CSlot *sl = cslot_find(e, &av.addr);
                if (sl) {
                    if (cmem_any_obj_set(sl->mem)) ctrace_push(e, (CEvent){.kind = TV_EV_LEAK, .addr = av.addr});
                    sl->dead = true;
                }
                break;
            }
            case IR_ALLOC_BOX_OP: {
                CObj *box = cobj_new(e, i->at.ty, true, false);
                if ((e->flags & TV_F_IGNORE_LOCAL_WRITES) && i->result_count == 1)
                    box->local_only = c_is_local_box_def(e->f, i->results[0], e->flags);
                box->alloc_id = box->local_only ? ++e->next_local_alloc_id : ++e->next_alloc_id;
                e->vals[i->results[0]->id] = (CVal){.kind = CV_OBJ, .obj_id = box->id};
                break;
            }
            case IR_PROJECT_BOX_OP: {
                CVal bv = e->vals[i->operands[0]->id];
                e->vals[i->results[0]->id] = (CVal){.kind = CV_ADDR, .addr = {.kind = 1, .base_id = bv.obj_id}};
                break;
            }
            case IR_DEALLOC_BOX_OP: {
                CVal bv = e->vals[i->operands[0]->id];
                CObj *box = cobj_find(e, bv.obj_id);
                if (box && box->mem && cmem_any_obj_set(box->mem)) {
                    ctrace_push(e, (CEvent){.kind = TV_EV_LEAK, .obj_id = box->id});
                }
                c_release(e, bv);
                break;
            }
            case IR_STRUCT_ELEMENT_ADDR_OP: {
                CVal base = e->vals[i->operands[0]->id];
                TvAddrKey k = base.addr;
                if (k.path_len < TV_MAX_PATH) k.path[k.path_len++] = e_field_idx(e->w, i->operands[0]->ty, i->at.decl);
                e->vals[i->results[0]->id] = (CVal){.kind = CV_ADDR, .addr = k};
                break;
            }
            case IR_TUPLE_ELEMENT_ADDR_OP: {
                CVal base = e->vals[i->operands[0]->id];
                TvAddrKey k = base.addr;
                if (k.path_len < TV_MAX_PATH) k.path[k.path_len++] = i->at.index;
                e->vals[i->results[0]->id] = (CVal){.kind = CV_ADDR, .addr = k};
                break;
            }
            case IR_REF_ELEMENT_ADDR_OP: {
                CVal base = e->vals[i->operands[0]->id];
                TvAddrKey k = {.kind = 2, .base_id = base.obj_id, .path_len = 1};
                k.path[0] = e_field_idx(e->w, i->operands[0]->ty, i->at.decl);
                e->vals[i->results[0]->id] = (CVal){.kind = CV_ADDR, .addr = k};
                break;
            }
            case IR_STORE_OP: {
                CVal v = e->vals[i->operands[0]->id];
                CVal av = e->vals[i->operands[1]->id];
                if (!c_slot_is_local(e, &av.addr)) {
                    CEvent ev = {.kind = TV_EV_WRITE, .addr = c_norm_ev_addr(e, av.addr), .arg_count = 1};
                    ev.args[0] = v;
                    ctrace_push(e, ev);
                }
                CMem *m = cmem_resolve(e, &av.addr);
                if (m) {
                    if ((i->at.flags & IR_F_ASSIGN) && m->set) cmem_destroy(e, m);
                    m->val = v;
                    cmem_set_all(m, true);
                }
                break;
            }
            case IR_LOAD_OP:
            case IR_LOAD_BORROW_OP: {
                CVal av = e->vals[i->operands[0]->id];
                CMem *m = cmem_resolve(e, &av.addr);
                if (m && m->set && m->val.kind != CV_NONE && (!m->has_parts || m->val.kind == CV_PARTS)) {
                    CVal v = m->val;
                    if (i->op == IR_LOAD_OP && (i->at.flags & IR_F_TAKE)) {
                        cmem_set_all(m, false);
                        m->val = (CVal){0};
                    } else if (i->op == IR_LOAD_OP && (i->at.flags & IR_F_COPY)) {
                        c_retain(e, v);
                    }
                    e->vals[i->results[0]->id] = v;
                } else if (e_is_ref_like(e->w, i->results[0]->ty)) {
                    CObj *o = cobj_new(e, i->results[0]->ty, false, i->op == IR_LOAD_BORROW_OP);
                    e->vals[i->results[0]->id] = (CVal){.kind = CV_OBJ, .obj_id = o->id};
                } else {
                    e->vals[i->results[0]->id] = (CVal){
                        .kind = CV_INT, .num = e_mask(tv_rng_next(&e->rng), e_ty_bits(i->results[0]->ty))
                    };
                }
                break;
            }
            case IR_COPY_ADDR_OP: {
                CVal from = e->vals[i->operands[0]->id];
                CVal to = e->vals[i->operands[1]->id];
                CMem *ms = cmem_resolve(e, &from.addr);
                CMem *md = cmem_resolve(e, &to.addr);
                CVal v = (ms && ms->set) ? ms->val : (CVal){.kind = CV_INT, .num = 0};
                if (ms && (i->at.flags & IR_F_TAKE)) { cmem_set_all(ms, false); ms->val = (CVal){0}; }
                else if (v.kind == CV_OBJ) c_retain(e, v);
                CEvent ev = {.kind = TV_EV_WRITE, .addr = c_norm_ev_addr(e, to.addr), .arg_count = 1};
                ev.args[0] = v;
                ctrace_push(e, ev);
                if (md) {
                    if (!(i->at.flags & IR_F_INIT) && md->set) cmem_destroy(e, md);
                    md->val = v;
                    cmem_set_all(md, true);
                }
                break;
            }
            case IR_DESTROY_ADDR_OP: {
                CVal av = e->vals[i->operands[0]->id];
                CMem *m = cmem_resolve(e, &av.addr);
                if (m) cmem_destroy(e, m);
                break;
            }
            case IR_STRUCT_OP:
            case IR_TUPLE_OP: {
                CVal *parts = ONE_NEW_N(e->arena, CVal, i->operand_count + 1);
                for (uint32_t k = 0; k < i->operand_count; k++) parts[k] = e->vals[i->operands[k]->id];
                e->vals[i->results[0]->id] = (CVal){.kind = CV_PARTS, .parts = parts, .count = i->operand_count};
                break;
            }
            case IR_STRUCT_EXTRACT_OP: {
                CVal base = e->vals[i->operands[0]->id];
                uint32_t idx = e_field_idx(e->w, i->operands[0]->ty, i->at.decl);
                e->vals[i->results[0]->id] = (base.kind == CV_PARTS && idx < base.count)
                                             ? base.parts[idx] : (CVal){.kind = CV_INT, .num = 0};
                break;
            }
            case IR_TUPLE_EXTRACT_OP: {
                CVal base = e->vals[i->operands[0]->id];
                uint32_t idx = i->at.index;
                e->vals[i->results[0]->id] = (base.kind == CV_PARTS && idx < base.count)
                                             ? base.parts[idx] : (CVal){.kind = CV_INT, .num = 0};
                break;
            }
            case IR_ENUM_OP: {
                CVal *pl = NULL;
                uint32_t cnt = 0;
                if (i->operand_count) { pl = ONE_NEW(e->arena, CVal); *pl = e->vals[i->operands[0]->id]; cnt = 1; }
                e->vals[i->results[0]->id] = (CVal){.kind = CV_ENUM, .enum_case = i->at.decl, .parts = pl, .count = cnt};
                break;
            }
            case IR_SELECT_ENUM_OP: {
                CVal ev = e->vals[i->operands[0]->id];
                CVal picked = {.kind = CV_INT, .num = 0};
                bool found = false;
                if (ev.kind == CV_ENUM) {
                    CVal def_v = {.kind = CV_INT, .num = 0};
                    bool has_def = false;
                    for (uint32_t k = 0; k < i->at.case_count && k + 1 < i->operand_count; k++) {
                        const IrCase *c = &i->at.cases[k];
                        if (c->is_default) { def_v = e->vals[i->operands[k + 1]->id]; has_def = true; }
                        else if (c->decl == ev.enum_case) {
                            picked = e->vals[i->operands[k + 1]->id];
                            found = true;
                            break;
                        }
                    }
                    if (!found && has_def) picked = def_v;
                }
                e->vals[i->results[0]->id] = picked;
                break;
            }
            case IR_BUILTIN_OP: {
                CVal r = c_eval_builtin(e, i);
                if (i->result_count) e->vals[i->results[0]->id] = r;
                break;
            }
            case IR_COND_FAIL_OP: {
                CVal cv = e->vals[i->operands[0]->id];
                if (cv.num != 0) {
                    ctrace_push(e, (CEvent){
                        .kind = TV_EV_TRAP,
                        .label = i->at.text.len ? one_printf(e->arena, "%.*s", (int)i->at.text.len, i->at.text.ptr) : "cond_fail"
                    });
                    e->stop = true;
                }
                break;
            }
            case IR_APPLY_OP: {
                CVal fv = e->vals[i->operands[0]->id];
                const IrFunc *callee = fv.kind == CV_FUNC ? fv.func : NULL;
                if (c_try_model_stdlib(e, i, callee)) break;
                uint32_t ac = i->operand_count > 1 ? i->operand_count - 1 : 0;
                CEvent ev = {.kind = TV_EV_CALL, .label = callee ? callee->symbol : "<indirect>"};
                ev.arg_count = ac < TV_MAX_ARGS ? ac : TV_MAX_ARGS;
                for (uint32_t k = 0; k < ac; k++) {
                    CVal av = e->vals[i->operands[k + 1]->id];
                    if (k < TV_MAX_ARGS) {
                        ev.args[k] = av;
                        if (av.kind == CV_ADDR) ev.args[k].addr = c_norm_ev_addr(e, av.addr);
                    }
                    if (callee && callee->sig && k < callee->sig->param_count &&
                        callee->sig->params[k].conv == IR_IN_OWNED) {
                        c_release(e, av);
                    }
                }
                ctrace_push(e, ev);
                if (e->stop) break;
                c_clobber_nonlocal_mem(e);
                if (i->result_count) {
                    const IrValue *rv = i->results[0];
                    if (rv->own == IR_OWNED || e_is_ref_like(e->w, rv->ty)) {
                        CObj *o = cobj_new(e, rv->ty, false, false);
                        e->vals[rv->id] = (CVal){.kind = CV_OBJ, .obj_id = o->id};
                    } else {
                        uint64_t h = e_hash64(++e->call_seq, tv_rng_next(&e->rng));
                        e->vals[rv->id] = (CVal){.kind = CV_INT, .num = e_mask(h, e_ty_bits(rv->ty))};
                    }
                }
                break;
            }
            case IR_TRY_APPLY_OP: {
                CVal fv = e->vals[i->operands[0]->id];
                const IrFunc *callee = fv.kind == CV_FUNC ? fv.func : NULL;
                uint32_t own_ops = ir_own_operands(i);
                uint32_t ac = own_ops > 1 ? own_ops - 1 : 0;
                CEvent ev = {.kind = TV_EV_CALL, .label = callee ? callee->symbol : "<indirect>"};
                ev.arg_count = ac < TV_MAX_ARGS ? ac : TV_MAX_ARGS;
                for (uint32_t k = 0; k < ac; k++) {
                    CVal av = e->vals[i->operands[k + 1]->id];
                    if (k < TV_MAX_ARGS) {
                        ev.args[k] = av;
                        if (av.kind == CV_ADDR) ev.args[k].addr = c_norm_ev_addr(e, av.addr);
                    }
                    if (callee && callee->sig && k < callee->sig->param_count &&
                        callee->sig->params[k].conv == IR_IN_OWNED) {
                        c_release(e, av);
                    }
                }
                ctrace_push(e, ev);
                c_clobber_nonlocal_mem(e);
                uint32_t which = (uint32_t)(tv_rng_next(&e->rng) & 1u);
                IrBlock *to = i->at.succs[which].block;
                if (to->params.count) {
                    const IrValue *pv = to->params.items[0];
                    if (which == 1 || pv->own == IR_OWNED || e_is_ref_like(e->w, pv->ty)) {
                        CObj *o = cobj_new(e, pv->ty, false, false);
                        e->vals[pv->id] = (CVal){.kind = CV_OBJ, .obj_id = o->id};
                    } else {
                        e->vals[pv->id] = (CVal){.kind = CV_INT, .num = e_mask(tv_rng_next(&e->rng), e_ty_bits(pv->ty))};
                    }
                }
                next = to;
                break;
            }
            case IR_BR_OP: {
                const IrSucc *s = &i->at.succs[0];
                CVal tmp[16];
                uint32_t n = s->count < 16 ? s->count : 16;
                for (uint32_t k = 0; k < n; k++) tmp[k] = e->vals[i->operands[s->first + k]->id];
                for (uint32_t k = 0; k < n && k < s->block->params.count; k++) {
                    e->vals[s->block->params.items[k]->id] = tmp[k];
                }
                next = s->block;
                break;
            }
            case IR_COND_BR_OP: {
                uint32_t which = e->vals[i->operands[0]->id].num ? 0u : 1u;
                const IrSucc *s = &i->at.succs[which];
                CVal tmp[16];
                uint32_t n = s->count < 16 ? s->count : 16;
                for (uint32_t k = 0; k < n; k++) tmp[k] = e->vals[i->operands[s->first + k]->id];
                for (uint32_t k = 0; k < n && k < s->block->params.count; k++) {
                    e->vals[s->block->params.items[k]->id] = tmp[k];
                }
                next = s->block;
                break;
            }
            case IR_SWITCH_VALUE_OP: {
                uint64_t val = e->vals[i->operands[0]->id].num;
                uint32_t pick = i->at.succ_count - 1;
                for (uint32_t k = 0; k < i->at.case_count && k < i->at.succ_count; k++) {
                    if (i->at.cases[k].is_default) { pick = k; continue; }
                    if (i->at.cases[k].number == val) { pick = k; break; }
                }
                const IrSucc *s = &i->at.succs[pick];
                CVal tmp[16];
                uint32_t n = s->count < 16 ? s->count : 16;
                for (uint32_t k = 0; k < n; k++) tmp[k] = e->vals[i->operands[s->first + k]->id];
                for (uint32_t k = 0; k < n && k < s->block->params.count; k++) {
                    e->vals[s->block->params.items[k]->id] = tmp[k];
                }
                next = s->block;
                break;
            }
            case IR_SWITCH_ENUM_OP: {
                CVal ev = e->vals[i->operands[0]->id];
                uint32_t pick = i->at.succ_count - 1;
                if (ev.kind == CV_ENUM) {
                    for (uint32_t k = 0; k < i->at.case_count; k++) {
                        if (i->at.cases[k].is_default) { pick = k; continue; }
                        if (i->at.cases[k].decl == ev.enum_case) {
                            pick = k;
                            break;
                        }
                    }
                } else {
                    pick = (uint32_t)(tv_rng_next(&e->rng) % i->at.succ_count);
                }
                const IrSucc *edge = &i->at.succs[pick];
                IrBlock *to = edge->block;
                uint32_t first = to->params.count - edge->count;
                CVal small[16];
                CVal *args = edge->count <= 16 ? small : ONE_NEW_N(e->arena, CVal, edge->count);
                for (uint32_t k = 0; k < edge->count; k++)
                    args[k] = e->vals[i->operands[edge->first + k]->id];
                if (first && i->at.cases[pick].is_default)
                    e->vals[to->params.items[0]->id] = ev;
                else if (first && ev.kind == CV_ENUM && ev.count && ev.parts)
                    e->vals[to->params.items[0]->id] = ev.parts[0];
                for (uint32_t k = 0; k < edge->count; k++)
                    e->vals[to->params.items[first + k]->id] = args[k];
                next = to;
                break;
            }
            case IR_RETURN_OP: {
                CEvent ev = {.kind = TV_EV_RETURN, .arg_count = i->operand_count < TV_MAX_ARGS ? i->operand_count : TV_MAX_ARGS};
                for (uint32_t k = 0; k < i->operand_count; k++) {
                    CVal rv = e->vals[i->operands[k]->id];
                    if (k < TV_MAX_ARGS) ev.args[k] = rv;
                    if (i->operands[k]->own == IR_OWNED && rv.kind == CV_OBJ) {
                        CObj *o = cobj_find(e, rv.obj_id);
                        if (!o || o->freed || o->rc == 0) {
                            ctrace_push(e, (CEvent){.kind = TV_EV_USE_AFTER_FREE, .obj_id = rv.obj_id});
                        } else {
                            o->rc--;
                        }
                    }
                }
                ctrace_push(e, ev);
                c_check_leaks(e);
                e->stop = true;
                break;
            }
            case IR_THROW_OP: {
                CEvent ev = {.kind = TV_EV_THROW, .arg_count = i->operand_count ? 1 : 0};
                if (i->operand_count) {
                    CVal tv = e->vals[i->operands[0]->id];
                    ev.args[0] = tv;
                    if (tv.kind == CV_OBJ) {
                        CObj *o = cobj_find(e, tv.obj_id);
                        if (o && !o->freed && o->rc > 0) o->rc--;
                    }
                }
                ctrace_push(e, ev);
                c_check_leaks(e);
                e->stop = true;
                break;
            }
            case IR_UNREACHABLE_OP:
                ctrace_push(e, (CEvent){.kind = TV_EV_UNREACHABLE});
                e->stop = true;
                break;
            case IR_INDEX_ADDR_OP:
                if (e->flags & TV_F_TUPLE_BUFFER) {
                    if (c_tuple_index(e, i)) break;
                    e->invalid_index = true;
                    return;
                }
                [[fallthrough]];
            default:
                if (i->result_count) {
                    for (uint32_t r = 0; r < i->result_count; r++) {
                        e->vals[i->results[r]->id] = (CVal){.kind = CV_INT, .num = 0};
                    }
                }
                break;
            }
        }
        bb = next;
    }
}

static bool cval_eq(const CVal *a, const CVal *b) {
    if (a->kind != b->kind) return false;
    switch (a->kind) {
    case CV_NONE: return true;
    case CV_INT:  return a->num == b->num;
    case CV_OBJ:  return a->obj_id == b->obj_id;
    case CV_ADDR: return e_addr_eq(&a->addr, &b->addr);
    case CV_FUNC: return strcmp(a->func ? a->func->symbol : "", b->func ? b->func->symbol : "") == 0;
    case CV_PARTS:
        if (a->count != b->count) return false;
        for (uint32_t i = 0; i < a->count; i++) {
            if (!cval_eq(&a->parts[i], &b->parts[i])) return false;
        }
        return true;
    case CV_ENUM:
        if (a->enum_case != b->enum_case || a->count != b->count) return false;
        for (uint32_t i = 0; i < a->count; i++) {
            if (!cval_eq(&a->parts[i], &b->parts[i])) return false;
        }
        return true;
    default: return false;
    }
}

static bool ctrace_eq(const CTrace *tb, const CTrace *ta, uint32_t seed_idx, TvResult *res) {
    uint32_t min_n = tb->count < ta->count ? tb->count : ta->count;
    for (uint32_t i = 0; i < min_n; i++) {
        const CEvent *eb = &tb->items[i], *ea = &ta->items[i];
        res->events_checked++;
        if (eb->kind != ea->kind) {
            snprintf(res->why, sizeof res->why,
                     "exec seed[%u] event[%u] kind mismatch: before=%s after=%s",
                     seed_idx, i, tv_ev_name(eb->kind), tv_ev_name(ea->kind));
            return false;
        }
        switch (eb->kind) {
        case TV_EV_CALL:
            if (strcmp(eb->label ? eb->label : "", ea->label ? ea->label : "") != 0) {
                snprintf(res->why, sizeof res->why,
                         "exec seed[%u] event[%u] call target mismatch: %s vs %s",
                         seed_idx, i, eb->label ? eb->label : "", ea->label ? ea->label : "");
                return false;
            }
            if (eb->arg_count != ea->arg_count) {
                snprintf(res->why, sizeof res->why, "exec seed[%u] event[%u] call arity mismatch", seed_idx, i);
                return false;
            }
            for (uint32_t k = 0; k < eb->arg_count; k++) {
                if (!cval_eq(&eb->args[k], &ea->args[k])) {
                    snprintf(res->why, sizeof res->why,
                             "exec seed[%u] event[%u] call %s arg[%u] mismatch (%" PRIu64 " vs %" PRIu64 ")",
                             seed_idx, i, eb->label ? eb->label : "", k, eb->args[k].num, ea->args[k].num);
                    return false;
                }
            }
            break;
        case TV_EV_WRITE:
            if (!e_addr_eq(&eb->addr, &ea->addr)) {
                snprintf(res->why, sizeof res->why, "exec seed[%u] event[%u] write address mismatch", seed_idx, i);
                return false;
            }
            if (!cval_eq(&eb->args[0], &ea->args[0])) {
                snprintf(res->why, sizeof res->why,
                         "exec seed[%u] event[%u] write value mismatch (%" PRIu64 " vs %" PRIu64 ")",
                         seed_idx, i, eb->args[0].num, ea->args[0].num);
                return false;
            }
            break;
        case TV_EV_TRAP:
            if (strcmp(eb->label ? eb->label : "", ea->label ? ea->label : "") != 0) {
                snprintf(res->why, sizeof res->why, "exec seed[%u] event[%u] trap mismatch", seed_idx, i);
                return false;
            }
            break;
        case TV_EV_FREE:
        case TV_EV_LEAK:
        case TV_EV_DOUBLE_FREE:
        case TV_EV_USE_AFTER_FREE:
            if (eb->obj_id != ea->obj_id) {
                snprintf(res->why, sizeof res->why,
                         "exec seed[%u] event[%u] %s object mismatch (%u vs %u)",
                         seed_idx, i, tv_ev_name(eb->kind), eb->obj_id, ea->obj_id);
                return false;
            }
            break;
        case TV_EV_RETURN:
        case TV_EV_THROW:
            if (eb->arg_count != ea->arg_count) {
                snprintf(res->why, sizeof res->why, "exec seed[%u] event[%u] %s arity mismatch",
                         seed_idx, i, tv_ev_name(eb->kind));
                return false;
            }
            for (uint32_t k = 0; k < eb->arg_count; k++) {
                if (!cval_eq(&eb->args[k], &ea->args[k])) {
                    snprintf(res->why, sizeof res->why,
                             "exec seed[%u] event[%u] %s value[%u] mismatch (%" PRIu64 " vs %" PRIu64 ")",
                             seed_idx, i, tv_ev_name(eb->kind), k, eb->args[k].num, ea->args[k].num);
                    return false;
                }
            }
            break;
        case TV_EV_TIMEOUT:
            res->hit_timeout = true;
            break;
        default:
            break;
        }
    }
    if (tb->count != ta->count) {
        snprintf(res->why, sizeof res->why,
                 "exec seed[%u] trace length mismatch (before=%u after=%u)",
                 seed_idx, tb->count, ta->count);
        return false;
    }
    return true;
}

TvResult tv_check_exec_with(World *w, const IrFunc *before, const IrFunc *after,
                            uint32_t seeds, uint64_t base_seed, uint32_t flags) {
    TvResult res = {.ok = true};
    res.insts_before = tv_count_insts(before);
    res.insts_after = tv_count_insts(after);
    res.insts_removed = res.insts_before > res.insts_after ? res.insts_before - res.insts_after : 0;

    static const uint64_t corners[] = {
        0, 1, UINT64_MAX, 2, UINT64_MAX - 1, 3, 5, 7, 15,
        0x7fffffffffffffffULL, 0x8000000000000000ULL, 0x7fffffff, 0x80000000ULL
    };
    const uint32_t nc = (uint32_t)(sizeof corners / sizeof *corners);

    Arena arena;
    arena_init(&arena, 64u * 1024u);

    uint64_t rng = base_seed ? base_seed : UINT64_C(0x1337c0de5eedcafe);
    for (uint32_t s = 0; s < seeds; s++) {
        uint64_t inputs[8] = {0};
        for (uint32_t p = 0; p < 8; p++) {
            inputs[p] = s < nc ? corners[(s + p * 3) % nc] : tv_rng_next(&rng);
        }
        uint64_t oracle_seed = tv_rng_next(&rng);
        if (oracle_seed == 0) oracle_seed = 1;

        arena_reset(&arena);
        CEnv eb = {.w = w, .f = before, .arena = &arena, .flags = flags,
                   .rng = oracle_seed, .inputs = inputs, .ninputs = 8};
        CEnv ea = {.w = w, .f = after, .arena = &arena, .flags = flags,
                   .rng = oracle_seed, .inputs = inputs, .ninputs = 8};
        c_run_func(&eb);
        c_run_func(&ea);
        if (eb.invalid_index || ea.invalid_index) {
            snprintf(res.why, sizeof res.why, "exec seed[%u] invalid tuple buffer index", s);
            res.ok = false;
            arena_free(&arena);
            return res;
        }

        res.paths_checked++;
        if (!ctrace_eq(&eb.trace, &ea.trace, s, &res)) {
            res.ok = false;
            arena_free(&arena);
            return res;
        }
    }

    arena_free(&arena);
    return res;
}

TvResult tv_check_exec(World *w, const IrFunc *before, const IrFunc *after,
                       uint32_t seeds, uint64_t base_seed) {
    return tv_check_exec_with(w, before, after, seeds, base_seed, TV_F_NONE);
}

TvResult tv_validate_with(World *w, const IrFunc *before, const IrFunc *after,
                          uint32_t sym_paths, uint32_t exec_seeds, uint64_t base_seed,
                          uint32_t flags) {
    TvResult sr = tv_check_sym_with(w, before, after, sym_paths, 4, flags);
    if (!sr.ok) return sr;
    TvResult er = tv_check_exec_with(w, before, after, exec_seeds, base_seed, flags);
    er.sym_proofs = sr.sym_proofs;
    er.bv_checks = sr.bv_checks;
    er.paths_checked += sr.paths_checked;
    er.events_checked += sr.events_checked;
    er.hit_timeout |= sr.hit_timeout;
    return er;
}

TvResult tv_validate(World *w, const IrFunc *before, const IrFunc *after,
                     uint32_t sym_paths, uint32_t exec_seeds, uint64_t base_seed) {
    return tv_validate_with(w, before, after, sym_paths, exec_seeds, base_seed, TV_F_NONE);
}
