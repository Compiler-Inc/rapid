/*
 * tv_sym.c: Alive2-style hash-consed symbolic translation validator for one/ir_opt.c.
 *
 * Symbolically executes IR_before and IR_after across bounded CFG paths (with loop unrolling),
 * normalizes pure expressions in a hash-consed DAG, tracks exact ordered side effects
 * (calls + args, memory writes + order, traps + division guards, error throws, last-release
 * ownership order, leaks, double frees, use-after-free), and compares traces symbolically.
 */
#include "tv.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Shared utilities ---- */

uint64_t tv_rng_next(uint64_t *state) {
    uint64_t x = *state;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    *state = x;
    return x * UINT64_C(0x2545f4914f6cdd1d);
}

uint32_t tv_count_insts(const IrFunc *f) {
    if (!f) return 0;
    uint32_t n = 0;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) n++;
    }
    return n;
}

const char *tv_ev_name(TvEvKind k) {
    switch (k) {
    case TV_EV_CALL: return "call";
    case TV_EV_WRITE: return "write";
    case TV_EV_TRAP: return "trap";
    case TV_EV_TRAP_CHECK: return "trap_check";
    case TV_EV_FREE: return "free";
    case TV_EV_THROW: return "throw";
    case TV_EV_RETURN: return "return";
    case TV_EV_UNREACHABLE: return "unreachable";
    case TV_EV_LEAK: return "leak";
    case TV_EV_DOUBLE_FREE: return "double_free";
    case TV_EV_USE_AFTER_FREE: return "use_after_free";
    case TV_EV_READ_UNINIT: return "read_uninit";
    case TV_EV_TIMEOUT: return "timeout";
    default: return "unknown";
    }
}

/* ---- Builtin name helpers ---- */

static uint32_t ty_bits(const Ty *ty) {
    if (!ty) return 64;
    if (ty->kind == TY_BUILTIN) {
        if (sv_eq_cstr(ty->as.builtin, "Int1")) return 1;
        if (sv_eq_cstr(ty->as.builtin, "Int8")) return 8;
        if (sv_eq_cstr(ty->as.builtin, "Int16")) return 16;
        if (sv_eq_cstr(ty->as.builtin, "Int32")) return 32;
        if (sv_eq_cstr(ty->as.builtin, "Int64") || sv_eq_cstr(ty->as.builtin, "Word") ||
            sv_eq_cstr(ty->as.builtin, "RawPointer")) return 64;
    }
    return 64;
}

static uint64_t mask_bits(uint64_t v, uint32_t bits) {
    if (bits >= 64) return v;
    if (bits == 0) return 0;
    return v & ((UINT64_C(1) << bits) - 1u);
}

static int64_t sext_bits(uint64_t v, uint32_t bits) {
    v = mask_bits(v, bits);
    if (bits == 0 || bits >= 64) return (int64_t)v;
    uint64_t sign = UINT64_C(1) << (bits - 1u);
    if (v & sign) v |= ~((UINT64_C(1) << bits) - 1u);
    return (int64_t)v;
}

static bool sv_has_prefix(StrView s, const char *p) {
    size_t n = strlen(p);
    return s.len >= n && memcmp(s.ptr, p, n) == 0;
}

static uint64_t parse_decimal_sv(StrView s) {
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

static bool addr_key_eq(const TvAddrKey *a, const TvAddrKey *b) {
    if (a->kind != b->kind || a->base_id != b->base_id || a->path_len != b->path_len) return false;
    for (uint32_t i = 0; i < a->path_len; i++) {
        if (a->path[i] != b->path[i]) return false;
    }
    return true;
}

static uint64_t hash64(uint64_t h, uint64_t v) {
    h = (h ^ v) * UINT64_C(0x9e3779b97f4a7c15);
    return h ^ (h >> 29);
}

static uint64_t hash_addr_key(const TvAddrKey *k) {
    uint64_t h = hash64(UINT64_C(0x27d4eb2f165667c5), k->kind);
    h = hash64(h, k->base_id);
    h = hash64(h, k->path_len);
    for (uint32_t i = 0; i < k->path_len; i++) h = hash64(h, k->path[i]);
    return h;
}

static uint32_t field_index(World *w, const Ty *base_ty, const Dcl *decl) {
    if (!base_ty || !decl) return 0;
    DclList fields = {0};
    const Dcl *nom = ty_decl(base_ty);
    if (nom && dcl_fields(w->cx, nom, &fields)) {
        for (uint32_t i = 0; i < fields.count; i++) {
            if (fields.items[i] == decl) return i;
        }
    }
    return decl->id;
}

/* ---- Symbolic DAG ---- */

typedef enum SymKind {
    SN_NONE = 0,
    SN_CONST,
    SN_PARAM,
    SN_CALL_RET,
    SN_LOAD_FRESH,
    SN_FLOAT,
    SN_STRING,
    SN_META,
    SN_FUNC,
    SN_BIN,
    SN_UN,
    SN_OVF_VAL,
    SN_OVF_FLAG,
    SN_ADDR,
} SymKind;

typedef enum SymOp {
    SO_NONE = 0,
    SO_ADD, SO_SUB, SO_MUL, SO_SDIV, SO_UDIV, SO_SREM, SO_UREM,
    SO_AND, SO_OR, SO_XOR, SO_SHL, SO_ASHR, SO_LSHR,
    SO_CMP_EQ, SO_CMP_NE, SO_CMP_SLT, SO_CMP_SLE, SO_CMP_SGT, SO_CMP_SGE,
    SO_CMP_ULT, SO_CMP_ULE, SO_CMP_UGT, SO_CMP_UGE,
    SO_SADD_O, SO_UADD_O, SO_SSUB_O, SO_USUB_O, SO_SMUL_O, SO_UMUL_O,
    SO_TRUNC, SO_SEXT, SO_ZEXT, SO_FNEG, SO_CTLZ, SO_CTTZ, SO_CTPOP, SO_BSWAP,
    SO_FADD, SO_FSUB, SO_FMUL, SO_FDIV, SO_FCMP_EQ, SO_FCMP_LT, SO_FCMP_LE,
} SymOp;

typedef struct SymNode {
    SymKind kind;
    SymOp op;
    uint32_t bits;
    uint64_t val;           /* SN_CONST, SN_FLOAT, SN_META, SN_LOAD_FRESH epoch, SN_STRING kind */
    uint32_t a, b;          /* child node IDs or SN_PARAM index / SN_CALL_RET seq */
    uint32_t aux;           /* extra tag (e.g., string len or arg_count) */
    const void *ptr;        /* callee IrFunc*, string ptr, Ty* */
    TvAddrKey addr;         /* for SN_ADDR / SN_LOAD_FRESH */
    uint32_t args[TV_MAX_ARGS]; /* for SN_CALL_RET */
    uint64_t hash;
} SymNode;

typedef struct SymDag {
    Arena *arena;
    SymNode *nodes;
    uint32_t count, cap;
    uint32_t *htab;
    uint32_t hcap;
} SymDag;

static void dag_init(SymDag *d, Arena *arena) {
    memset(d, 0, sizeof *d);
    d->arena = arena;
    d->cap = 512;
    d->nodes = ONE_NEW_N(arena, SymNode, d->cap);
    d->count = 1; /* 0 = SN_NONE */
    d->hcap = 1024;
    d->htab = ONE_NEW_N(arena, uint32_t, d->hcap);
}

static uint64_t node_hash(const SymNode *n) {
    uint64_t h = hash64(UINT64_C(0x517cc1b727220a95), (uint64_t)n->kind);
    h = hash64(h, (uint64_t)n->op);
    h = hash64(h, n->bits);
    h = hash64(h, n->val);
    h = hash64(h, ((uint64_t)n->a << 32) | n->b);
    h = hash64(h, n->aux);
    h = hash64(h, (uint64_t)(uintptr_t)n->ptr);
    if (n->kind == SN_ADDR || n->kind == SN_LOAD_FRESH) h = hash64(h, hash_addr_key(&n->addr));
    if (n->kind == SN_CALL_RET) {
        for (uint32_t i = 0; i < n->aux && i < TV_MAX_ARGS; i++) h = hash64(h, n->args[i]);
    }
    return h ? h : 1;
}

static bool node_eq(const SymNode *x, const SymNode *y) {
    if (x->kind != y->kind || x->op != y->op || x->bits != y->bits ||
        x->val != y->val || x->a != y->a || x->b != y->b || x->aux != y->aux) {
        return false;
    }
    if (x->kind == SN_STRING) {
        if (x->aux == 0) return true;
        return memcmp(x->ptr, y->ptr, x->aux) == 0;
    }
    if (x->ptr != y->ptr) return false;
    if (x->kind == SN_ADDR || x->kind == SN_LOAD_FRESH) return addr_key_eq(&x->addr, &y->addr);
    if (x->kind == SN_CALL_RET) {
        for (uint32_t i = 0; i < x->aux && i < TV_MAX_ARGS; i++) {
            if (x->args[i] != y->args[i]) return false;
        }
    }
    return true;
}

static void dag_rehash(SymDag *d) {
    uint32_t nh = d->hcap * 2;
    uint32_t *nt = ONE_NEW_N(d->arena, uint32_t, nh);
    uint32_t mask = nh - 1;
    for (uint32_t id = 1; id < d->count; id++) {
        uint32_t s = (uint32_t)d->nodes[id].hash & mask;
        while (nt[s]) s = (s + 1) & mask;
        nt[s] = id;
    }
    d->htab = nt;
    d->hcap = nh;
}

static uint32_t dag_intern(SymDag *d, SymNode n) {
    n.hash = node_hash(&n);
    if (d->count * 2 >= d->hcap) dag_rehash(d);
    uint32_t mask = d->hcap - 1;
    uint32_t s = (uint32_t)n.hash & mask;
    while (d->htab[s]) {
        uint32_t id = d->htab[s];
        if (d->nodes[id].hash == n.hash && node_eq(&d->nodes[id], &n)) return id;
        s = (s + 1) & mask;
    }
    if (d->count >= d->cap) {
        uint32_t nc = d->cap * 2;
        SymNode *nn = ONE_NEW_N(d->arena, SymNode, nc);
        memcpy(nn, d->nodes, sizeof(SymNode) * d->count);
        d->nodes = nn;
        d->cap = nc;
    }
    uint32_t id = d->count++;
    d->nodes[id] = n;
    d->htab[s] = id;
    return id;
}

static uint32_t mk_const(SymDag *d, uint64_t val, uint32_t bits) {
    return dag_intern(d, (SymNode){.kind = SN_CONST, .bits = bits, .val = mask_bits(val, bits)});
}

static uint32_t mk_param(SymDag *d, uint32_t idx, uint32_t bits) {
    return dag_intern(d, (SymNode){.kind = SN_PARAM, .bits = bits, .a = idx});
}

static bool eval_bin_const(SymOp op, uint64_t av, uint64_t bv, uint32_t bits, uint64_t *out, bool *ovf) {
    av = mask_bits(av, bits);
    bv = mask_bits(bv, bits);
    int64_t sa = sext_bits(av, bits), sb = sext_bits(bv, bits);
    if (ovf) *ovf = false;
    switch (op) {
    case SO_ADD: *out = mask_bits(av + bv, bits); return true;
    case SO_SUB: *out = mask_bits(av - bv, bits); return true;
    case SO_MUL: *out = mask_bits(av * bv, bits); return true;
    case SO_AND: *out = av & bv; return true;
    case SO_OR:  *out = av | bv; return true;
    case SO_XOR: *out = av ^ bv; return true;
    case SO_SHL: *out = mask_bits(av << (bv & 63u), bits); return true;
    case SO_LSHR: *out = av >> (bv & 63u); return true;
    case SO_ASHR: *out = mask_bits((uint64_t)(sa >> (bv & 63u)), bits); return true;
    case SO_SDIV: {
        int64_t smin = bits == 64 ? INT64_MIN : -(INT64_C(1) << (bits - 1u));
        if (bv == 0 || (sa == smin && sb == -1)) return false;
        *out = mask_bits((uint64_t)(sa / sb), bits);
        return true;
    }
    case SO_SREM: {
        int64_t smin = bits == 64 ? INT64_MIN : -(INT64_C(1) << (bits - 1u));
        if (bv == 0 || (sa == smin && sb == -1)) return false;
        *out = mask_bits((uint64_t)(sa % sb), bits);
        return true;
    }
    case SO_UDIV:
        if (bv == 0) return false;
        *out = av / bv;
        return true;
    case SO_UREM:
        if (bv == 0) return false;
        *out = av % bv;
        return true;
    case SO_CMP_EQ:  *out = av == bv ? 1 : 0; return true;
    case SO_CMP_NE:  *out = av != bv ? 1 : 0; return true;
    case SO_CMP_SLT: *out = sa < sb ? 1 : 0; return true;
    case SO_CMP_SLE: *out = sa <= sb ? 1 : 0; return true;
    case SO_CMP_SGT: *out = sa > sb ? 1 : 0; return true;
    case SO_CMP_SGE: *out = sa >= sb ? 1 : 0; return true;
    case SO_CMP_ULT: *out = av < bv ? 1 : 0; return true;
    case SO_CMP_ULE: *out = av <= bv ? 1 : 0; return true;
    case SO_CMP_UGT: *out = av > bv ? 1 : 0; return true;
    case SO_CMP_UGE: *out = av >= bv ? 1 : 0; return true;
    case SO_SADD_O: {
        int64_t r = 0;
        bool o = __builtin_add_overflow(sa, sb, &r);
        *out = mask_bits((uint64_t)r, bits);
        if (ovf) *ovf = o || (r != sext_bits(*out, bits));
        return true;
    }
    case SO_SSUB_O: {
        int64_t r = 0;
        bool o = __builtin_sub_overflow(sa, sb, &r);
        *out = mask_bits((uint64_t)r, bits);
        if (ovf) *ovf = o || (r != sext_bits(*out, bits));
        return true;
    }
    case SO_SMUL_O: {
        int64_t r = 0;
        bool o = __builtin_mul_overflow(sa, sb, &r);
        *out = mask_bits((uint64_t)r, bits);
        if (ovf) *ovf = o || (r != sext_bits(*out, bits));
        return true;
    }
    case SO_UADD_O: {
        uint64_t r = av + bv;
        *out = mask_bits(r, bits);
        if (ovf) *ovf = (bits == 64 ? r < av : r > mask_bits(UINT64_MAX, bits));
        return true;
    }
    case SO_USUB_O:
        *out = mask_bits(av - bv, bits);
        if (ovf) *ovf = av < bv;
        return true;
    case SO_UMUL_O: {
        __uint128_t r = (__uint128_t)av * (__uint128_t)bv;
        *out = mask_bits((uint64_t)r, bits);
        if (ovf) *ovf = bits == 64 ? (r >> 64) != 0 : (uint64_t)r > mask_bits(UINT64_MAX, bits);
        return true;
    }
    default:
        return false;
    }
}

static bool is_comm(SymOp op) {
    return op == SO_ADD || op == SO_MUL || op == SO_AND || op == SO_OR || op == SO_XOR ||
           op == SO_CMP_EQ || op == SO_CMP_NE;
}

static uint32_t mk_bin(SymDag *d, SymOp op, uint32_t a, uint32_t b, uint32_t bits) {
    const SymNode *na = &d->nodes[a], *nb = &d->nodes[b];
    if (na->kind == SN_CONST && nb->kind == SN_CONST) {
        uint64_t r = 0;
        if (eval_bin_const(op, na->val, nb->val, bits, &r, NULL)) {
            uint32_t rbits = (op >= SO_CMP_EQ && op <= SO_CMP_UGE) ? 1u : bits;
            return mk_const(d, r, rbits);
        }
    }
    uint64_t all1 = mask_bits(UINT64_MAX, bits);
    if (nb->kind == SN_CONST) {
        uint64_t k = nb->val;
        if ((op == SO_ADD || op == SO_SUB || op == SO_OR || op == SO_XOR ||
             op == SO_SHL || op == SO_LSHR || op == SO_ASHR) && k == 0) return a;
        if (op == SO_MUL && k == 1) return a;
        if ((op == SO_MUL || op == SO_AND) && k == 0) return mk_const(d, 0, bits);
        if (op == SO_AND && k == all1) return a;
        if (op == SO_OR && k == all1) return mk_const(d, all1, bits);
    }
    if (na->kind == SN_CONST) {
        uint64_t k = na->val;
        if ((op == SO_ADD || op == SO_OR || op == SO_XOR) && k == 0) return b;
        if (op == SO_MUL && k == 1) return b;
        if ((op == SO_MUL || op == SO_AND) && k == 0) return mk_const(d, 0, bits);
        if (op == SO_AND && k == all1) return b;
        if (op == SO_OR && k == all1) return mk_const(d, all1, bits);
    }
    if (a == b) {
        if (op == SO_SUB || op == SO_XOR) return mk_const(d, 0, bits);
        if (op == SO_AND || op == SO_OR) return a;
        if (op == SO_CMP_EQ || op == SO_CMP_SLE || op == SO_CMP_SGE || op == SO_CMP_ULE || op == SO_CMP_UGE) {
            return mk_const(d, 1, 1);
        }
        if (op == SO_CMP_NE || op == SO_CMP_SLT || op == SO_CMP_SGT || op == SO_CMP_ULT || op == SO_CMP_UGT) {
            return mk_const(d, 0, 1);
        }
    }
    if (is_comm(op) && a > b) { uint32_t t = a; a = b; b = t; }
    uint32_t rbits = (op >= SO_CMP_EQ && op <= SO_CMP_UGE) ? 1u : bits;
    return dag_intern(d, (SymNode){.kind = SN_BIN, .op = op, .bits = rbits, .a = a, .b = b});
}

static uint32_t mk_un(SymDag *d, SymOp op, uint32_t a, uint32_t bits) {
    const SymNode *na = &d->nodes[a];
    if ((op == SO_TRUNC || op == SO_SEXT || op == SO_ZEXT) && na->bits == bits) return a;
    if (na->kind == SN_CONST) {
        uint64_t r = 0;
        switch (op) {
        case SO_TRUNC:
        case SO_ZEXT: r = mask_bits(na->val, na->bits); return mk_const(d, r, bits);
        case SO_SEXT: r = (uint64_t)sext_bits(na->val, na->bits); return mk_const(d, r, bits);
        case SO_CTLZ: {
            uint64_t m = mask_bits(na->val, na->bits);
            r = m ? (uint64_t)(__builtin_clzll(m) - (int)(64u - na->bits)) : na->bits;
            return mk_const(d, r, bits);
        }
        case SO_CTTZ: {
            uint64_t m = mask_bits(na->val, na->bits);
            r = m ? (uint64_t)__builtin_ctzll(m) : na->bits;
            return mk_const(d, r, bits);
        }
        case SO_CTPOP: r = (uint64_t)__builtin_popcountll(mask_bits(na->val, na->bits)); return mk_const(d, r, bits);
        case SO_BSWAP: r = __builtin_bswap64(na->val); return mk_const(d, r, bits);
        case SO_FNEG: r = na->val ^ (UINT64_C(1) << 63); return mk_const(d, r, bits);
        default: break;
        }
    }
    return dag_intern(d, (SymNode){.kind = SN_UN, .op = op, .bits = bits, .a = a});
}

static uint64_t sym_eval_node(const SymDag *d, uint32_t id, const uint64_t *params, uint32_t nparams, uint64_t salt) {
    if (!id || id >= d->count) return 0;
    const SymNode *n = &d->nodes[id];
    switch (n->kind) {
    case SN_CONST:
    case SN_FLOAT:
    case SN_META:
        return n->val;
    case SN_PARAM:
        return n->a < nparams ? mask_bits(params[n->a], n->bits) : mask_bits(hash64(salt, n->a), n->bits);
    case SN_CALL_RET: {
        uint64_t h = hash64(salt ^ UINT64_C(0x94d049bb133111eb), (uint64_t)(uintptr_t)n->ptr);
        h = hash64(h, n->a);
        for (uint32_t i = 0; i < n->aux && i < TV_MAX_ARGS; i++) {
            h = hash64(h, sym_eval_node(d, n->args[i], params, nparams, salt));
        }
        return mask_bits(h, n->bits);
    }
    case SN_LOAD_FRESH:
        return mask_bits(hash64(hash64(salt, hash_addr_key(&n->addr)), n->val), n->bits);
    case SN_ADDR:
        return hash_addr_key(&n->addr);
    case SN_STRING: {
        uint64_t h = hash64(UINT64_C(0xcbf29ce484222325), n->aux);
        const char *p = n->ptr;
        for (uint32_t i = 0; i < n->aux; i++) h = (h ^ (uint8_t)p[i]) * UINT64_C(1099511628211);
        return h;
    }
    case SN_FUNC:
        return (uint64_t)(uintptr_t)n->ptr;
    case SN_BIN: {
        uint64_t av = sym_eval_node(d, n->a, params, nparams, salt);
        uint64_t bv = sym_eval_node(d, n->b, params, nparams, salt);
        uint32_t bits = (n->op >= SO_CMP_EQ && n->op <= SO_CMP_UGE) ? d->nodes[n->a].bits : n->bits;
        uint64_t out = 0;
        if (eval_bin_const(n->op, av, bv, bits, &out, NULL)) return out;
        return hash64(hash64((uint64_t)n->op, av), bv);
    }
    case SN_OVF_VAL:
    case SN_OVF_FLAG: {
        uint64_t av = sym_eval_node(d, n->a, params, nparams, salt);
        uint64_t bv = sym_eval_node(d, n->b, params, nparams, salt);
        uint64_t out = 0;
        bool ovf = false;
        eval_bin_const(n->op, av, bv, n->bits, &out, &ovf);
        return n->kind == SN_OVF_FLAG ? (ovf ? 1u : 0u) : out;
    }
    case SN_UN: {
        uint64_t av = sym_eval_node(d, n->a, params, nparams, salt);
        uint32_t sbits = d->nodes[n->a].bits;
        switch (n->op) {
        case SO_TRUNC: return mask_bits(av, n->bits);
        case SO_ZEXT: return mask_bits(av, sbits);
        case SO_SEXT: return mask_bits((uint64_t)sext_bits(av, sbits), n->bits);
        case SO_CTLZ: {
            uint64_t m = mask_bits(av, sbits);
            return m ? (uint64_t)(__builtin_clzll(m) - (int)(64u - sbits)) : sbits;
        }
        case SO_CTTZ: {
            uint64_t m = mask_bits(av, sbits);
            return m ? (uint64_t)__builtin_ctzll(m) : sbits;
        }
        case SO_CTPOP: return (uint64_t)__builtin_popcountll(mask_bits(av, sbits));
        case SO_BSWAP: return __builtin_bswap64(av);
        case SO_FNEG: return av ^ (UINT64_C(1) << 63);
        default: return av;
        }
    }
    default:
        return 0;
    }
}

/* Alive2-style equivalence check: O(1) hash-cons hit, else corner+PRNG bit-vector counterexample check. */
static bool sym_expr_equiv(const SymDag *d, uint32_t a, uint32_t b, uint32_t nparams, TvResult *res) {
    if (a == b) {
        res->sym_proofs++;
        return true;
    }
    /* Fast rejection for structurally incompatible non-arithmetic atoms */
    if (!a || !b) return false;
    const SymNode *na = &d->nodes[a], *nb = &d->nodes[b];
    if (na->kind == SN_CONST && nb->kind == SN_CONST) return na->val == nb->val;
    if (na->kind == SN_ADDR || nb->kind == SN_ADDR || na->kind == SN_STRING || nb->kind == SN_STRING ||
        na->kind == SN_FUNC || nb->kind == SN_FUNC) {
        return false;
    }
    static const uint64_t corners[] = {
        0, 1, UINT64_MAX, 2, UINT64_MAX - 1, 7, 15, 0x7f, 0x80, 0xff, 0x100,
        0x7fff, 0x8000, 0x7fffffff, 0x80000000ULL,
        0x7fffffffffffffffULL, 0x8000000000000000ULL,
        0x123456789abcdef0ULL, 0xfedcba9876543210ULL
    };
    const uint32_t nc = (uint32_t)(sizeof corners / sizeof *corners);
    uint64_t params[16] = {0};
    if (nparams > 16) nparams = 16;

    /* Corner sweep */
    for (uint32_t i = 0; i < nc; i++) {
        res->bv_checks++;
        for (uint32_t p = 0; p < nparams; p++) params[p] = corners[(i + p * 3) % nc];
        uint64_t va = sym_eval_node(d, a, params, nparams, UINT64_C(0xabc123));
        uint64_t vb = sym_eval_node(d, b, params, nparams, UINT64_C(0xabc123));
        if (va != vb) return false;
    }
    /* Deterministic PRNG sweep */
    uint64_t rng = UINT64_C(0x9e3779b97f4a7c15);
    for (uint32_t t = 0; t < 32; t++) {
        res->bv_checks++;
        for (uint32_t p = 0; p < nparams; p++) params[p] = tv_rng_next(&rng);
        uint64_t salt = tv_rng_next(&rng);
        uint64_t va = sym_eval_node(d, a, params, nparams, salt);
        uint64_t vb = sym_eval_node(d, b, params, nparams, salt);
        if (va != vb) return false;
    }
    res->sym_proofs++;
    return true;
}

/* ---- Symbolic values, memory, objects ---- */

typedef enum SValKind {
    SV_NONE = 0,
    SV_EXPR,
    SV_OBJ,
    SV_ADDR,
    SV_PARTS,
    SV_ENUM,
} SValKind;

typedef struct SVal {
    SValKind kind;
    uint32_t expr;          /* SV_EXPR: DAG node id */
    uint32_t obj_id;        /* SV_OBJ: object id */
    TvAddrKey addr;         /* SV_ADDR */
    struct SVal *parts;     /* SV_PARTS */
    uint32_t count;
    const Dcl *enum_case;   /* SV_ENUM */
} SVal;

typedef struct SMem {
    const Ty *ty;
    const Dcl *field;
    struct SMem *parts;
    uint32_t count;
    bool has_parts, set, dead;
    SVal val;
} SMem;

typedef struct SObj {
    uint32_t id;
    uint32_t alloc_id;
    uint32_t rc;
    bool freed;
    bool is_box;
    bool local_only;
    bool guaranteed_param;
    const Ty *ty;
    SMem *mem;              /* for box or class fields */
    struct SObj *next;
} SObj;

/* ---- Symbolic event trace ---- */

typedef struct SEvent {
    TvEvKind kind;
    const char *label;      /* callee symbol or trap msg */
    TvAddrKey addr;
    uint32_t obj_id;
    uint32_t arg_count;
    SVal args[TV_MAX_ARGS];
    SymOp trap_op;
} SEvent;

typedef struct STrace {
    SEvent *items;
    uint32_t count, cap;
} STrace;

static void strace_push(Arena *arena, STrace *t, SEvent ev) {
    if (t->count >= t->cap) {
        uint32_t nc = t->cap ? t->cap * 2 : 32;
        SEvent *ni = ONE_NEW_N(arena, SEvent, nc);
        if (t->count) memcpy(ni, t->items, sizeof(SEvent) * t->count);
        t->items = ni;
        t->cap = nc;
    }
    t->items[t->count++] = ev;
}

typedef struct SSlot {
    TvAddrKey key;
    SMem *mem;
    bool dead;
    bool local_only;
    struct SSlot *next;
} SSlot;

typedef struct SChoice {
    uint8_t *bits;
    uint32_t count, cap;
    bool forked;
} SChoice;

typedef struct SEnv {
    World *w;
    const IrFunc *f;
    Arena *arena;
    SymDag *dag;
    STrace trace;
    SVal *vals;
    SObj *objs;
    SSlot *slots;
    bool *local_stack;
    uint32_t local_stack_cap;
    uint32_t flags;
    uint32_t next_obj_id;
    uint32_t next_box_id;
    uint32_t next_alloc_id;
    uint32_t next_local_alloc_id;
    uint32_t call_seq;
    uint32_t write_epoch;
    uint32_t nparams;
    uint32_t max_unroll;
    bool stop;
    const uint8_t *choices;
    uint32_t choice_len;
    uint32_t choice_pos;
    uint32_t branch_exprs[64];
    uint8_t conditional_arms[64];
    uint32_t branch_expr_count;
    uint32_t checked_fail_exprs[32];
    uint32_t checked_fail_count;
} SEnv;

static void smem_shape(SEnv *e, SMem *m, const Ty *ty) {
    DclList fields = {0};
    *m = (SMem){.ty = ty};
    if (!ty) return;
    if (ty->kind == TY_TUPLE) m->count = ty->as.tuple.count;
    else if (ty_decl(ty) && ty_decl(ty)->kind == DCL_STRUCT && dcl_fields(e->w->cx, ty_decl(ty), &fields)) {
        m->count = fields.count;
    } else {
        return;
    }
    m->has_parts = true;
    m->parts = ONE_NEW_N(e->arena, SMem, m->count + 1);
    for (uint32_t i = 0; i < m->count; i++) {
        const Ty *ft = fields.count ? dcl_type(e->w->cx, fields.items[i]) : ty->as.tuple.elems[i].type;
        smem_shape(e, &m->parts[i], ft);
        m->parts[i].field = fields.count ? fields.items[i] : NULL;
    }
}

static SObj *sobj_new(SEnv *e, const Ty *ty, bool is_box, bool guaranteed_param) {
    SObj *o = ONE_NEW(e->arena, SObj);
    o->id = is_box ? (UINT32_C(0x80000000) | ++e->next_box_id) : ++e->next_obj_id;
    o->rc = 1;
    o->ty = ty;
    o->is_box = is_box;
    o->guaranteed_param = guaranteed_param;
    if (is_box) {
        o->mem = ONE_NEW(e->arena, SMem);
        smem_shape(e, o->mem, ty);
    }
    o->next = e->objs;
    e->objs = o;
    return o;
}

static SObj *sobj_find(SEnv *e, uint32_t id) {
    for (SObj *o = e->objs; o; o = o->next) {
        if (o->id == id) return o;
    }
    return NULL;
}

static SSlot *sslot_find(SEnv *e, const TvAddrKey *k) {
    for (SSlot *s = e->slots; s; s = s->next) {
        if (s->key.kind == k->kind && s->key.base_id == k->base_id) return s;
    }
    return NULL;
}

static SMem *smem_resolve(SEnv *e, const TvAddrKey *k) {
    if (k->kind == 1) {
        SObj *o = sobj_find(e, k->base_id);
        if (!o || !o->mem) return NULL;
        SMem *m = o->mem;
        for (uint32_t i = 0; i < k->path_len; i++) {
            if (!m->has_parts || k->path[i] >= m->count) return NULL;
            m = &m->parts[k->path[i]];
        }
        return m;
    }
    SSlot *sl = sslot_find(e, k);
    if (!sl || !sl->mem) return NULL;
    SMem *m = sl->mem;
    for (uint32_t i = 0; i < k->path_len; i++) {
        if (!m->has_parts || k->path[i] >= m->count) return NULL;
        m = &m->parts[k->path[i]];
    }
    return m;
}

static void smem_set_flag(SMem *m, bool set) {
    m->set = set;
    if (m->has_parts) {
        for (uint32_t i = 0; i < m->count; i++) smem_set_flag(&m->parts[i], set);
    }
}

static bool smem_any_set(const SMem *m) {
    if (!m->has_parts) return m->set && m->val.kind == SV_OBJ;
    for (uint32_t i = 0; i < m->count; i++) {
        if (smem_any_set(&m->parts[i])) return true;
    }
    return false;
}

static void s_retain(SEnv *e, SVal v) {
    if (v.kind == SV_OBJ) {
        SObj *o = sobj_find(e, v.obj_id);
        if (!o || o->freed) {
            strace_push(e->arena, &e->trace, (SEvent){.kind = TV_EV_USE_AFTER_FREE, .obj_id = v.obj_id});
            e->stop = true;
            return;
        }
        o->rc++;
    } else if (v.kind == SV_PARTS) {
        for (uint32_t i = 0; i < v.count; i++) s_retain(e, v.parts[i]);
    } else if (v.kind == SV_ENUM && v.count && v.parts) {
        s_retain(e, v.parts[0]);
    }
}

static void smem_destroy_val(SEnv *e, SMem *m);

static void s_release(SEnv *e, SVal v) {
    if (v.kind == SV_OBJ) {
        SObj *o = sobj_find(e, v.obj_id);
        if (!o || o->freed || o->rc == 0) {
            strace_push(e->arena, &e->trace, (SEvent){.kind = TV_EV_DOUBLE_FREE, .obj_id = v.obj_id});
            e->stop = true;
            return;
        }
        o->rc--;
        if (o->rc == 0 && !o->is_box) {
            o->freed = true;
            strace_push(e->arena, &e->trace, (SEvent){.kind = TV_EV_FREE, .obj_id = o->id});
        } else if (o->rc == 0 && o->is_box) {
            o->freed = true;
            if (o->mem) smem_destroy_val(e, o->mem);
        }
    } else if (v.kind == SV_PARTS) {
        for (uint32_t i = 0; i < v.count; i++) s_release(e, v.parts[i]);
    } else if (v.kind == SV_ENUM && v.count && v.parts) {
        s_release(e, v.parts[0]);
    }
}

static void smem_destroy_val(SEnv *e, SMem *m) {
    if (m->has_parts) {
        for (uint32_t i = 0; i < m->count; i++) smem_destroy_val(e, &m->parts[i]);
        m->set = false;
        return;
    }
    if (!m->set) return;
    SVal v = m->val;
    m->set = false;
    m->val = (SVal){0};
    if (v.kind == SV_OBJ || v.kind == SV_PARTS || v.kind == SV_ENUM) s_release(e, v);
}

static bool ty_is_ref_like(World *w, const Ty *ty) {
    if (!ty) return false;
    TlClass tc = tl_class(w->cx, ty, NULL);
    return !tc.trivial && tc.single_ref;
}

static SVal s_fresh_for_type(SEnv *e, const Ty *ty, uint32_t node_id, bool guaranteed) {
    if (ty_is_ref_like(e->w, ty)) {
        SObj *o = sobj_new(e, ty, false, guaranteed);
        return (SVal){.kind = SV_OBJ, .obj_id = o->id};
    }
    return (SVal){.kind = SV_EXPR, .expr = node_id ? node_id : mk_const(e->dag, 0, ty_bits(ty))};
}

static void s_check_leaks(SEnv *e) {
    /* Collect live leaked IDs in ascending allocation order for deterministic comparison */
    uint32_t count = 0;
    for (SObj *o = e->objs; o; o = o->next) {
        if (!o->freed && !o->guaranteed_param && o->rc > 0) count++;
    }
    if (!count) return;
    uint32_t *ids = ONE_NEW_N(e->arena, uint32_t, count);
    uint32_t k = 0;
    for (SObj *o = e->objs; o; o = o->next) {
        if (!o->freed && !o->guaranteed_param && o->rc > 0) ids[k++] = o->id;
    }
    for (uint32_t i = 0; i < count; i++) {
        for (uint32_t j = i + 1; j < count; j++) {
            if (ids[j] < ids[i]) { uint32_t t = ids[i]; ids[i] = ids[j]; ids[j] = t; }
        }
    }
    for (uint32_t i = 0; i < count; i++) {
        strace_push(e->arena, &e->trace, (SEvent){.kind = TV_EV_LEAK, .obj_id = ids[i]});
    }
}

static SVal s_eval_builtin(SEnv *e, const IrInst *i) {
    IrBuiltin id = ir_find_builtin(i->at.text);
    const Ty *rty = i->result_count ? i->results[0]->ty : NULL;
    uint32_t rbits = ty_bits(rty);
    SVal a0 = i->operand_count >= 1 ? e->vals[i->operands[0]->id] : (SVal){0};
    SVal a1 = i->operand_count >= 2 ? e->vals[i->operands[1]->id] : (SVal){0};
    uint32_t n0 = a0.kind == SV_EXPR ? a0.expr : mk_const(e->dag, a0.obj_id, 64);
    uint32_t n1 = a1.kind == SV_EXPR ? a1.expr : mk_const(e->dag, a1.obj_id, 64);
    uint32_t obits = i->operand_count >= 1 ? ty_bits(i->operands[0]->ty) : rbits;

    switch (id) {
    case IR_BI_ADD:  return (SVal){.kind = SV_EXPR, .expr = mk_bin(e->dag, SO_ADD, n0, n1, rbits)};
    case IR_BI_SUB:  return (SVal){.kind = SV_EXPR, .expr = mk_bin(e->dag, SO_SUB, n0, n1, rbits)};
    case IR_BI_MUL:  return (SVal){.kind = SV_EXPR, .expr = mk_bin(e->dag, SO_MUL, n0, n1, rbits)};
    case IR_BI_AND:  return (SVal){.kind = SV_EXPR, .expr = mk_bin(e->dag, SO_AND, n0, n1, rbits)};
    case IR_BI_OR:   return (SVal){.kind = SV_EXPR, .expr = mk_bin(e->dag, SO_OR, n0, n1, rbits)};
    case IR_BI_XOR:  return (SVal){.kind = SV_EXPR, .expr = mk_bin(e->dag, SO_XOR, n0, n1, rbits)};
    case IR_BI_SHL:  return (SVal){.kind = SV_EXPR, .expr = mk_bin(e->dag, SO_SHL, n0, n1, rbits)};
    case IR_BI_ASHR: return (SVal){.kind = SV_EXPR, .expr = mk_bin(e->dag, SO_ASHR, n0, n1, rbits)};
    case IR_BI_LSHR: return (SVal){.kind = SV_EXPR, .expr = mk_bin(e->dag, SO_LSHR, n0, n1, rbits)};
    case IR_BI_SDIV:
    case IR_BI_UDIV:
    case IR_BI_SREM:
    case IR_BI_UREM: {
        SymOp sop = id == IR_BI_SDIV ? SO_SDIV : id == IR_BI_UDIV ? SO_UDIV :
                    id == IR_BI_SREM ? SO_SREM : SO_UREM;
        bool safe = false;
        const SymNode *dn = &e->dag->nodes[n1];
        if (dn->kind == SN_CONST) {
            uint64_t dv = mask_bits(dn->val, obits);
            if (sop == SO_UDIV || sop == SO_UREM) {
                safe = dv != 0;
            } else {
                int64_t sdv = sext_bits(dv, obits);
                if (sdv != 0 && sdv != -1) safe = true;
                else if (sdv == -1 && e->dag->nodes[n0].kind == SN_CONST) {
                    int64_t smin = obits == 64 ? INT64_MIN : -(INT64_C(1) << (obits - 1u));
                    safe = sext_bits(e->dag->nodes[n0].val, obits) != smin;
                }
            }
        }
        if (!safe) {
            SEvent ev = {.kind = TV_EV_TRAP_CHECK, .trap_op = sop, .arg_count = 1};
            ev.args[0] = (SVal){.kind = SV_EXPR, .expr = n1};
            strace_push(e->arena, &e->trace, ev);
        }
        return (SVal){.kind = SV_EXPR, .expr = mk_bin(e->dag, sop, n0, n1, rbits)};
    }
    case IR_BI_CMP: {
        SymOp sop = SO_CMP_EQ;
        if (sv_has_prefix(i->at.text, "cmp_eq_")) sop = SO_CMP_EQ;
        else if (sv_has_prefix(i->at.text, "cmp_ne_")) sop = SO_CMP_NE;
        else if (sv_has_prefix(i->at.text, "cmp_slt_")) sop = SO_CMP_SLT;
        else if (sv_has_prefix(i->at.text, "cmp_sle_")) sop = SO_CMP_SLE;
        else if (sv_has_prefix(i->at.text, "cmp_sgt_")) sop = SO_CMP_SGT;
        else if (sv_has_prefix(i->at.text, "cmp_sge_")) sop = SO_CMP_SGE;
        else if (sv_has_prefix(i->at.text, "cmp_ult_")) sop = SO_CMP_ULT;
        else if (sv_has_prefix(i->at.text, "cmp_ule_")) sop = SO_CMP_ULE;
        else if (sv_has_prefix(i->at.text, "cmp_ugt_")) sop = SO_CMP_UGT;
        else if (sv_has_prefix(i->at.text, "cmp_uge_")) sop = SO_CMP_UGE;
        return (SVal){.kind = SV_EXPR, .expr = mk_bin(e->dag, sop, n0, n1, obits)};
    }
    case IR_BI_SADD_O:
    case IR_BI_UADD_O:
    case IR_BI_SSUB_O:
    case IR_BI_USUB_O:
    case IR_BI_SMUL_O:
    case IR_BI_UMUL_O: {
        SymOp sop = id == IR_BI_SADD_O ? SO_SADD_O : id == IR_BI_UADD_O ? SO_UADD_O :
                    id == IR_BI_SSUB_O ? SO_SSUB_O : id == IR_BI_USUB_O ? SO_USUB_O :
                    id == IR_BI_SMUL_O ? SO_SMUL_O : SO_UMUL_O;
        const SymNode *na = &e->dag->nodes[n0], *nb = &e->dag->nodes[n1];
        uint32_t vn = 0, fn = 0;
        if (na->kind == SN_CONST && nb->kind == SN_CONST) {
            uint64_t r = 0; bool o = false;
            eval_bin_const(sop, na->val, nb->val, obits, &r, &o);
            vn = mk_const(e->dag, r, obits);
            fn = mk_const(e->dag, o ? 1 : 0, 1);
        } else if ((sop == SO_SADD_O || sop == SO_UADD_O) && nb->kind == SN_CONST && nb->val == 0) {
            vn = n0; fn = mk_const(e->dag, 0, 1);
        } else if ((sop == SO_SADD_O || sop == SO_UADD_O) && na->kind == SN_CONST && na->val == 0) {
            vn = n1; fn = mk_const(e->dag, 0, 1);
        } else if ((sop == SO_SSUB_O || sop == SO_USUB_O) && nb->kind == SN_CONST && nb->val == 0) {
            vn = n0; fn = mk_const(e->dag, 0, 1);
        } else if ((sop == SO_SSUB_O || sop == SO_USUB_O) && n0 == n1) {
            vn = mk_const(e->dag, 0, obits); fn = mk_const(e->dag, 0, 1);
        } else if ((sop == SO_SMUL_O || sop == SO_UMUL_O) &&
                   ((nb->kind == SN_CONST && nb->val == 0) || (na->kind == SN_CONST && na->val == 0))) {
            vn = mk_const(e->dag, 0, obits); fn = mk_const(e->dag, 0, 1);
        } else if ((sop == SO_SMUL_O || sop == SO_UMUL_O) && nb->kind == SN_CONST && nb->val == 1) {
            vn = n0; fn = mk_const(e->dag, 0, 1);
        } else if ((sop == SO_SMUL_O || sop == SO_UMUL_O) && na->kind == SN_CONST && na->val == 1) {
            vn = n1; fn = mk_const(e->dag, 0, 1);
        } else {
            vn = dag_intern(e->dag, (SymNode){.kind = SN_OVF_VAL, .op = sop, .bits = obits, .a = n0, .b = n1});
            fn = dag_intern(e->dag, (SymNode){.kind = SN_OVF_FLAG, .op = sop, .bits = obits, .a = n0, .b = n1});
        }
        SVal *parts = ONE_NEW_N(e->arena, SVal, 2);
        parts[0] = (SVal){.kind = SV_EXPR, .expr = vn};
        parts[1] = (SVal){.kind = SV_EXPR, .expr = fn};
        return (SVal){.kind = SV_PARTS, .parts = parts, .count = 2};
    }
    case IR_BI_BITCAST:
    case IR_BI_ASSUME_NONNEG:
    case IR_BI_ASSUME_ALIGN:
    case IR_BI_EXPECT:
    case IR_BI_PTR_TO_INT:
    case IR_BI_INT_TO_PTR:
        return (SVal){.kind = SV_EXPR, .expr = n0};
    case IR_BI_TRUNC:
    case IR_BI_TRUNC_OR:
        return (SVal){.kind = SV_EXPR, .expr = mk_un(e->dag, SO_TRUNC, n0, rbits)};
    case IR_BI_SEXT:
    case IR_BI_SEXT_OR:
        return (SVal){.kind = SV_EXPR, .expr = mk_un(e->dag, SO_SEXT, n0, rbits)};
    case IR_BI_ZEXT:
    case IR_BI_ZEXT_OR:
        return (SVal){.kind = SV_EXPR, .expr = mk_un(e->dag, SO_ZEXT, n0, rbits)};
    case IR_BI_CTLZ:  return (SVal){.kind = SV_EXPR, .expr = mk_un(e->dag, SO_CTLZ, n0, rbits)};
    case IR_BI_CTTZ:  return (SVal){.kind = SV_EXPR, .expr = mk_un(e->dag, SO_CTTZ, n0, rbits)};
    case IR_BI_CTPOP: return (SVal){.kind = SV_EXPR, .expr = mk_un(e->dag, SO_CTPOP, n0, rbits)};
    case IR_BI_BSWAP: return (SVal){.kind = SV_EXPR, .expr = mk_un(e->dag, SO_BSWAP, n0, rbits)};
    case IR_BI_FNEG:  return (SVal){.kind = SV_EXPR, .expr = mk_un(e->dag, SO_FNEG, n0, rbits)};
    case IR_BI_FADD:  return (SVal){.kind = SV_EXPR, .expr = mk_bin(e->dag, SO_FADD, n0, n1, rbits)};
    case IR_BI_FSUB:  return (SVal){.kind = SV_EXPR, .expr = mk_bin(e->dag, SO_FSUB, n0, n1, rbits)};
    case IR_BI_FMUL:  return (SVal){.kind = SV_EXPR, .expr = mk_bin(e->dag, SO_FMUL, n0, n1, rbits)};
    case IR_BI_FDIV:  return (SVal){.kind = SV_EXPR, .expr = mk_bin(e->dag, SO_FDIV, n0, n1, rbits)};
    case IR_BI_ZERO:  return (SVal){.kind = SV_EXPR, .expr = mk_const(e->dag, 0, rbits)};
    case IR_BI_IS_SAME: return (SVal){.kind = SV_EXPR, .expr = mk_const(e->dag, n0 == n1 ? 1u : 0u, 1)};
    case IR_BI_TRAP:
        strace_push(e->arena, &e->trace, (SEvent){.kind = TV_EV_TRAP, .label = "int_trap"});
        e->stop = true;
        return (SVal){0};
    default: {
        SymNode sn = {.kind = SN_CALL_RET, .bits = rbits, .a = ++e->call_seq,
                      .val = (uint64_t)id,
                      .aux = i->operand_count < TV_MAX_ARGS ? i->operand_count : TV_MAX_ARGS};
        for (uint32_t k = 0; k < sn.aux; k++) {
            SVal av = e->vals[i->operands[k]->id];
            sn.args[k] = av.kind == SV_EXPR ? av.expr : mk_const(e->dag, av.obj_id, 64);
        }
        return (SVal){.kind = SV_EXPR, .expr = dag_intern(e->dag, sn)};
    }
    }
}

static uint32_t take_choice(SEnv *e, uint32_t sym_expr) {
    if (e->branch_expr_count < 64) e->branch_exprs[e->branch_expr_count++] = sym_expr;
    if (e->choice_pos < e->choice_len) return e->choices[e->choice_pos++];
    e->choice_pos++;
    return 0;
}

/* A repeated test of the same symbolic bit takes the same edge on this path.
 * Switches and opaque choices still consume their own decisions. */
static uint32_t take_conditional(SEnv *e, uint32_t expr) {
    uint32_t n = e->branch_expr_count;
    for (uint32_t i = 0; i < n; ++i)
        if (e->conditional_arms[i] && e->branch_exprs[i] == expr)
            return e->conditional_arms[i] - 1u;
    uint32_t arm = take_choice(e, expr) & 1u;
    if (expr && n < 64) e->conditional_arms[n] = (uint8_t)(arm + 1u);
    return arm;
}

static bool s_is_stdlib_addr_apply(const IrInst *i) {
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

static bool s_addr_uses_local(const IrFunc *f, const IrValue *pv, uint32_t flags, uint32_t depth);

static bool *s_find_local_stacks(const IrFunc *f, Arena *arena, uint32_t flags) {
    uint32_t vc = f->value_count;
    bool *loc = ONE_NEW_N(arena, bool, vc ? vc : 1);
    if (!(flags & TV_F_IGNORE_LOCAL_WRITES) || !vc) return loc;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (i->op == IR_ALLOC_STACK_OP && i->result_count == 1) {
                IrValue *sv = i->results[0];
                if (sv->is_addr && sv->own == IR_NONE && sv->id < vc)
                    loc[sv->id] = s_addr_uses_local(f, sv, flags, 0);
            }
        }
    }
    return loc;
}

static bool s_std_int_ty(const Ty *ty, uint32_t *bits_out, bool *signed_out) {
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

static uint32_t s_unwrap_scalar(SEnv *e, SVal v, uint32_t bits) {
    if (v.kind == SV_PARTS && v.count >= 1) v = v.parts[0];
    return v.kind == SV_EXPR ? v.expr : mk_const(e->dag, 0, bits);
}

static SVal s_wrap_scalar(SEnv *e, uint32_t expr) {
    SVal *parts = ONE_NEW(e->arena, SVal);
    *parts = (SVal){.kind = SV_EXPR, .expr = expr};
    return (SVal){.kind = SV_PARTS, .parts = parts, .count = 1};
}

static bool s_addr_uses_local(const IrFunc *f, const IrValue *pv, uint32_t flags, uint32_t depth) {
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
                if ((flags & TV_F_MODEL_STDLIB_INTRINS) && s_is_stdlib_addr_apply(j) &&
                    ((ir_own_operands(j) == 5 && m >= 1 && m <= 3) ||
                     (ir_own_operands(j) == 4 && m >= 1 && m <= 2)))
                    continue;
                if ((j->op == IR_STRUCT_ELEMENT_ADDR_OP || j->op == IR_TUPLE_ELEMENT_ADDR_OP ||
                     j->op == IR_BEGIN_ACCESS_OP) && m == 0 && j->result_count == 1 &&
                    s_addr_uses_local(f, j->results[0], flags, depth + 1))
                    continue;
                return false;
            }
        }
    }
    return true;
}

static bool s_is_local_box_def(const IrFunc *f, const IrValue *bv, uint32_t flags) {
    if (!bv || !bv->def || bv->def->op != IR_ALLOC_BOX_OP) return false;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            for (uint32_t n = 0; n < i->operand_count; n++) {
                if (i->operands[n] != bv) continue;
                if (i->op == IR_PROJECT_BOX_OP && n == 0 && i->result_count == 1) {
                    if (s_addr_uses_local(f, i->results[0], flags, 0)) continue;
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

static TvAddrKey s_norm_ev_addr(SEnv *e, TvAddrKey k) {
    if (k.kind == 1) {
        SObj *o = sobj_find(e, k.base_id);
        if (o && o->is_box && o->alloc_id) {
            k.kind = 0;
            k.base_id = o->alloc_id;
        }
    }
    return k;
}

static bool s_slot_is_local(SEnv *e, const TvAddrKey *k) {
    if (!(e->flags & TV_F_IGNORE_LOCAL_WRITES)) return false;
    if (k->kind == 0) {
        SSlot *sl = sslot_find(e, k);
        return sl && sl->local_only;
    }
    if (k->kind == 1) {
        SObj *o = sobj_find(e, k->base_id);
        return o && o->is_box && o->local_only;
    }
    return false;
}

static void s_clobber_nonlocal_mem(SEnv *e) {
    for (SSlot *sl = e->slots; sl; sl = sl->next) {
        if (!sl->local_only && sl->mem) smem_set_flag(sl->mem, false);
    }
    for (SObj *o = e->objs; o; o = o->next) {
        if (!o->local_only && o->mem) smem_set_flag(o->mem, false);
    }
}

static bool s_try_model_stdlib(SEnv *e, const IrInst *i, const IrFunc *callee) {
    if (!(e->flags & TV_F_MODEL_STDLIB_INTRINS)) return false;
    uint32_t own = ir_own_operands(i);
    if (callee && callee->symbol) {
        const char *sym = callee->symbol;
        /* Case A: literal init */
        if (i->result_count == 1 && own == 3) {
            static const char *const lit_syms[] = {
                "$sSi22_builtinIntegerLiteralSiBI_tcfC",
                "$sSu22_builtinIntegerLiteralSuBI_tcfC",
                "$ss4Int8V22_builtinIntegerLiteralABBI_tcfC",
                "$ss5Int16V22_builtinIntegerLiteralABBI_tcfC",
                "$ss5Int32V22_builtinIntegerLiteralABBI_tcfC",
                "$ss5Int64V22_builtinIntegerLiteralABBI_tcfC",
                "$ss5UInt8V22_builtinIntegerLiteralABBI_tcfC",
                "$ss6UInt16V22_builtinIntegerLiteralABBI_tcfC",
                "$ss6UInt32V22_builtinIntegerLiteralABBI_tcfC",
                "$ss6UInt64V22_builtinIntegerLiteralABBI_tcfC",
                "$sSb22_builtinBooleanLiteralSbBi1__tcfC",
            };
            for (size_t k = 0; k < sizeof lit_syms / sizeof *lit_syms; k++) {
                if (strcmp(sym, lit_syms[k]) == 0) {
                    e->vals[i->results[0]->id] = s_wrap_scalar(e, s_unwrap_scalar(e, e->vals[i->operands[1]->id], 64));
                    return true;
                }
            }
        }
        /* Case B: direct Swift.Int / Swift.UInt64 / Swift.Bool operators */
        if (i->result_count == 1 && own == 3 && strcmp(sym, "$sSb1nopyS2bFZ") == 0) {
            uint32_t x = s_unwrap_scalar(e, e->vals[i->operands[1]->id], 1);
            e->vals[i->results[0]->id] = s_wrap_scalar(e, mk_bin(e->dag, SO_XOR, x, mk_const(e->dag, 1, 1), 1));
            return true;
        }
        if (i->result_count == 1 && own == 4) {
            typedef struct { const char *sym; SymOp op; uint32_t bits; bool trap; bool mask_shift; } DSpec;
            static const DSpec dspecs[] = {
                {"$sSi1poiyS2i_SitFZ",         SO_SADD_O,   64, true,  false},
                {"$sSi1soiyS2i_SitFZ",         SO_SSUB_O,   64, true,  false},
                {"$sSi1moiyS2i_SitFZ",         SO_SMUL_O,   64, true,  false},
                {"$sSi1aoiyS2i_SitFZ",         SO_AND,      64, false, false},
                {"$sSi1ooiyS2i_SitFZ",         SO_OR,       64, false, false},
                {"$sSi1xoiyS2i_SitFZ",         SO_XOR,      64, false, false},
                {"$sSi3aggoiyS2i_SitFZ",       SO_ASHR,     64, false, true},
                {"$sSi3alloiyS2i_SitFZ",       SO_SHL,      64, false, true},
                {"$sSi2eeoiySbSi_SitFZ",       SO_CMP_EQ,   64, false, false},
                {"$sSi2neoiySbSi_SitFZ",       SO_CMP_NE,   64, false, false},
                {"$sSi1loiySbSi_SitFZ",        SO_CMP_SLT,  64, false, false},
                {"$sSi2leoiySbSi_SitFZ",       SO_CMP_SLE,  64, false, false},
                {"$sSi1goiySbSi_SitFZ",        SO_CMP_SGT,  64, false, false},
                {"$sSi2geoiySbSi_SitFZ",       SO_CMP_SGE,  64, false, false},
                {"$ss6UInt64V1aoiyA2B_ABtFZ",  SO_AND,      64, false, false},
                {"$ss6UInt64V1ooiyA2B_ABtFZ",  SO_OR,       64, false, false},
                {"$ss6UInt64V1xoiyA2B_ABtFZ",  SO_XOR,      64, false, false},
                {"$ss6UInt64V3aggoiyA2B_ABtFZ",SO_LSHR,     64, false, true},
                {"$ss6UInt64V3alloiyA2B_ABtFZ",SO_SHL,      64, false, true},
                {"$ss6UInt64V2eeoiySbAB_ABtFZ",SO_CMP_EQ,   64, false, false},
                {"$ss6UInt64V2neoiySbAB_ABtFZ",SO_CMP_NE,   64, false, false},
                {"$ss6UInt64V1loiySbAB_ABtFZ", SO_CMP_ULT,  64, false, false},
                {"$ss6UInt64V2leoiySbAB_ABtFZ",SO_CMP_ULE,  64, false, false},
                {"$ss6UInt64V1goiySbAB_ABtFZ", SO_CMP_UGT,  64, false, false},
                {"$ss6UInt64V2geoiySbAB_ABtFZ",SO_CMP_UGE,  64, false, false},
                {"$ss6UInt32V1aoiyA2B_ABtFZ",  SO_AND,      32, false, false},
                {"$ss6UInt32V1ooiyA2B_ABtFZ",  SO_OR,       32, false, false},
                {"$ss6UInt32V1xoiyA2B_ABtFZ",  SO_XOR,      32, false, false},
                {"$ss6UInt32V3aggoiyA2B_ABtFZ",SO_LSHR,     32, false, true},
                {"$ss6UInt32V3alloiyA2B_ABtFZ",SO_SHL,      32, false, true},
                {"$ss6UInt32V2eeoiySbAB_ABtFZ",SO_CMP_EQ,   32, false, false},
                {"$ss6UInt32V2neoiySbAB_ABtFZ",SO_CMP_NE,   32, false, false},
                {"$ss6UInt32V1loiySbAB_ABtFZ", SO_CMP_ULT,  32, false, false},
                {"$ss6UInt32V2leoiySbAB_ABtFZ",SO_CMP_ULE,  32, false, false},
                {"$ss6UInt32V1goiySbAB_ABtFZ", SO_CMP_UGT,  32, false, false},
                {"$ss6UInt32V2geoiySbAB_ABtFZ",SO_CMP_UGE,  32, false, false},
                {"$ss5Int32V1aoiyA2B_ABtFZ",   SO_AND,      32, false, false},
                {"$ss5Int32V1ooiyA2B_ABtFZ",   SO_OR,       32, false, false},
                {"$ss5Int32V1xoiyA2B_ABtFZ",   SO_XOR,      32, false, false},
                {"$ss5Int32V2eeoiySbAB_ABtFZ", SO_CMP_EQ,   32, false, false},
                {"$ss5Int32V2neoiySbAB_ABtFZ", SO_CMP_NE,   32, false, false},
                {"$ss5Int32V1loiySbAB_ABtFZ",  SO_CMP_SLT,  32, false, false},
                {"$ss5Int32V2leoiySbAB_ABtFZ", SO_CMP_SLE,  32, false, false},
                {"$ss5Int32V1goiySbAB_ABtFZ",  SO_CMP_SGT,  32, false, false},
                {"$ss5Int32V2geoiySbAB_ABtFZ", SO_CMP_SGE,  32, false, false},
                {"$ss5UInt8V1aoiyA2B_ABtFZ",   SO_AND,       8, false, false},
                {"$ss5UInt8V1ooiyA2B_ABtFZ",   SO_OR,        8, false, false},
                {"$ss5UInt8V1xoiyA2B_ABtFZ",   SO_XOR,       8, false, false},
                {"$ss5UInt8V2eeoiySbAB_ABtFZ", SO_CMP_EQ,    8, false, false},
                {"$ss5UInt8V2neoiySbAB_ABtFZ", SO_CMP_NE,    8, false, false},
                {"$ss5UInt8V1loiySbAB_ABtFZ",  SO_CMP_ULT,   8, false, false},
                {"$ss5UInt8V2leoiySbAB_ABtFZ", SO_CMP_ULE,   8, false, false},
                {"$ss5UInt8V1goiySbAB_ABtFZ",  SO_CMP_UGT,   8, false, false},
                {"$ss5UInt8V2geoiySbAB_ABtFZ", SO_CMP_UGE,   8, false, false},
                {"$sSd1poiyS2d_SdtFZ",         SO_FADD,     64, false, false},
                {"$sSd1soiyS2d_SdtFZ",         SO_FSUB,     64, false, false},
                {"$sSd1moiyS2d_SdtFZ",         SO_FMUL,     64, false, false},
                {"$sSd1doiyS2d_SdtFZ",         SO_FDIV,     64, false, false},
                {"$sSf1poiyS2f_SftFZ",         SO_FADD,     32, false, false},
                {"$sSf1soiyS2f_SftFZ",         SO_FSUB,     32, false, false},
                {"$sSf1moiyS2f_SftFZ",         SO_FMUL,     32, false, false},
                {"$sSf1doiyS2f_SftFZ",         SO_FDIV,     32, false, false},
                {"$sSb2eeoiySbSb_SbtFZ",       SO_CMP_EQ,    1, false, false},
                {"$sSb2neoiySbSb_SbtFZ",       SO_CMP_NE,    1, false, false},
            };
            for (size_t k = 0; k < sizeof dspecs / sizeof *dspecs; k++) {
                if (strcmp(sym, dspecs[k].sym) != 0) continue;
                uint32_t a = s_unwrap_scalar(e, e->vals[i->operands[1]->id], dspecs[k].bits);
                uint32_t b = s_unwrap_scalar(e, e->vals[i->operands[2]->id], dspecs[k].bits);
                if (dspecs[k].trap) {
                    const SymNode *na = &e->dag->nodes[a], *nb = &e->dag->nodes[b];
                    uint32_t vn = 0, fn = 0;
                    SymOp sop = dspecs[k].op;
                    if (na->kind == SN_CONST && nb->kind == SN_CONST) {
                        uint64_t r = 0; bool o = false;
                        eval_bin_const(sop, na->val, nb->val, dspecs[k].bits, &r, &o);
                        vn = mk_const(e->dag, r, dspecs[k].bits);
                        fn = mk_const(e->dag, o ? 1 : 0, 1);
                    } else if (sop == SO_SADD_O && nb->kind == SN_CONST && nb->val == 0) {
                        vn = a; fn = mk_const(e->dag, 0, 1);
                    } else if (sop == SO_SADD_O && na->kind == SN_CONST && na->val == 0) {
                        vn = b; fn = mk_const(e->dag, 0, 1);
                    } else if (sop == SO_SSUB_O && nb->kind == SN_CONST && nb->val == 0) {
                        vn = a; fn = mk_const(e->dag, 0, 1);
                    } else if (sop == SO_SSUB_O && a == b) {
                        vn = mk_const(e->dag, 0, dspecs[k].bits); fn = mk_const(e->dag, 0, 1);
                    } else if (sop == SO_SMUL_O &&
                               ((nb->kind == SN_CONST && nb->val == 0) || (na->kind == SN_CONST && na->val == 0))) {
                        vn = mk_const(e->dag, 0, dspecs[k].bits); fn = mk_const(e->dag, 0, 1);
                    } else if (sop == SO_SMUL_O && nb->kind == SN_CONST && nb->val == 1) {
                        vn = a; fn = mk_const(e->dag, 0, 1);
                    } else if (sop == SO_SMUL_O && na->kind == SN_CONST && na->val == 1) {
                        vn = b; fn = mk_const(e->dag, 0, 1);
                    } else {
                        vn = dag_intern(e->dag, (SymNode){.kind = SN_OVF_VAL, .op = sop, .bits = dspecs[k].bits, .a = a, .b = b});
                        fn = dag_intern(e->dag, (SymNode){.kind = SN_OVF_FLAG, .op = sop, .bits = dspecs[k].bits, .a = a, .b = b});
                    }
                    if (e->dag->nodes[fn].kind == SN_CONST) {
                        if (e->dag->nodes[fn].val != 0) {
                            strace_push(e->arena, &e->trace, (SEvent){.kind = TV_EV_TRAP, .label = "arithmetic overflow"});
                            e->stop = true;
                            return true;
                        }
                    } else {
                        SEvent ev = {.kind = TV_EV_TRAP, .label = "arithmetic overflow", .arg_count = 1};
                        ev.args[0] = (SVal){.kind = SV_EXPR, .expr = fn};
                        strace_push(e->arena, &e->trace, ev);
                    }
                    e->vals[i->results[0]->id] = s_wrap_scalar(e, vn);
                } else {
                    if (dspecs[k].mask_shift)
                        b = mk_bin(e->dag, SO_AND, b, mk_const(e->dag, dspecs[k].bits - 1u, dspecs[k].bits), dspecs[k].bits);
                    uint32_t rn = mk_bin(e->dag, dspecs[k].op, a, b, dspecs[k].bits);
                    e->vals[i->results[0]->id] = s_wrap_scalar(e, rn);
                }
                return true;
            }
        }
    }
    /* Case C & D: indirect FixedWidthInteger &+ / &- / &* and BinaryInteger >> / << */
    if (i->result_count == 0 && own == 5 && s_is_stdlib_addr_apply(i)) {
        const IrInst *cdef = i->operands[0]->def;
        IrValue *out_a = i->operands[1], *lhs_a = i->operands[2], *rhs_a = i->operands[3];
        uint32_t bits = 0, rbits = 0;
        bool is_signed = false, rsigned = false;
        if (!s_std_int_ty(out_a->ty, &bits, &is_signed)) return false;
        SMem *ml = smem_resolve(e, &e->vals[lhs_a->id].addr);
        SMem *mr = smem_resolve(e, &e->vals[rhs_a->id].addr);
        SMem *mo = smem_resolve(e, &e->vals[out_a->id].addr);
        if (!ml || !mr || !mo || !ml->set || !mr->set) return false;
        uint32_t a = s_unwrap_scalar(e, ml->val, bits);
        uint32_t b = s_unwrap_scalar(e, mr->val, bits);
        SymOp sop = SO_NONE;
        bool is_shift = false;
        if (cdef->op == IR_FUNCTION_REF_OP && cdef->at.func && cdef->at.func->symbol) {
            if (strcmp(cdef->at.func->symbol, "$ss17FixedWidthIntegerPsE2apoiyxx_xtFZ") == 0) sop = SO_ADD;
            else if (strcmp(cdef->at.func->symbol, "$ss17FixedWidthIntegerPsE2asoiyxx_xtFZ") == 0) sop = SO_SUB;
        } else if (cdef->op == IR_WITNESS_METHOD_OP && cdef->at.decl) {
            if (sv_eq_cstr(cdef->at.decl->name, "&*")) sop = SO_MUL;
            else if (sv_eq_cstr(cdef->at.decl->name, "<<")) { sop = SO_SHL; is_shift = true; }
            else if (sv_eq_cstr(cdef->at.decl->name, ">>")) { sop = is_signed ? SO_ASHR : SO_LSHR; is_shift = true; }
        }
        if (sop == SO_NONE) return false;
        if (is_shift) {
            if (!s_std_int_ty(rhs_a->ty, &rbits, &rsigned)) return false;
            if (e->dag->nodes[b].kind != SN_CONST) return false;
            uint64_t sh = mask_bits(e->dag->nodes[b].val, rbits);
            if (rsigned && sext_bits(sh, rbits) < 0) return false;
            if (sh >= bits) return false;
            b = mk_const(e->dag, sh, bits);
        }
        SVal res = s_wrap_scalar(e, mk_bin(e->dag, sop, a, b, bits));
        TvAddrKey ok = e->vals[out_a->id].addr;
        if (!s_slot_is_local(e, &ok)) {
            SEvent ev = {.kind = TV_EV_WRITE, .addr = ok, .arg_count = 1};
            ev.args[0] = res;
            strace_push(e->arena, &e->trace, ev);
        }
        e->write_epoch++;
        mo->val = res;
        smem_set_flag(mo, true);
        return true;
    }
    /* Case E & F: indirect FixedWidthInteger &+=/&-=/&*= and direct compound ops */
    if (i->result_count == 0 && own == 4 && s_is_stdlib_addr_apply(i)) {
        const IrInst *cdef = i->operands[0]->def;
        const char *sym = cdef->at.func->symbol;
        IrValue *lhs_a = i->operands[1], *rhs = i->operands[2];
        SMem *ml = smem_resolve(e, &e->vals[lhs_a->id].addr);
        if (!ml || !ml->set) return false;
        uint32_t bits = 0;
        bool is_signed = false, trap = false, is_addr_rhs = false;
        SymOp sop = SO_NONE;
        if (strcmp(sym, "$ss17FixedWidthIntegerPsE3apeoiyyxz_xtFZ") == 0) { sop = SO_ADD; is_addr_rhs = true; }
        else if (strcmp(sym, "$ss17FixedWidthIntegerPsE3aseoiyyxz_xtFZ") == 0) { sop = SO_SUB; is_addr_rhs = true; }
        else if (strcmp(sym, "$ss17FixedWidthIntegerPsE3ameoiyyxz_xtFZ") == 0) { sop = SO_MUL; is_addr_rhs = true; }
        else if (strcmp(sym, "$sSi2peoiyySiz_SitFZ") == 0) { sop = SO_SADD_O; trap = true; bits = 64; is_signed = true; }
        else if (strcmp(sym, "$sSi2seoiyySiz_SitFZ") == 0) { sop = SO_SSUB_O; trap = true; bits = 64; is_signed = true; }
        else if (strcmp(sym, "$sSi2meoiyySiz_SitFZ") == 0) { sop = SO_SMUL_O; trap = true; bits = 64; is_signed = true; }
        else if (strcmp(sym, "$sSi2aeoiyySiz_SitFZ") == 0 || strcmp(sym, "$ss6UInt64V2aeoiyyABz_ABtFZ") == 0) { sop = SO_AND; bits = 64; }
        else if (strcmp(sym, "$sSi2oeoiyySiz_SitFZ") == 0 || strcmp(sym, "$ss6UInt64V2oeoiyyABz_ABtFZ") == 0) { sop = SO_OR; bits = 64; }
        else if (strcmp(sym, "$sSi2xeoiyySiz_SitFZ") == 0 || strcmp(sym, "$ss6UInt64V2xeoiyyABz_ABtFZ") == 0) { sop = SO_XOR; bits = 64; }
        else if (strcmp(sym, "$sSd2peoiyySdz_SdtFZ") == 0) { sop = SO_FADD; bits = 64; }
        else if (strcmp(sym, "$sSd2seoiyySdz_SdtFZ") == 0) { sop = SO_FSUB; bits = 64; }
        else if (strcmp(sym, "$sSd2meoiyySdz_SdtFZ") == 0) { sop = SO_FMUL; bits = 64; }
        else if (strcmp(sym, "$sSd2deoiyySdz_SdtFZ") == 0) { sop = SO_FDIV; bits = 64; }
        else if (strcmp(sym, "$sSf2peoiyySfz_SftFZ") == 0) { sop = SO_FADD; bits = 32; }
        else if (strcmp(sym, "$sSf2seoiyySfz_SftFZ") == 0) { sop = SO_FSUB; bits = 32; }
        else if (strcmp(sym, "$sSf2meoiyySfz_SftFZ") == 0) { sop = SO_FMUL; bits = 32; }
        else if (strcmp(sym, "$sSf2deoiyySfz_SftFZ") == 0) { sop = SO_FDIV; bits = 32; }
        else return false;
        if (is_addr_rhs && !s_std_int_ty(lhs_a->ty, &bits, &is_signed)) return false;
        (void)is_signed;
        SVal rhs_val;
        if (is_addr_rhs) {
            SMem *mr = smem_resolve(e, &e->vals[rhs->id].addr);
            if (!mr || !mr->set) return false;
            rhs_val = mr->val;
        } else {
            rhs_val = e->vals[rhs->id];
        }
        uint32_t a = s_unwrap_scalar(e, ml->val, bits);
        uint32_t b = s_unwrap_scalar(e, rhs_val, bits);
        uint32_t rn = 0;
        if (trap) {
            uint32_t fn = 0;
            const SymNode *na = &e->dag->nodes[a], *nb = &e->dag->nodes[b];
            if (na->kind == SN_CONST && nb->kind == SN_CONST) {
                uint64_t r = 0; bool o = false;
                eval_bin_const(sop, na->val, nb->val, bits, &r, &o);
                rn = mk_const(e->dag, r, bits);
                fn = mk_const(e->dag, o ? 1 : 0, 1);
            } else {
                rn = dag_intern(e->dag, (SymNode){.kind = SN_OVF_VAL, .op = sop, .bits = bits, .a = a, .b = b});
                fn = dag_intern(e->dag, (SymNode){.kind = SN_OVF_FLAG, .op = sop, .bits = bits, .a = a, .b = b});
            }
            if (e->dag->nodes[fn].kind == SN_CONST) {
                if (e->dag->nodes[fn].val != 0) {
                    strace_push(e->arena, &e->trace, (SEvent){.kind = TV_EV_TRAP, .label = "arithmetic overflow"});
                    e->stop = true;
                    return true;
                }
            } else {
                SEvent ev = {.kind = TV_EV_TRAP, .label = "arithmetic overflow", .arg_count = 1};
                ev.args[0] = (SVal){.kind = SV_EXPR, .expr = fn};
                strace_push(e->arena, &e->trace, ev);
            }
        } else {
            rn = mk_bin(e->dag, sop, a, b, bits);
        }
        SVal res = s_wrap_scalar(e, rn);
        TvAddrKey ok = e->vals[lhs_a->id].addr;
        if (!s_slot_is_local(e, &ok)) {
            SEvent ev = {.kind = TV_EV_WRITE, .addr = ok, .arg_count = 1};
            ev.args[0] = res;
            strace_push(e->arena, &e->trace, ev);
        }
        e->write_epoch++;
        ml->val = res;
        smem_set_flag(ml, true);
        return true;
    }
    return false;
}

static bool s_run_func(SEnv *e) {
    const IrFunc *f = e->f;
    if (!f || !f->blocks.count) return true;
    e->vals = ONE_NEW_N(e->arena, SVal, f->value_count + 1);
    e->local_stack = s_find_local_stacks(f, e->arena, e->flags);
    e->local_stack_cap = f->value_count;
    e->next_local_alloc_id = 0x80000000u;
    uint32_t *visits = ONE_NEW_N(e->arena, uint32_t, f->block_count + 1);

    IrBlock *bb = f->blocks.items[0];
    e->nparams = bb->params.count;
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
                e->vals[pv->id] = (SVal){.kind = SV_ADDR, .addr = first_addr_key};
                continue;
            }
            TvAddrKey k = {.kind = 3, .base_id = p + 1};
            if (!have_first_addr) {
                have_first_addr = true;
                first_addr_key = k;
                first_addr_ty = pv->ty;
            }
            SSlot *sl = ONE_NEW(e->arena, SSlot);
            sl->key = k;
            sl->mem = ONE_NEW(e->arena, SMem);
            smem_shape(e, sl->mem, pv->ty);
            sl->next = e->slots;
            e->slots = sl;
            e->vals[pv->id] = (SVal){.kind = SV_ADDR, .addr = k};
        } else if (pv->own == IR_OWNED) {
            SObj *o = sobj_new(e, pv->ty, false, false);
            e->vals[pv->id] = (SVal){.kind = SV_OBJ, .obj_id = o->id};
        } else if (pv->own == IR_GUARANTEED) {
            SObj *o = sobj_new(e, pv->ty, false, true);
            e->vals[pv->id] = (SVal){.kind = SV_OBJ, .obj_id = o->id};
        } else {
            uint32_t sbits = 0; bool ssigned = false;
            if (s_std_int_ty(pv->ty, &sbits, &ssigned)) {
                e->vals[pv->id] = s_wrap_scalar(e, mk_param(e->dag, p, sbits));
            } else if (pv->ty && ty_decl(pv->ty) && ty_decl(pv->ty)->kind == DCL_STRUCT &&
                       ty_decl(pv->ty)->parent && sv_eq_cstr(ty_decl(pv->ty)->parent->name, "Swift") &&
                       sv_eq_cstr(ty_decl(pv->ty)->name, "Bool")) {
                e->vals[pv->id] = s_wrap_scalar(e, mk_param(e->dag, p, 1));
            } else {
                e->vals[pv->id] = (SVal){.kind = SV_EXPR, .expr = mk_param(e->dag, p, ty_bits(pv->ty))};
            }
        }
    }

    uint32_t steps = 0;
    while (bb && !e->stop) {
        if (++steps > 256 || (bb->id <= f->block_count && ++visits[bb->id] > e->max_unroll)) {
            strace_push(e->arena, &e->trace, (SEvent){.kind = TV_EV_TIMEOUT});
            return true;
        }
        IrBlock *next = NULL;
        for (const IrInst *i = bb->first; i && !e->stop; i = i->next) {
            switch (i->op) {
            case IR_INTEGER_LITERAL_OP:
                e->vals[i->results[0]->id] = (SVal){
                    .kind = SV_EXPR,
                    .expr = mk_const(e->dag, parse_decimal_sv(i->at.text), ty_bits(i->results[0]->ty))
                };
                break;
            case IR_FLOAT_LITERAL_OP:
                e->vals[i->results[0]->id] = (SVal){
                    .kind = SV_EXPR,
                    .expr = dag_intern(e->dag, (SymNode){.kind = SN_FLOAT, .bits = ty_bits(i->results[0]->ty), .val = i->at.number})
                };
                break;
            case IR_STRING_LITERAL_OP:
                e->vals[i->results[0]->id] = (SVal){
                    .kind = SV_EXPR,
                    .expr = dag_intern(e->dag, (SymNode){.kind = SN_STRING, .bits = 64, .val = i->at.number,
                                                         .ptr = i->at.text.ptr, .aux = i->at.text.len})
                };
                break;
            case IR_METATYPE_OP:
                e->vals[i->results[0]->id] = (SVal){
                    .kind = SV_EXPR,
                    .expr = dag_intern(e->dag, (SymNode){.kind = SN_META, .bits = 64, .val = i->at.number, .ptr = i->at.ty})
                };
                break;
            case IR_FUNCTION_REF_OP:
                e->vals[i->results[0]->id] = (SVal){
                    .kind = SV_EXPR,
                    .expr = dag_intern(e->dag, (SymNode){.kind = SN_FUNC, .bits = 64, .ptr = i->at.func})
                };
                break;
            case IR_UNDEF_OP:
                e->vals[i->results[0]->id] = (SVal){
                    .kind = SV_EXPR,
                    .expr = mk_const(e->dag, 0, ty_bits(i->results[0]->ty))
                };
                break;
            case IR_COPY_VALUE_OP: {
                SVal v = e->vals[i->operands[0]->id];
                if (i->results[0]->own != IR_NONE) s_retain(e, v);
                e->vals[i->results[0]->id] = v;
                break;
            }
            case IR_BEGIN_BORROW_OP: {
                SVal v = e->vals[i->operands[0]->id];
                if (v.kind == SV_OBJ) {
                    SObj *o = sobj_find(e, v.obj_id);
                    if (!o || o->freed) {
                        strace_push(e->arena, &e->trace, (SEvent){.kind = TV_EV_USE_AFTER_FREE, .obj_id = v.obj_id});
                        e->stop = true;
                    }
                }
                e->vals[i->results[0]->id] = v;
                break;
            }
            case IR_END_BORROW_OP:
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
            case IR_END_ACCESS_OP:
            case IR_DEBUG_VALUE_OP:
            case IR_FIX_LIFETIME_OP:
                break;
            case IR_DESTROY_VALUE_OP:
                s_release(e, e->vals[i->operands[0]->id]);
                break;
            case IR_ALLOC_STACK_OP: {
                bool is_loc = (e->flags & TV_F_IGNORE_LOCAL_WRITES) &&
                              i->results[0]->id < e->local_stack_cap &&
                              e->local_stack[i->results[0]->id];
                TvAddrKey k = {.kind = 0, .base_id = is_loc ? ++e->next_local_alloc_id : ++e->next_alloc_id};
                SSlot *sl = ONE_NEW(e->arena, SSlot);
                sl->key = k;
                sl->local_only = is_loc;
                sl->mem = ONE_NEW(e->arena, SMem);
                smem_shape(e, sl->mem, i->at.ty);
                sl->next = e->slots;
                e->slots = sl;
                e->vals[i->results[0]->id] = (SVal){.kind = SV_ADDR, .addr = k};
                break;
            }
            case IR_DEALLOC_STACK_OP: {
                SVal av = e->vals[i->operands[0]->id];
                SSlot *sl = sslot_find(e, &av.addr);
                if (sl) {
                    if (smem_any_set(sl->mem)) {
                        strace_push(e->arena, &e->trace, (SEvent){.kind = TV_EV_LEAK, .addr = av.addr});
                    }
                    sl->dead = true;
                }
                break;
            }
            case IR_ALLOC_BOX_OP: {
                SObj *box = sobj_new(e, i->at.ty, true, false);
                if ((e->flags & TV_F_IGNORE_LOCAL_WRITES) && i->result_count == 1)
                    box->local_only = s_is_local_box_def(e->f, i->results[0], e->flags);
                box->alloc_id = box->local_only ? ++e->next_local_alloc_id : ++e->next_alloc_id;
                e->vals[i->results[0]->id] = (SVal){.kind = SV_OBJ, .obj_id = box->id};
                break;
            }
            case IR_PROJECT_BOX_OP: {
                SVal bv = e->vals[i->operands[0]->id];
                TvAddrKey k = {.kind = 1, .base_id = bv.obj_id};
                e->vals[i->results[0]->id] = (SVal){.kind = SV_ADDR, .addr = k};
                break;
            }
            case IR_DEALLOC_BOX_OP: {
                SVal bv = e->vals[i->operands[0]->id];
                SObj *box = sobj_find(e, bv.obj_id);
                if (box && box->mem && smem_any_set(box->mem)) {
                    strace_push(e->arena, &e->trace, (SEvent){.kind = TV_EV_LEAK, .obj_id = box->id});
                }
                s_release(e, bv);
                break;
            }
            case IR_STRUCT_ELEMENT_ADDR_OP: {
                SVal base = e->vals[i->operands[0]->id];
                TvAddrKey k = base.addr;
                if (k.path_len < TV_MAX_PATH) {
                    k.path[k.path_len++] = field_index(e->w, i->operands[0]->ty, i->at.decl);
                }
                e->vals[i->results[0]->id] = (SVal){.kind = SV_ADDR, .addr = k};
                break;
            }
            case IR_TUPLE_ELEMENT_ADDR_OP: {
                SVal base = e->vals[i->operands[0]->id];
                TvAddrKey k = base.addr;
                if (k.path_len < TV_MAX_PATH) k.path[k.path_len++] = i->at.index;
                e->vals[i->results[0]->id] = (SVal){.kind = SV_ADDR, .addr = k};
                break;
            }
            case IR_REF_ELEMENT_ADDR_OP: {
                SVal base = e->vals[i->operands[0]->id];
                TvAddrKey k = {.kind = 2, .base_id = base.obj_id, .path_len = 1};
                k.path[0] = field_index(e->w, i->operands[0]->ty, i->at.decl);
                e->vals[i->results[0]->id] = (SVal){.kind = SV_ADDR, .addr = k};
                break;
            }
            case IR_STORE_OP: {
                SVal v = e->vals[i->operands[0]->id];
                SVal av = e->vals[i->operands[1]->id];
                if (!s_slot_is_local(e, &av.addr)) {
                    SEvent ev = {.kind = TV_EV_WRITE, .addr = s_norm_ev_addr(e, av.addr), .arg_count = 1};
                    ev.args[0] = v;
                    strace_push(e->arena, &e->trace, ev);
                }
                e->write_epoch++;
                SMem *m = smem_resolve(e, &av.addr);
                if (m) {
                    if ((i->at.flags & IR_F_ASSIGN) && m->set) smem_destroy_val(e, m);
                    m->val = v;
                    smem_set_flag(m, true);
                }
                break;
            }
            case IR_LOAD_OP:
            case IR_LOAD_BORROW_OP: {
                SVal av = e->vals[i->operands[0]->id];
                SMem *m = smem_resolve(e, &av.addr);
                if (m && m->set && m->val.kind != SV_NONE && (!m->has_parts || m->val.kind == SV_PARTS)) {
                    SVal v = m->val;
                    if (i->op == IR_LOAD_OP && (i->at.flags & IR_F_TAKE)) {
                        smem_set_flag(m, false);
                        m->val = (SVal){0};
                    } else if (i->op == IR_LOAD_OP && (i->at.flags & IR_F_COPY)) {
                        s_retain(e, v);
                    }
                    e->vals[i->results[0]->id] = v;
                } else {
                    uint32_t fn = dag_intern(e->dag, (SymNode){
                        .kind = SN_LOAD_FRESH, .bits = ty_bits(i->results[0]->ty),
                        .val = e->write_epoch, .addr = s_norm_ev_addr(e, av.addr)
                    });
                    e->vals[i->results[0]->id] = s_fresh_for_type(e, i->results[0]->ty, fn,
                                                                  i->op == IR_LOAD_BORROW_OP);
                }
                break;
            }
            case IR_COPY_ADDR_OP: {
                SVal from = e->vals[i->operands[0]->id];
                SVal to = e->vals[i->operands[1]->id];
                SMem *ms = smem_resolve(e, &from.addr);
                SMem *md = smem_resolve(e, &to.addr);
                SVal v = (ms && ms->set) ? ms->val : (SVal){
                    .kind = SV_EXPR,
                    .expr = dag_intern(e->dag, (SymNode){
                        .kind = SN_LOAD_FRESH, .bits = 64, .val = e->write_epoch, .addr = s_norm_ev_addr(e, from.addr)
                    })
                };
                if (ms && (i->at.flags & IR_F_TAKE)) { smem_set_flag(ms, false); ms->val = (SVal){0}; }
                else if (v.kind == SV_OBJ) s_retain(e, v);
                SEvent ev = {.kind = TV_EV_WRITE, .addr = s_norm_ev_addr(e, to.addr), .arg_count = 1};
                ev.args[0] = v;
                strace_push(e->arena, &e->trace, ev);
                e->write_epoch++;
                if (md) {
                    if (!(i->at.flags & IR_F_INIT) && md->set) smem_destroy_val(e, md);
                    md->val = v;
                    smem_set_flag(md, true);
                }
                break;
            }
            case IR_DESTROY_ADDR_OP: {
                SVal av = e->vals[i->operands[0]->id];
                SMem *m = smem_resolve(e, &av.addr);
                if (m) smem_destroy_val(e, m);
                break;
            }
            case IR_STRUCT_OP:
            case IR_TUPLE_OP: {
                SVal *parts = ONE_NEW_N(e->arena, SVal, i->operand_count + 1);
                for (uint32_t k = 0; k < i->operand_count; k++) parts[k] = e->vals[i->operands[k]->id];
                e->vals[i->results[0]->id] = (SVal){.kind = SV_PARTS, .parts = parts, .count = i->operand_count};
                break;
            }
            case IR_STRUCT_EXTRACT_OP: {
                SVal base = e->vals[i->operands[0]->id];
                uint32_t idx = field_index(e->w, i->operands[0]->ty, i->at.decl);
                if (base.kind == SV_PARTS && idx < base.count) e->vals[i->results[0]->id] = base.parts[idx];
                else e->vals[i->results[0]->id] = s_fresh_for_type(e, i->results[0]->ty,
                                                                   mk_const(e->dag, idx, 64), true);
                break;
            }
            case IR_TUPLE_EXTRACT_OP: {
                SVal base = e->vals[i->operands[0]->id];
                uint32_t idx = i->at.index;
                if (base.kind == SV_PARTS && idx < base.count) e->vals[i->results[0]->id] = base.parts[idx];
                else e->vals[i->results[0]->id] = s_fresh_for_type(e, i->results[0]->ty,
                                                                   mk_const(e->dag, idx, 64), true);
                break;
            }
            case IR_ENUM_OP: {
                SVal *pl = NULL;
                uint32_t cnt = 0;
                if (i->operand_count) {
                    pl = ONE_NEW(e->arena, SVal);
                    *pl = e->vals[i->operands[0]->id];
                    cnt = 1;
                }
                e->vals[i->results[0]->id] = (SVal){.kind = SV_ENUM, .enum_case = i->at.decl, .parts = pl, .count = cnt};
                break;
            }
            case IR_SELECT_ENUM_OP: {
                SVal ev = e->vals[i->operands[0]->id];
                SVal picked = {0};
                bool found = false;
                if (ev.kind == SV_ENUM) {
                    SVal def_v = {0};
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
                    if (!found && has_def) { picked = def_v; found = true; }
                }
                e->vals[i->results[0]->id] = found ? picked : s_fresh_for_type(e, i->results[0]->ty, 0, false);
                break;
            }
            case IR_BUILTIN_OP: {
                SVal r = s_eval_builtin(e, i);
                if (i->result_count) e->vals[i->results[0]->id] = r;
                break;
            }
            case IR_COND_FAIL_OP: {
                SVal cv = e->vals[i->operands[0]->id];
                uint32_t cn = cv.kind == SV_EXPR ? cv.expr : mk_const(e->dag, 0, 1);
                if (e->dag->nodes[cn].kind == SN_CONST) {
                    if (e->dag->nodes[cn].val != 0) {
                        strace_push(e->arena, &e->trace, (SEvent){
                            .kind = TV_EV_TRAP,
                            .label = i->at.text.len ? one_printf(e->arena, "%.*s", (int)i->at.text.len, i->at.text.ptr) : "cond_fail"
                        });
                        e->stop = true;
                    }
                } else {
                    bool already_checked = false;
                    for (uint32_t k = 0; k < e->checked_fail_count; k++) {
                        if (e->checked_fail_exprs[k] == cn) { already_checked = true; break; }
                    }
                    if (!already_checked) {
                        if (e->checked_fail_count < 32)
                            e->checked_fail_exprs[e->checked_fail_count++] = cn;
                        SEvent ev = {.kind = TV_EV_TRAP, .label = i->at.text.len ? one_printf(e->arena, "%.*s", (int)i->at.text.len, i->at.text.ptr) : "cond_fail",
                                     .arg_count = 1};
                        ev.args[0] = (SVal){.kind = SV_EXPR, .expr = cn};
                        strace_push(e->arena, &e->trace, ev);
                    }
                }
                break;
            }
            case IR_APPLY_OP: {
                SVal fv = e->vals[i->operands[0]->id];
                const IrFunc *callee = (fv.kind == SV_EXPR && e->dag->nodes[fv.expr].kind == SN_FUNC)
                                       ? (const IrFunc *)e->dag->nodes[fv.expr].ptr : NULL;
                if (s_try_model_stdlib(e, i, callee)) break;
                const char *sym = callee ? callee->symbol : "<indirect>";
                SEvent ev = {.kind = TV_EV_CALL, .label = sym};
                uint32_t ac = i->operand_count > 1 ? i->operand_count - 1 : 0;
                ev.arg_count = ac < TV_MAX_ARGS ? ac : TV_MAX_ARGS;
                for (uint32_t k = 0; k < ac; k++) {
                    SVal av = e->vals[i->operands[k + 1]->id];
                    if (k < TV_MAX_ARGS) {
                        ev.args[k] = av;
                        if (av.kind == SV_ADDR) ev.args[k].addr = s_norm_ev_addr(e, av.addr);
                    }
                    if (callee && callee->sig && k < callee->sig->param_count &&
                        callee->sig->params[k].conv == IR_IN_OWNED) {
                        s_release(e, av);
                    }
                }
                strace_push(e->arena, &e->trace, ev);
                if (e->stop) break;
                e->write_epoch++;
                s_clobber_nonlocal_mem(e);
                if (i->result_count) {
                    const IrValue *rv = i->results[0];
                    if (rv->own == IR_OWNED || ty_is_ref_like(e->w, rv->ty)) {
                        SObj *o = sobj_new(e, rv->ty, false, false);
                        e->vals[rv->id] = (SVal){.kind = SV_OBJ, .obj_id = o->id};
                    } else if (ty_bits(rv->ty) == 1) {
                        uint32_t c = take_choice(e, 0);
                        e->vals[rv->id] = (SVal){.kind = SV_EXPR, .expr = mk_const(e->dag, c & 1u, 1)};
                    } else {
                        SymNode sn = {.kind = SN_CALL_RET, .bits = ty_bits(rv->ty), .a = ++e->call_seq,
                                      .ptr = callee, .aux = ev.arg_count};
                        for (uint32_t k = 0; k < ev.arg_count; k++) {
                            sn.args[k] = ev.args[k].kind == SV_EXPR ? ev.args[k].expr : mk_const(e->dag, ev.args[k].obj_id, 64);
                        }
                        e->vals[rv->id] = (SVal){.kind = SV_EXPR, .expr = dag_intern(e->dag, sn)};
                    }
                }
                break;
            }
            case IR_TRY_APPLY_OP: {
                SVal fv = e->vals[i->operands[0]->id];
                const IrFunc *callee = (fv.kind == SV_EXPR && e->dag->nodes[fv.expr].kind == SN_FUNC)
                                       ? (const IrFunc *)e->dag->nodes[fv.expr].ptr : NULL;
                uint32_t own_ops = ir_own_operands(i);
                uint32_t ac = own_ops > 1 ? own_ops - 1 : 0;
                SEvent ev = {.kind = TV_EV_CALL, .label = callee ? callee->symbol : "<indirect>"};
                ev.arg_count = ac < TV_MAX_ARGS ? ac : TV_MAX_ARGS;
                for (uint32_t k = 0; k < ac; k++) {
                    SVal av = e->vals[i->operands[k + 1]->id];
                    if (k < TV_MAX_ARGS) {
                        ev.args[k] = av;
                        if (av.kind == SV_ADDR) ev.args[k].addr = s_norm_ev_addr(e, av.addr);
                    }
                    if (callee && callee->sig && k < callee->sig->param_count &&
                        callee->sig->params[k].conv == IR_IN_OWNED) {
                        s_release(e, av);
                    }
                }
                strace_push(e->arena, &e->trace, ev);
                e->write_epoch++;
                s_clobber_nonlocal_mem(e);
                uint32_t c = take_choice(e, 0) & 1u;
                IrBlock *to = i->at.succs[c].block;
                if (c == 0) {
                    if (to->params.count) {
                        const IrValue *rv = to->params.items[0];
                        if (rv->own == IR_OWNED || ty_is_ref_like(e->w, rv->ty)) {
                            SObj *o = sobj_new(e, rv->ty, false, false);
                            e->vals[rv->id] = (SVal){.kind = SV_OBJ, .obj_id = o->id};
                        } else {
                            SymNode sn = {.kind = SN_CALL_RET, .bits = ty_bits(rv->ty), .a = ++e->call_seq,
                                          .ptr = callee, .aux = ev.arg_count};
                            e->vals[rv->id] = (SVal){.kind = SV_EXPR, .expr = dag_intern(e->dag, sn)};
                        }
                    }
                } else {
                    if (to->params.count) {
                        const IrValue *tv = to->params.items[0];
                        SObj *o = sobj_new(e, tv->ty, false, false);
                        e->vals[tv->id] = (SVal){.kind = SV_OBJ, .obj_id = o->id};
                    }
                }
                next = to;
                break;
            }
            case IR_BR_OP: {
                const IrSucc *s = &i->at.succs[0];
                SVal tmp[16];
                uint32_t n = s->count < 16 ? s->count : 16;
                for (uint32_t k = 0; k < n; k++) tmp[k] = e->vals[i->operands[s->first + k]->id];
                for (uint32_t k = 0; k < n && k < s->block->params.count; k++) {
                    e->vals[s->block->params.items[k]->id] = tmp[k];
                }
                next = s->block;
                break;
            }
            case IR_COND_BR_OP: {
                SVal cv = e->vals[i->operands[0]->id];
                uint32_t cn = cv.kind == SV_EXPR ? cv.expr : mk_const(e->dag, 0, 1);
                uint32_t which = 0;
                if (e->dag->nodes[cn].kind == SN_CONST) {
                    which = e->dag->nodes[cn].val ? 0u : 1u;
                } else {
                    which = take_conditional(e, cn);
                }
                const IrSucc *s = &i->at.succs[which];
                SVal tmp[16];
                uint32_t n = s->count < 16 ? s->count : 16;
                for (uint32_t k = 0; k < n; k++) tmp[k] = e->vals[i->operands[s->first + k]->id];
                for (uint32_t k = 0; k < n && k < s->block->params.count; k++) {
                    e->vals[s->block->params.items[k]->id] = tmp[k];
                }
                next = s->block;
                break;
            }
            case IR_SWITCH_VALUE_OP: {
                SVal cv = e->vals[i->operands[0]->id];
                uint32_t cn = cv.kind == SV_EXPR ? cv.expr : mk_const(e->dag, 0, 64);
                uint32_t pick = i->at.succ_count - 1;
                if (e->dag->nodes[cn].kind == SN_CONST) {
                    uint64_t val = e->dag->nodes[cn].val;
                    for (uint32_t k = 0; k < i->at.case_count && k < i->at.succ_count; k++) {
                        if (i->at.cases[k].is_default) { pick = k; continue; }
                        if (i->at.cases[k].number == val) { pick = k; break; }
                    }
                } else {
                    pick = take_choice(e, cn) % i->at.succ_count;
                }
                const IrSucc *s = &i->at.succs[pick];
                SVal tmp[16];
                uint32_t n = s->count < 16 ? s->count : 16;
                for (uint32_t k = 0; k < n; k++) tmp[k] = e->vals[i->operands[s->first + k]->id];
                for (uint32_t k = 0; k < n && k < s->block->params.count; k++) {
                    e->vals[s->block->params.items[k]->id] = tmp[k];
                }
                next = s->block;
                break;
            }
            case IR_SWITCH_ENUM_OP: {
                SVal ev = e->vals[i->operands[0]->id];
                uint32_t pick = i->at.succ_count - 1;
                if (ev.kind == SV_ENUM) {
                    for (uint32_t k = 0; k < i->at.case_count; k++) {
                        if (i->at.cases[k].is_default) { pick = k; continue; }
                        if (i->at.cases[k].decl == ev.enum_case) {
                            pick = k;
                            break;
                        }
                    }
                } else {
                    pick = take_choice(e, 0) % i->at.succ_count;
                }
                const IrSucc *edge = &i->at.succs[pick];
                IrBlock *to = edge->block;
                uint32_t first = to->params.count - edge->count;
                SVal small[16];
                SVal *args = edge->count <= 16 ? small : ONE_NEW_N(e->arena, SVal, edge->count);
                for (uint32_t k = 0; k < edge->count; k++)
                    args[k] = e->vals[i->operands[edge->first + k]->id];
                if (first && i->at.cases[pick].is_default)
                    e->vals[to->params.items[0]->id] = ev;
                else if (first && ev.kind == SV_ENUM && ev.count && ev.parts)
                    e->vals[to->params.items[0]->id] = ev.parts[0];
                for (uint32_t k = 0; k < edge->count; k++)
                    e->vals[to->params.items[first + k]->id] = args[k];
                next = to;
                break;
            }
            case IR_RETURN_OP: {
                SEvent ev = {.kind = TV_EV_RETURN, .arg_count = i->operand_count < TV_MAX_ARGS ? i->operand_count : TV_MAX_ARGS};
                for (uint32_t k = 0; k < i->operand_count; k++) {
                    SVal rv = e->vals[i->operands[k]->id];
                    if (k < TV_MAX_ARGS) ev.args[k] = rv;
                    if (i->operands[k]->own == IR_OWNED && rv.kind == SV_OBJ) {
                        SObj *o = sobj_find(e, rv.obj_id);
                        if (!o || o->freed || o->rc == 0) {
                            strace_push(e->arena, &e->trace, (SEvent){.kind = TV_EV_USE_AFTER_FREE, .obj_id = rv.obj_id});
                        } else {
                            o->rc--;
                        }
                    }
                }
                strace_push(e->arena, &e->trace, ev);
                s_check_leaks(e);
                e->stop = true;
                break;
            }
            case IR_THROW_OP: {
                SEvent ev = {.kind = TV_EV_THROW, .arg_count = i->operand_count ? 1 : 0};
                if (i->operand_count) {
                    SVal tv = e->vals[i->operands[0]->id];
                    ev.args[0] = tv;
                    if (tv.kind == SV_OBJ) {
                        SObj *o = sobj_find(e, tv.obj_id);
                        if (o && !o->freed && o->rc > 0) o->rc--;
                    }
                }
                strace_push(e->arena, &e->trace, ev);
                s_check_leaks(e);
                e->stop = true;
                break;
            }
            case IR_UNREACHABLE_OP:
                strace_push(e->arena, &e->trace, (SEvent){.kind = TV_EV_UNREACHABLE});
                e->stop = true;
                break;
            default:
                if (i->result_count) {
                    for (uint32_t r = 0; r < i->result_count; r++) {
                        e->vals[i->results[r]->id] = s_fresh_for_type(e, i->results[r]->ty, 0, false);
                    }
                }
                break;
            }
        }
        bb = next;
    }
    return true;
}

static bool sval_equiv(const SymDag *d, const SVal *a, const SVal *b, uint32_t nparams, TvResult *res) {
    if (a->kind != b->kind) return false;
    switch (a->kind) {
    case SV_NONE: return true;
    case SV_EXPR: return sym_expr_equiv(d, a->expr, b->expr, nparams, res);
    case SV_OBJ:  return a->obj_id == b->obj_id;
    case SV_ADDR: return addr_key_eq(&a->addr, &b->addr);
    case SV_PARTS:
        if (a->count != b->count) return false;
        for (uint32_t i = 0; i < a->count; i++) {
            if (!sval_equiv(d, &a->parts[i], &b->parts[i], nparams, res)) return false;
        }
        return true;
    case SV_ENUM:
        if (a->enum_case != b->enum_case || a->count != b->count) return false;
        for (uint32_t i = 0; i < a->count; i++) {
            if (!sval_equiv(d, &a->parts[i], &b->parts[i], nparams, res)) return false;
        }
        return true;
    default: return false;
    }
}

static bool compare_traces(const SymDag *d, const STrace *tb, const STrace *ta,
                           uint32_t nparams, TvResult *res) {
    uint32_t min_n = tb->count < ta->count ? tb->count : ta->count;
    for (uint32_t i = 0; i < min_n; i++) {
        const SEvent *eb = &tb->items[i], *ea = &ta->items[i];
        res->events_checked++;
        if (eb->kind != ea->kind) {
            snprintf(res->why, sizeof res->why,
                     "event[%u] kind mismatch: before=%s after=%s",
                     i, tv_ev_name(eb->kind), tv_ev_name(ea->kind));
            return false;
        }
        switch (eb->kind) {
        case TV_EV_CALL:
            if (strcmp(eb->label ? eb->label : "", ea->label ? ea->label : "") != 0) {
                snprintf(res->why, sizeof res->why,
                         "event[%u] call target mismatch: before=%s after=%s",
                         i, eb->label ? eb->label : "", ea->label ? ea->label : "");
                return false;
            }
            if (eb->arg_count != ea->arg_count) {
                snprintf(res->why, sizeof res->why, "event[%u] call arg count mismatch (%u vs %u)",
                         i, eb->arg_count, ea->arg_count);
                return false;
            }
            for (uint32_t k = 0; k < eb->arg_count; k++) {
                if (!sval_equiv(d, &eb->args[k], &ea->args[k], nparams, res)) {
                    snprintf(res->why, sizeof res->why, "event[%u] call %s arg[%u] differs",
                             i, eb->label ? eb->label : "", k);
                    return false;
                }
            }
            break;
        case TV_EV_WRITE:
            if (!addr_key_eq(&eb->addr, &ea->addr)) {
                snprintf(res->why, sizeof res->why, "event[%u] write address mismatch (order or slot)", i);
                return false;
            }
            if (!sval_equiv(d, &eb->args[0], &ea->args[0], nparams, res)) {
                snprintf(res->why, sizeof res->why, "event[%u] write value differs", i);
                return false;
            }
            break;
        case TV_EV_TRAP:
            if (strcmp(eb->label ? eb->label : "", ea->label ? ea->label : "") != 0) {
                snprintf(res->why, sizeof res->why, "event[%u] trap message mismatch", i);
                return false;
            }
            if (eb->arg_count != ea->arg_count ||
                (eb->arg_count && !sval_equiv(d, &eb->args[0], &ea->args[0], nparams, res))) {
                snprintf(res->why, sizeof res->why, "event[%u] trap condition differs", i);
                return false;
            }
            break;
        case TV_EV_TRAP_CHECK:
            if (eb->trap_op != ea->trap_op || !sval_equiv(d, &eb->args[0], &ea->args[0], nparams, res)) {
                snprintf(res->why, sizeof res->why, "event[%u] trap guard (div/rem) differs", i);
                return false;
            }
            break;
        case TV_EV_FREE:
        case TV_EV_LEAK:
        case TV_EV_DOUBLE_FREE:
        case TV_EV_USE_AFTER_FREE:
            if (eb->obj_id != ea->obj_id) {
                snprintf(res->why, sizeof res->why, "event[%u] %s object mismatch (%u vs %u)",
                         i, tv_ev_name(eb->kind), eb->obj_id, ea->obj_id);
                return false;
            }
            break;
        case TV_EV_RETURN:
        case TV_EV_THROW:
            if (eb->arg_count != ea->arg_count) {
                snprintf(res->why, sizeof res->why, "event[%u] %s arity mismatch",
                         i, tv_ev_name(eb->kind));
                return false;
            }
            for (uint32_t k = 0; k < eb->arg_count; k++) {
                if (!sval_equiv(d, &eb->args[k], &ea->args[k], nparams, res)) {
                    snprintf(res->why, sizeof res->why, "event[%u] %s value[%u] differs",
                             i, tv_ev_name(eb->kind), k);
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
        const char *extra = tb->count > ta->count ? tv_ev_name(tb->items[min_n].kind)
                                                  : tv_ev_name(ta->items[min_n].kind);
        snprintf(res->why, sizeof res->why,
                 "trace length mismatch (before=%u after=%u, first extra=%s)",
                 tb->count, ta->count, extra);
        return false;
    }
    return true;
}

TvResult tv_check_sym_with(World *w, const IrFunc *before, const IrFunc *after,
                           uint32_t max_paths, uint32_t max_unroll, uint32_t flags) {
    TvResult res = {.ok = true};
    res.insts_before = tv_count_insts(before);
    res.insts_after = tv_count_insts(after);
    res.insts_removed = res.insts_before > res.insts_after ? res.insts_before - res.insts_after : 0;

    Arena arena;
    arena_init(&arena, 64u * 1024u);
    SymDag dag;
    dag_init(&dag, &arena);

    if (max_paths == 0) max_paths = 1;
    if (max_unroll == 0) max_unroll = 4;

    /* Simple BFS queue of binary choice sequences */
    typedef struct QItem { uint8_t bits[32]; uint32_t len; } QItem;
    QItem *q = ONE_NEW_N(&arena, QItem, max_paths * 2 + 4);
    uint32_t qhead = 0, qtail = 0;
    q[qtail++] = (QItem){.len = 0};

    while (qhead < qtail && res.paths_checked < max_paths) {
        QItem cur = q[qhead++];
        res.paths_checked++;

        SEnv eb = {.w = w, .f = before, .arena = &arena, .dag = &dag, .flags = flags,
                   .max_unroll = max_unroll, .choices = cur.bits, .choice_len = cur.len};
        SEnv ea = {.w = w, .f = after, .arena = &arena, .dag = &dag, .flags = flags,
                   .max_unroll = max_unroll, .choices = cur.bits, .choice_len = cur.len};

        s_run_func(&eb);
        s_run_func(&ea);

        /* Verify branch conditions match symbolically on every taken decision point */
        uint32_t nb = eb.branch_expr_count < ea.branch_expr_count ? eb.branch_expr_count : ea.branch_expr_count;
        for (uint32_t i = 0; i < nb; i++) {
            if (eb.branch_exprs[i] && ea.branch_exprs[i]) {
                if (!sym_expr_equiv(&dag, eb.branch_exprs[i], ea.branch_exprs[i], eb.nparams, &res)) {
                    res.ok = false;
                    snprintf(res.why, sizeof res.why, "branch condition[%u] differs symbolically", i);
                    arena_free(&arena);
                    return res;
                }
            }
        }

        if (!compare_traces(&dag, &eb.trace, &ea.trace, eb.nparams, &res)) {
            res.ok = false;
            arena_free(&arena);
            return res;
        }

        /* Enqueue alternative choice at the deepest newly discovered branch point */
        if (eb.choice_pos > cur.len && cur.len < 32 && qtail + 2 < max_paths * 2 + 4) {
            QItem alt = cur;
            alt.bits[alt.len] = 1;
            alt.len++;
            q[qtail++] = alt;
            QItem same = cur;
            same.bits[same.len] = 0;
            same.len++;
            q[qtail++] = same;
        }
    }

    arena_free(&arena);
    return res;
}

TvResult tv_check_sym(World *w, const IrFunc *before, const IrFunc *after,
                      uint32_t max_paths, uint32_t max_unroll) {
    return tv_check_sym_with(w, before, after, max_paths, max_unroll, TV_F_NONE);
}
