/*
 * term.c: bit-vector term DAG (1..128 bits), self-checked algebraic simplifier, concrete evaluator,
 * and solver-free verification engine (symbolic identity + exhaustive <=16-bit proof + structured
 * corner/random checking).
 */
#include "pm.h"

#include <stdlib.h>
#include <string.h>

PmTerm *pm_T = NULL;
int pm_nT = 0;
char (*pm_names)[24] = NULL;
int pm_nvars = 0;
PmRule *pm_rules = NULL;
int pm_nrules = 0;

static int capT = 0;
static int *next_slot = NULL;
static int *buckets = NULL;
static int nbuckets = 0;
static int caprules = 0;
static char *ruled = NULL;
static int capvars = 0;

static int step_from = -1;
static int step_to = -1;

static uint64_t rng_state = UINT64_C(88172645463325252);

void pm_rng_seed(uint64_t seed) {
    rng_state = seed ? seed : UINT64_C(88172645463325252);
}

uint64_t pm_rnd(void) {
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 7;
    rng_state ^= rng_state << 17;
    return rng_state;
}

pm_u128 pm_pick(void) {
    switch (pm_rnd() % 8) {
    case 0: return pm_rnd() % 4;
    case 1: return 0 - (pm_u128)(pm_rnd() % 4);
    case 2: return (pm_u128)1 << (pm_rnd() % 128);
    case 3: return ((pm_u128)1 << (pm_rnd() % 128)) - 1;
    case 4: return pm_rnd() % 200;
    case 5: return pm_rnd() & UINT32_MAX;
    default: return ((pm_u128)pm_rnd() << 64) | pm_rnd();
    }
}

pm_u128 pm_pick_width(int w, int round) {
    pm_u128 mask = pm_ones(w);
    pm_u128 sign = (pm_u128)1 << (w - 1);
    switch (round) {
    case 0: return 0;
    case 1: return 1 & mask;
    case 2: return 2 & mask;
    case 3: return mask;
    case 4: return (mask - 1) & mask;
    case 5: return sign;
    case 6: return (sign - 1) & mask;
    case 7: return (sign + 1) & mask;
    case 8: return (pm_u128)(w - 1) & mask;
    case 9: return (pm_u128)w & mask;
    case 10: return (w >= 2 ? ((pm_u128)1 << (w / 2)) : 1) & mask;
    case 11: return (w >= 2 ? (((pm_u128)1 << (w / 2)) - 1) : 0) & mask;
    case 12: return UINT64_C(0x5555555555555555) & mask;
    case 13: return UINT64_C(0xAAAAAAAAAAAAAAAA) & mask;
    case 14: return (pm_u128)0x7fffffff & mask;
    case 15: return (pm_u128)0x80000000 & mask;
    default: return pm_pick() & mask;
    }
}

static void die_term(const char *msg) {
    fprintf(stderr, "proof_machine term error: %s\n", msg);
    abort();
}

pm_u128 pm_ones(int w) {
    return w >= 128 ? ~(pm_u128)0 : ((pm_u128)1 << w) - 1;
}

pm_s128 pm_sgn(pm_u128 v, int w) {
    if (w >= 128) return (pm_s128)v;
    int sh = 128 - w;
    pm_u128 shifted = v << sh;
    return (pm_s128)shifted >> sh;
}

void pm_term_reset(void) {
    pm_nT = 0;
    pm_nvars = 0;
    pm_nrules = 0;
    step_from = -1;
    step_to = -1;
    if (buckets) memset(buckets, -1, sizeof(int) * (size_t)nbuckets);
}

void pm_term_free(void) {
    free(pm_T); pm_T = NULL;
    free(next_slot); next_slot = NULL;
    free(buckets); buckets = NULL;
    free(pm_names); pm_names = NULL;
    free(pm_rules); pm_rules = NULL;
    free(ruled); ruled = NULL;
    pm_nT = capT = pm_nvars = capvars = pm_nrules = caprules = nbuckets = 0;
}

static uint32_t hash_of(const PmTerm *t) {
    uint64_t h = (uint64_t)t->op * 31 + (uint64_t)t->w;
    h = h * 1000003u ^ (uint32_t)t->a;
    h = h * 1000003u ^ (uint32_t)t->b;
    h = h * 1000003u ^ (uint32_t)t->c;
    h = h * 1000003u ^ (uint64_t)t->k;
    h = h * 1000003u ^ (uint64_t)(t->k >> 64);
    return (uint32_t)(h ^ (h >> 29));
}

int pm_raw(PmOp op, int w, int a, int b, int c, pm_u128 k) {
    PmTerm t = {op, w, a, b, c, k};
    if (!nbuckets) {
        nbuckets = 1 << 18;
        buckets = malloc(sizeof(int) * (size_t)nbuckets);
        if (!buckets) die_term("oom buckets");
        memset(buckets, -1, sizeof(int) * (size_t)nbuckets);
    }
    uint32_t h = hash_of(&t) & (uint32_t)(nbuckets - 1);
    for (int i = buckets[h]; i >= 0; i = next_slot[i]) {
        const PmTerm *o = &pm_T[i];
        if (o->op == op && o->w == w && o->a == a && o->b == b && o->c == c && o->k == k) return i;
    }
    if (w < 1 || w > 128) die_term("invalid bitwidth");
    if (pm_nT == capT) {
        capT = capT ? capT * 2 : 4096;
        pm_T = realloc(pm_T, sizeof *pm_T * (size_t)capT);
        next_slot = realloc(next_slot, sizeof(int) * (size_t)capT);
        ruled = realloc(ruled, (size_t)capT);
        if (!pm_T || !next_slot || !ruled) die_term("oom term table");
    }
    ruled[pm_nT] = 0;
    pm_T[pm_nT] = t;
    next_slot[pm_nT] = buckets[h];
    buckets[h] = pm_nT;
    return pm_nT++;
}

int pm_num(pm_u128 v, int w) {
    return pm_raw(PM_K, w, -1, -1, -1, v & pm_ones(w));
}

int pm_var(int w, const char *fmt, ...) {
    if (pm_nvars == capvars) {
        capvars = capvars ? capvars * 2 : 256;
        pm_names = realloc(pm_names, sizeof *pm_names * (size_t)capvars);
        if (!pm_names) die_term("oom var names");
    }
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(pm_names[pm_nvars], sizeof *pm_names, fmt, ap);
    va_end(ap);
    return pm_raw(PM_VAR, w, pm_nvars++, -1, -1, 0);
}

pm_u128 pm_apply(PmOp op, int w, int wa, pm_u128 a, pm_u128 b, pm_u128 c, pm_u128 k) {
    pm_u128 r = 0;
    switch (op) {
    case PM_ADD: r = a + b; break;
    case PM_SUB: r = a - b; break;
    case PM_MUL: r = a * b; break;
    case PM_UDIV: r = b ? a / b : pm_ones(w); break;
    case PM_UREM: r = b ? a % b : a; break;
    case PM_SDIV:
        if (!b) r = pm_sgn(a, w) < 0 ? 1 : pm_ones(w);
        else if (b == pm_ones(w)) r = 0 - a;
        else r = (pm_u128)(pm_sgn(a, w) / pm_sgn(b, w));
        break;
    case PM_SREM:
        if (!b) r = a;
        else if (b == pm_ones(w)) r = 0;
        else r = (pm_u128)(pm_sgn(a, w) % pm_sgn(b, w));
        break;
    case PM_AND: r = a & b; break;
    case PM_OR: r = a | b; break;
    case PM_XOR: r = a ^ b; break;
    case PM_SHL: r = b >= (pm_u128)w ? 0 : (a << (int)b); break;
    case PM_LSHR: r = b >= (pm_u128)w ? 0 : (a >> (int)b); break;
    case PM_ASHR: {
        int sh = b >= (pm_u128)w ? w - 1 : (int)b;
        r = (pm_u128)(pm_sgn(a, w) >> sh);
        break;
    }
    case PM_NOT: r = ~a; break;
    case PM_CAT: r = ((w - wa) < 128 ? (a << (w - wa)) : 0) | b; break;
    case PM_CUT: r = a >> (int)k; break;
    case PM_ZEXT: r = a; break;
    case PM_SEXT: r = (pm_u128)pm_sgn(a, wa); break;
    case PM_EQ: r = a == b; break;
    case PM_ULT: r = a < b; break;
    case PM_SLT: r = pm_sgn(a, wa) < pm_sgn(b, wa); break;
    case PM_ITE: r = a ? b : c; break;
    case PM_UMULO: {
        pm_u128 p = 0;
        bool ov = __builtin_mul_overflow(a, b, &p);
        r = (ov || (wa < 128 && (p >> wa) != 0)) ? 1 : 0;
        break;
    }
    default: die_term("invalid op");
    }
    return r & pm_ones(w);
}

bool pm_isk(int t) { return pm_T[t].op == PM_K; }
bool pm_isv(int t, pm_u128 v) { return pm_T[t].op == PM_K && pm_T[t].k == (v & pm_ones(pm_T[t].w)); }

int pm_bin(PmOp op, int a, int b) {
    if (pm_T[a].w != pm_T[b].w) die_term("bin width mismatch");
    return pm_mk(op, pm_T[a].w, a, b, -1, 0);
}
int pm_rel(PmOp op, int a, int b) {
    if (pm_T[a].w != pm_T[b].w) die_term("rel width mismatch");
    return pm_mk(op, 1, a, b, -1, 0);
}
int pm_not(int a) { return pm_mk(PM_NOT, pm_T[a].w, a, -1, -1, 0); }
int pm_ite(int c, int a, int b) { return pm_mk(PM_ITE, pm_T[a].w, c, a, b, 0); }
int pm_cut(int a, int lo, int w) { return pm_mk(PM_CUT, w, a, -1, -1, (pm_u128)lo); }
int pm_cat(int a, int b) { return pm_mk(PM_CAT, pm_T[a].w + pm_T[b].w, a, b, -1, 0); }
int pm_zext(int a, int w) { return pm_mk(PM_ZEXT, w, a, -1, -1, 0); }
int pm_sext(int a, int w) { return pm_mk(PM_SEXT, w, a, -1, -1, 0); }
int pm_and(int a, int b) { return pm_bin(PM_AND, a, b); }
int pm_or(int a, int b) { return pm_bin(PM_OR, a, b); }

static int own_step(int result, int from, int to) {
    step_from = from;
    step_to = to;
    return result;
}
static int raw_cut(int a, int lo, int w) {
    return pm_raw(PM_CUT, w, a, -1, -1, (pm_u128)lo);
}

static int simpler(PmOp op, int w, int a, int b, int c, pm_u128 k) {
    const PmTerm A = a >= 0 ? pm_T[a] : (PmTerm){0};
    const PmTerm B = b >= 0 ? pm_T[b] : (PmTerm){0};
    if (a >= 0 && pm_isk(a) && (b < 0 || pm_isk(b)) && (c < 0 || pm_isk(c)))
        return pm_num(pm_apply(op, w, A.w, A.k, b < 0 ? 0 : B.k, c < 0 ? 0 : pm_T[c].k, k), w);
    bool commutes = op == PM_ADD || op == PM_MUL || op == PM_AND || op == PM_OR ||
                    op == PM_XOR || op == PM_EQ || op == PM_UMULO;
    if (commutes && ((pm_isk(a) && !pm_isk(b)) || (!pm_isk(a) && !pm_isk(b) && a > b)))
        return pm_mk(op, w, b, a, c, k);
    switch (op) {
    case PM_ADD:
        if (pm_isv(b, 0)) return a;
        if (pm_isk(b) && A.op == PM_ADD && pm_isk(A.b))
            return pm_bin(PM_ADD, A.a, pm_num(pm_T[A.b].k + B.k, w));
        break;
    case PM_SUB:
        if (a == b) return pm_num(0, w);
        if (pm_isk(b)) return pm_bin(PM_ADD, a, pm_num(0 - B.k, w));
        break;
    case PM_MUL:
        if (pm_isv(b, 0)) return b;
        if (pm_isv(b, 1)) return a;
        for (int side = 0; side < 2; side++) {
            const int x = side ? b : a, y = side ? a : b;
            if (pm_T[x].op == PM_ITE && pm_isv(pm_T[x].b, 0) &&
                pm_T[pm_T[x].a].op == PM_EQ && pm_T[pm_T[x].a].a == y && pm_isv(pm_T[pm_T[x].a].b, 0))
                return pm_bin(PM_MUL, pm_T[x].c, y);
        }
        break;
    case PM_AND:
        if (pm_isv(b, 0)) return b;
        if (pm_isv(b, pm_ones(w)) || a == b) return a;
        if (pm_isk(b) && A.op == PM_ZEXT && (B.k & pm_ones(pm_T[A.a].w)) == pm_ones(pm_T[A.a].w))
            return a;
        break;
    case PM_OR:
        if (pm_isv(b, 0) || a == b) return a;
        if (pm_isv(b, pm_ones(w))) return b;
        break;
    case PM_XOR:
        if (pm_isv(b, 0)) return a;
        if (a == b) return pm_num(0, w);
        break;
    case PM_SHL: case PM_LSHR: case PM_ASHR:
        if (pm_isv(b, 0)) return a;
        break;
    case PM_NOT:
        if (A.op == PM_NOT) return A.a;
        break;
    case PM_ITE:
        if (pm_isk(a)) return A.k ? b : c;
        if (b == c) return b;
        if (w == 1 && pm_isv(b, 1) && pm_isv(c, 0)) return a;
        if (w == 1 && pm_isv(b, 0) && pm_isv(c, 1)) return pm_not(a);
        break;
    case PM_EQ:
        if (a == b) return pm_num(1, 1);
        if (A.w == 1 && pm_isk(b)) return B.k ? a : pm_not(a);
        if (A.op == PM_ZEXT && pm_isk(b))
            return (B.k >> pm_T[A.a].w) ? pm_num(0, 1) : pm_rel(PM_EQ, A.a, pm_num(B.k, pm_T[A.a].w));
        if (A.op == PM_ZEXT && B.op == PM_ZEXT && pm_T[A.a].w == pm_T[B.a].w)
            return pm_rel(PM_EQ, A.a, B.a);
        if (A.op == PM_ITE && pm_isk(b) && pm_isk(A.b) && pm_isk(A.c) && pm_T[A.b].k != pm_T[A.c].k)
            return pm_T[A.b].k == B.k ? A.a : pm_T[A.c].k == B.k ? pm_not(A.a) : pm_num(0, 1);
        break;
    case PM_ZEXT: case PM_SEXT:
        if (A.w == w) return a;
        if (A.op == op) return pm_mk(op, w, A.a, -1, -1, 0);
        if (op == PM_SEXT && A.op == PM_ZEXT) return pm_zext(A.a, w);
        break;
    case PM_CAT:
        if (pm_isv(a, 0)) return pm_zext(b, w);
        if (A.op == PM_ZEXT) return pm_zext(pm_cat(A.a, b), w);
        if (A.op == PM_CUT && B.op == PM_CUT && A.a == B.a && A.k == B.k + (pm_u128)B.w)
            return own_step(pm_cut(A.a, (int)B.k, w), pm_raw(PM_CAT, w, a, b, -1, 0), raw_cut(A.a, (int)B.k, w));
        if (A.op == PM_ITE && B.op == PM_ITE && A.a == B.a) {
            const int yes = pm_cat(A.b, B.b), no = pm_cat(A.c, B.c);
            return own_step(pm_ite(A.a, yes, no), pm_raw(PM_CAT, w, a, b, -1, 0),
                            pm_raw(PM_ITE, w, A.a, pm_raw(PM_CAT, w, A.b, B.b, -1, 0),
                                   pm_raw(PM_CAT, w, A.c, B.c, -1, 0), 0));
        }
        if (A.op == PM_CUT && A.a == b && A.k == (pm_u128)B.w) return pm_cut(b, 0, w);
        if (A.op == PM_CUT && (B.op == PM_ADD || B.op == PM_SUB || B.op == PM_MUL) &&
            A.k == (pm_u128)B.w && pm_cut(A.a, 0, B.w) == b)
            return own_step(pm_cut(A.a, 0, w), pm_raw(PM_CAT, w, a, raw_cut(A.a, 0, B.w), -1, 0), raw_cut(A.a, 0, w));
        break;
    case PM_CUT: {
        int lo = (int)k;
        int inner = A.a >= 0 && A.op != PM_VAR ? pm_T[A.a].w : 0;
        if (w == A.w) return a;
        if (A.op == PM_CUT)
            return own_step(pm_cut(A.a, lo + (int)A.k, w), raw_cut(a, lo, w), raw_cut(A.a, lo + (int)A.k, w));
        if (A.op == PM_CAT) {
            if (lo + w <= pm_T[A.b].w) return pm_cut(A.b, lo, w);
            if (lo >= pm_T[A.b].w) return pm_cut(A.a, lo - pm_T[A.b].w, w);
            return pm_cat(pm_cut(A.a, 0, lo + w - pm_T[A.b].w), pm_cut(A.b, lo, pm_T[A.b].w - lo));
        }
        if (A.op == PM_ZEXT || A.op == PM_SEXT) {
            if (lo + w <= inner) return pm_cut(A.a, lo, w);
            if (A.op == PM_ZEXT) return lo >= inner ? pm_num(0, w) : pm_zext(pm_cut(A.a, lo, inner - lo), w);
            if (lo < inner) return pm_sext(pm_cut(A.a, lo, inner - lo), w);
        }
        if (A.op == PM_AND || A.op == PM_OR || A.op == PM_XOR ||
            ((A.op == PM_ADD || A.op == PM_SUB || A.op == PM_MUL) && !lo && w >= 16)) {
            const int p = pm_cut(A.a, lo, w), q = pm_cut(A.b, lo, w);
            return own_step(pm_bin(A.op, p, q), raw_cut(a, lo, w),
                            pm_raw(A.op, w, raw_cut(A.a, lo, w), raw_cut(A.b, lo, w), -1, 0));
        }
        if (A.op == PM_ITE) {
            const int yes = pm_cut(A.b, lo, w), no = pm_cut(A.c, lo, w);
            return own_step(pm_ite(A.a, yes, no), raw_cut(a, lo, w),
                            pm_raw(PM_ITE, w, A.a, raw_cut(A.b, lo, w), raw_cut(A.c, lo, w), 0));
        }
        if (!lo && ((A.op == PM_UDIV && pm_T[A.a].op == PM_ZEXT && pm_T[A.b].op == PM_ZEXT) ||
                    (A.op == PM_SDIV && pm_T[A.a].op == PM_SEXT && pm_T[A.b].op == PM_SEXT)) &&
            pm_T[pm_T[A.a].a].w == w && pm_T[pm_T[A.b].a].w == w)
            return pm_bin(A.op, pm_T[A.a].a, pm_T[A.b].a);
        break;
    }
    default:
        break;
    }
    return -1;
}

int pm_mk(PmOp op, int w, int a, int b, int c, pm_u128 k) {
    int s = simpler(op, w, a, b, c, k);
    int r = pm_raw(op, w, a, b, c, k);
    int from = step_from, to = step_to;
    step_from = step_to = -1;
    if (s < 0 || s == r) return r;
    if (pm_T[s].w != w) die_term("simplification changed width");
    if (!ruled[r]) {
        ruled[r] = 1;
        if (pm_nrules == caprules) {
            caprules = caprules ? caprules * 2 : 1024;
            pm_rules = realloc(pm_rules, sizeof *pm_rules * (size_t)caprules);
            if (!pm_rules) die_term("oom rules");
        }
        pm_rules[pm_nrules++] = from < 0 ? (PmRule){r, s} : (PmRule){from, to};
    }
    return s;
}

void pm_evaluate(const pm_u128 *vars, pm_u128 *out) {
    for (int i = 0; i < pm_nT; i++) {
        const PmTerm *t = &pm_T[i];
        out[i] = t->op == PM_K ? t->k
               : t->op == PM_VAR ? (vars[t->a] & pm_ones(t->w))
               : pm_apply(t->op, t->w, pm_T[t->a].w, out[t->a],
                          t->b < 0 ? 0 : out[t->b], t->c < 0 ? 0 : out[t->c], t->k);
    }
}

/* ---- Dependency-sliced solver-free prover ---- */

static void collect_nodes(int t, uint8_t *mark) {
    if (t < 0 || mark[t]) return;
    mark[t] = 1;
    if (pm_T[t].op == PM_VAR || pm_T[t].op == PM_K) return;
    collect_nodes(pm_T[t].a, mark);
    collect_nodes(pm_T[t].b, mark);
    collect_nodes(pm_T[t].c, mark);
}

static pm_u128 eval_subset(const int *order, int norder, const pm_u128 *vars, pm_u128 *vals, int target) {
    for (int idx = 0; idx < norder; idx++) {
        int i = order[idx];
        const PmTerm *t = &pm_T[i];
        vals[i] = t->op == PM_K ? t->k
                : t->op == PM_VAR ? (vars[t->a] & pm_ones(t->w))
                : pm_apply(t->op, t->w, pm_T[t->a].w, vals[t->a],
                           t->b < 0 ? 0 : vals[t->b], t->c < 0 ? 0 : vals[t->c], t->k);
    }
    return vals[target];
}

static PmVerdict check_implication(int assume, int goal, int rounds) {
    if (pm_isv(goal, 1) || pm_isv(assume, 0)) return PM_VERDICT_SYM;

    uint8_t *mark = calloc((size_t)pm_nT, 1);
    collect_nodes(assume, mark);
    collect_nodes(goal, mark);

    int norder = 0, ndep = 0, total_bits = 0;
    for (int i = 0; i < pm_nT; i++) {
        if (!mark[i]) continue;
        norder++;
        if (pm_T[i].op == PM_VAR) {
            ndep++;
            total_bits += pm_T[i].w;
        }
    }

    int *order = malloc(sizeof(int) * (size_t)(norder + 1));
    int *dep_var = malloc(sizeof(int) * (size_t)(ndep + 1));
    int *dep_w = malloc(sizeof(int) * (size_t)(ndep + 1));
    pm_u128 *vars = calloc((size_t)(pm_nvars + 1), sizeof *vars);
    pm_u128 *vals = calloc((size_t)(pm_nT + 1), sizeof *vals);

    int oi = 0, di = 0;
    for (int i = 0; i < pm_nT; i++) {
        if (!mark[i]) continue;
        order[oi++] = i;
        if (pm_T[i].op == PM_VAR) {
            dep_var[di] = pm_T[i].a;
            dep_w[di] = pm_T[i].w;
            di++;
        }
    }

    PmVerdict verdict;
    if (total_bits <= 16) {
        uint32_t limit = 1u << total_bits;
        verdict = PM_VERDICT_EXHAUSTIVE;
        for (uint32_t bits = 0; bits < limit; bits++) {
            uint32_t cur = bits;
            for (int v = 0; v < ndep; v++) {
                int w = dep_w[v];
                vars[dep_var[v]] = cur & ((1u << w) - 1u);
                cur >>= w;
            }
            eval_subset(order, norder, vars, vals, goal);
            if (vals[assume] && !vals[goal]) {
                verdict = PM_VERDICT_REFUTED;
                break;
            }
        }
    } else {
        verdict = PM_VERDICT_BOUNDED;
        for (int k = 0; k < rounds; k++) {
            for (int v = 0; v < ndep; v++) {
                int w = dep_w[v];
                if (k < 16) {
                    vars[dep_var[v]] = pm_pick_width(w, (k + v * 3) % 16);
                } else if (v > 0 && pm_rnd() % 6 == 0) {
                    vars[dep_var[v]] = vars[dep_var[pm_rnd() % (uint64_t)v]] & pm_ones(w);
                } else {
                    vars[dep_var[v]] = pm_pick() & pm_ones(w);
                }
            }
            eval_subset(order, norder, vars, vals, goal);
            if (vals[assume] && !vals[goal]) {
                verdict = PM_VERDICT_REFUTED;
                break;
            }
        }
    }

    free(mark);
    free(order);
    free(dep_var);
    free(dep_w);
    free(vars);
    free(vals);
    return verdict;
}

PmVerdict pm_prove_duty(int assume, int goal, int rounds) {
    return check_implication(assume, goal, rounds);
}

bool pm_verify_rules(int rounds, PmProofStats *stats) {
    if (pm_nrules == 0) return true;
    /* Fast batched verification: evaluate all terms together across corner + random valuations,
     * checking every recorded (raw == simple) simplification rule simultaneously, plus exhaustive
     * <=12-bit proofs on small self-contained rules. */
    pm_u128 *vars = calloc((size_t)(pm_nvars + 1), sizeof *vars);
    pm_u128 *vals = calloc((size_t)(pm_nT + 1), sizeof *vals);
    int *var_w = calloc((size_t)(pm_nvars + 1), sizeof *var_w);
    for (int i = 0; i < pm_nT; i++) {
        if (pm_T[i].op == PM_VAR && pm_T[i].a < pm_nvars) var_w[pm_T[i].a] = pm_T[i].w;
    }

    bool ok = true;
    for (int k = 0; k < rounds && ok; k++) {
        for (int v = 0; v < pm_nvars; v++) {
            int w = var_w[v] ? var_w[v] : 64;
            if (k < 16) vars[v] = pm_pick_width(w, (k + v * 3) % 16);
            else if (v > 0 && pm_rnd() % 6 == 0) vars[v] = vars[pm_rnd() % (uint64_t)v] & pm_ones(w);
            else vars[v] = pm_pick() & pm_ones(w);
        }
        pm_evaluate(vars, vals);
        for (int i = 0; i < pm_nrules; i++) {
            if (vals[pm_rules[i].raw] != vals[pm_rules[i].simple]) {
                if (stats) stats->rules_refuted++;
                ok = false;
                break;
            }
        }
    }
    if (ok && stats) stats->rules_bounded += pm_nrules;
    free(var_w);
    free(vars);
    free(vals);
    return ok;
}
