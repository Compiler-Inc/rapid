/*
 * check.c: symbolic block-cut IR-vs-ARM64 verifier, concrete end-to-end differential executor,
 * and single-bit machine-code mutation soundness checker.
 *
 * Ported to pure C23 from cloud/proof/machine-check/mcheck.c with zero external solver dependency.
 */
#include "pm.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

/* ---- Proof duties ---- */

typedef struct {
    int assume;
    int goal;
    char what[200];
} Duty;

static const PmFunc *F = NULL;
static Duty *duties = NULL;
static int nduties = 0;
static int capduties = 0;
static char trouble[512];

static bool fail_msg(const char *fmt, ...) {
    if (!trouble[0]) {
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(trouble, sizeof trouble, fmt, ap);
        va_end(ap);
    }
    return false;
}

static void add_duty(int assume, int goal, const char *fmt, ...) {
    if (nduties == capduties) {
        capduties = capduties ? capduties * 2 : 256;
        duties = realloc(duties, sizeof *duties * (size_t)capduties);
    }
    Duty *d = &duties[nduties++];
    d->assume = assume;
    d->goal = goal;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(d->what, sizeof d->what, fmt, ap);
    va_end(ap);
}

static int box_bits(int bits) {
    int n = 8;
    while (n < bits) n *= 2;
    return n;
}

static int place_of(const PmValue *v, int elem) {
    int at = 0;
    for (int i = 0; ; i++) {
        int n = box_bits(v->bits[i]) / 8;
        at = (at + n - 1) / n * n;
        if (i == elem) return at;
        at += n;
    }
}

/* ---- IR symbolic semantics ---- */

typedef struct { int e[PM_MAXE]; } Bits;
typedef struct {
    int cond, kind, target, events; /* kind: 0 goto, 1 return, 2 trap */
    Bits args[PM_MAXARG];
    int count;
} Outcome;
typedef struct {
    char func[256];
    int cond, nargs;
    PmValue type[PM_MAXARG];
    Bits arg[PM_MAXARG];
    PmValue res[PM_MAXARG];
    Bits out[PM_MAXARG];
    int nres;
} Event;

static Bits env[PM_MAXV];
static Outcome outs[1024];
static int nouts = 0;
static Event events[256];
static int nevents = 0;
static int defined = -1;

static bool starts_with(const char *s, const char *with, const char **rest) {
    size_t n = strlen(with);
    if (strncmp(s, with, n) != 0) return false;
    *rest = s + n;
    return true;
}

static void assume_unless(int trapped, int ok) {
    defined = pm_and(defined, pm_or(trapped, ok));
}

static int divided(PmOp op, int a, int b) {
    if (op != PM_UREM && op != PM_SREM) return pm_bin(op, a, b);
    return pm_bin(PM_SUB, a, pm_bin(PM_MUL, pm_bin(op == PM_UREM ? PM_UDIV : PM_SDIV, a, b), b));
}

static bool eval_builtin(const PmInst *i, int alive) {
    const char *n = i->text, *r = NULL;
    const PmValue *R = &F->v[i->res[0]];
    const PmValue *A = i->nops ? &F->v[i->ops[0]] : NULL;
    int a = i->nops ? env[i->ops[0]].e[0] : -1;
    int b = i->nops > 1 ? env[i->ops[1]].e[0] : -1;
    Bits *o = &env[i->res[0]];
    int trapped = pm_not(alive);
    int w = R->bits[0];
    if (A && A->elems != 1) return false;

    static const struct { const char *name; PmOp op; int bad; } two[] = {
        {"add_Int", PM_ADD, 0}, {"sub_Int", PM_SUB, 0}, {"mul_Int", PM_MUL, 0},
        {"udiv_Int", PM_UDIV, 1}, {"sdiv_Int", PM_SDIV, 2}, {"urem_Int", PM_UREM, 1},
        {"srem_Int", PM_SREM, 2}, {"and_Int", PM_AND, 0}, {"or_Int", PM_OR, 0},
        {"xor_Int", PM_XOR, 0}, {"shl_Int", PM_SHL, 3}, {"lshr_Int", PM_LSHR, 3},
        {"ashr_Int", PM_ASHR, 3}, {"stringObjectOr_Int", PM_OR, 0},
    };
    for (size_t k = 0; k < sizeof two / sizeof *two; k++) {
        if (!starts_with(n, two[k].name, &r)) continue;
        if (two[k].bad == 1 || two[k].bad == 2)
            assume_unless(trapped, pm_not(pm_rel(PM_EQ, b, pm_num(0, w))));
        if (two[k].bad == 2)
            assume_unless(trapped, pm_not(pm_and(pm_rel(PM_EQ, a, pm_num((pm_u128)1 << (w - 1), w)),
                                                 pm_rel(PM_EQ, b, pm_num(pm_ones(w), w)))));
        if (two[k].bad == 3)
            assume_unless(trapped, (w < 128 && ((pm_u128)w >> w)) ? pm_num(1, 1) : pm_rel(PM_ULT, b, pm_num((pm_u128)w, w)));
        o->e[0] = divided(two[k].op, a, b);
        return true;
    }

    static const struct { const char *name; PmOp op; bool sign; } over[] = {
        {"sadd_with_overflow_", PM_ADD, true}, {"uadd_with_overflow_", PM_ADD, false},
        {"ssub_with_overflow_", PM_SUB, true}, {"usub_with_overflow_", PM_SUB, false},
        {"smul_with_overflow_", PM_MUL, true}, {"umul_with_overflow_", PM_MUL, false},
    };
    for (size_t k = 0; k < sizeof over / sizeof *over; k++) {
        if (!starts_with(n, over[k].name, &r)) continue;
        bool sg = over[k].sign, mul = over[k].op == PM_MUL;
        if (R->elems != 2 || R->bits[1] != 1) return false;
        o->e[0] = pm_bin(over[k].op, a, b);
        if (mul && w > 64) {
            if (sg) return false;
            o->e[1] = pm_mk(PM_UMULO, 1, a, b, -1, 0);
            return true;
        }
        if (w > 127) {
            int sa = pm_cut(a, w - 1, 1), sb = pm_cut(b, w - 1, 1), sr = pm_cut(o->e[0], w - 1, 1);
            if (sg) o->e[1] = pm_and(over[k].op == PM_ADD ? pm_rel(PM_EQ, sa, sb) : pm_not(pm_rel(PM_EQ, sa, sb)),
                                     pm_not(pm_rel(PM_EQ, sa, sr)));
            else o->e[1] = over[k].op == PM_ADD ? pm_rel(PM_ULT, o->e[0], a) : pm_rel(PM_ULT, a, b);
            return true;
        }
        int ww = mul ? 2 * w : w + 1;
        int exact = pm_bin(over[k].op, sg ? pm_sext(a, ww) : pm_zext(a, ww), sg ? pm_sext(b, ww) : pm_zext(b, ww));
        o->e[1] = pm_not(pm_rel(PM_EQ, exact, sg ? pm_sext(o->e[0], ww) : pm_zext(o->e[0], ww)));
        return true;
    }

    if (starts_with(n, "cmp_", &r)) {
        const char *x = NULL;
        if (w != 1) return false;
        if (starts_with(r, "eq_", &x)) o->e[0] = pm_rel(PM_EQ, a, b);
        else if (starts_with(r, "ne_", &x)) o->e[0] = pm_not(pm_rel(PM_EQ, a, b));
        else {
            PmOp op = r[0] == 's' ? PM_SLT : r[0] == 'u' ? PM_ULT : PM_K;
            if (op == PM_K) return false;
            if (starts_with(r + 1, "lt_", &x)) o->e[0] = pm_rel(op, a, b);
            else if (starts_with(r + 1, "gt_", &x)) o->e[0] = pm_rel(op, b, a);
            else if (starts_with(r + 1, "le_", &x)) o->e[0] = pm_not(pm_rel(op, b, a));
            else if (starts_with(r + 1, "ge_", &x)) o->e[0] = pm_not(pm_rel(op, a, b));
            else return false;
        }
        return true;
    }

    if (starts_with(n, "trunc_", &r) || starts_with(n, "truncOrBitCast_", &r)) { o->e[0] = pm_cut(a, 0, w); return true; }
    if (starts_with(n, "zext_", &r) || starts_with(n, "zextOrBitCast_", &r)) { o->e[0] = pm_zext(a, w); return true; }
    if (starts_with(n, "sext_", &r) || starts_with(n, "sextOrBitCast_", &r)) { o->e[0] = pm_sext(a, w); return true; }
    if (starts_with(n, "bitcast_", &r) || starts_with(n, "ptrtoint_", &r) || starts_with(n, "inttoptr_", &r) ||
        starts_with(n, "int_expect_", &r) || starts_with(n, "assumeNonNegative_", &r)) {
        if (pm_T[a].w != w) return false;
        o->e[0] = a;
        return true;
    }
    if (starts_with(n, "s_to_s_checked_trunc_", &r) || starts_with(n, "s_to_u_checked_trunc_", &r)) {
        bool sg = n[5] == 's';
        if (R->elems != 2 || pm_T[a].w < w) return false;
        o->e[0] = pm_cut(a, 0, w);
        o->e[1] = pm_not(sg || pm_T[a].w > w
                         ? pm_rel(PM_EQ, a, sg ? pm_sext(o->e[0], pm_T[a].w) : pm_zext(o->e[0], pm_T[a].w))
                         : pm_not(pm_cut(a, w - 1, 1)));
        return true;
    }
    if (starts_with(n, "int_ctlz_", &r) || starts_with(n, "int_cttz_", &r)) {
        bool lead = n[6] == 'l';
        int x = pm_num((pm_u128)w, w);
        for (int k = 0; k < w; k++) {
            x = lead ? pm_ite(pm_cut(a, k, 1), pm_num((pm_u128)(w - 1 - k), w), x)
                     : pm_ite(pm_cut(a, w - 1 - k, 1), pm_num((pm_u128)(w - 1 - k), w), x);
        }
        o->e[0] = x;
        assume_unless(trapped, pm_or(pm_not(b), pm_not(pm_rel(PM_EQ, a, pm_num(0, w)))));
        return true;
    }
    if (starts_with(n, "int_ctpop_", &r)) {
        int x = pm_num(0, w);
        for (int k = 0; k < w; k++) x = pm_bin(PM_ADD, x, pm_zext(pm_cut(a, k, 1), w));
        o->e[0] = x;
        return true;
    }
    if (starts_with(n, "int_bswap_", &r)) {
        int x = -1;
        for (int k = 0; k < w; k += 8) x = x < 0 ? pm_cut(a, k, 8) : pm_cat(x, pm_cut(a, k, 8));
        o->e[0] = x;
        return true;
    }
    return false;
}

static pm_u128 parse_decimal(const char *s) {
    bool neg = *s == '-';
    pm_u128 v = 0;
    if (neg) s++;
    for (; isdigit((unsigned char)*s); s++) v = v * 10 + (pm_u128)(*s - '0');
    return neg ? 0 - v : v;
}

static Outcome *add_outcome(int cond, int kind) {
    Outcome *o = &outs[nouts++];
    memset(o, 0, sizeof *o);
    o->cond = cond;
    o->kind = kind;
    o->events = nevents;
    return o;
}

static bool usable(int id) {
    return !F->v[id].opaque && !F->v[id].addr && env[id].e[0] >= 0;
}

typedef struct { int bits, k, r, x, t; } CallVarEntry;
static CallVarEntry *cv_seen = NULL;
static int cv_n = 0, cv_cap = 0;

static int call_var(int k, int r, int x, int bits) {
    if (k < 0) { cv_n = 0; return -1; }
    for (int i = 0; i < cv_n; i++) {
        if (cv_seen[i].k == k && cv_seen[i].r == r && cv_seen[i].x == x && cv_seen[i].bits == bits)
            return cv_seen[i].t;
    }
    if (cv_n == cv_cap) {
        cv_cap = cv_cap ? cv_cap * 2 : 64;
        cv_seen = realloc(cv_seen, sizeof *cv_seen * (size_t)cv_cap);
    }
    cv_seen[cv_n] = (CallVarEntry){bits, k, r, x, pm_var(bits, "call%d.%d.%d", k, r, x)};
    return cv_seen[cv_n++].t;
}

static bool run_block_ir(const PmBlock *b) {
    int alive = pm_num(1, 1);
    nouts = 0;
    nevents = 0;
    defined = pm_num(1, 1);
    for (int k = b->first; k < b->first + b->count; k++) {
        const PmInst *i = &F->in[k];
        const char *op = i->op;
        for (int o = 0; o < i->nops; o++) {
            if (!usable(i->ops[o]) && !(!strcmp(op, "apply") && !o))
                return fail_msg("block %d: %s of unmodelled value", b->id, op);
        }
        for (int o = 0; o < i->nres; o++) {
            if ((F->v[i->res[o]].opaque || F->v[i->res[o]].addr) && strcmp(op, "function_ref"))
                return fail_msg("block %d: %s produces unmodelled type", b->id, op);
        }
        if (!strcmp(op, "builtin")) {
            if (!eval_builtin(i, alive)) return fail_msg("block %d: unmodelled builtin %s", b->id, i->text);
        } else if (!strcmp(op, "integer_literal")) {
            env[i->res[0]].e[0] = pm_num(parse_decimal(i->text), F->v[i->res[0]].bits[0]);
        } else if (!strcmp(op, "tuple_extract")) {
            env[i->res[0]].e[0] = env[i->ops[0]].e[i->index];
        } else if (!strcmp(op, "destructure_tuple")) {
            for (int r = 0; r < i->nres; r++) env[i->res[r]].e[0] = env[i->ops[0]].e[r];
        } else if (!strcmp(op, "tuple")) {
            for (int r = 0; r < i->nops; r++) env[i->res[0]].e[r] = env[i->ops[r]].e[0];
        } else if (!strcmp(op, "function_ref")) {
            env[i->res[0]].e[0] = -1;
        } else if (!strcmp(op, "cond_fail")) {
            int c = env[i->ops[0]].e[0];
            add_outcome(pm_and(alive, c), 2);
            alive = pm_and(alive, pm_not(c));
        } else if (!strcmp(op, "apply")) {
            const char *callee = NULL;
            for (int d = 0; d < F->ni; d++) {
                if (F->in[d].nres && F->in[d].res[0] == i->ops[0] && !strcmp(F->in[d].op, "function_ref"))
                    callee = F->in[d].func;
            }
            if (!callee) return fail_msg("block %d: indirect call not modelled", b->id);
            if (nevents == 256) return fail_msg("too many calls");
            Event *e = &events[nevents++];
            memset(e, 0, sizeof *e);
            snprintf(e->func, sizeof e->func, "_%s", callee);
            e->cond = alive;
            for (int a = 1; a < i->nops; a++) {
                e->type[e->nargs] = F->v[i->ops[a]];
                e->arg[e->nargs++] = env[i->ops[a]];
            }
            e->nres = i->nres;
            for (int r = 0; r < i->nres; r++) {
                e->res[r] = F->v[i->res[r]];
                for (int x = 0; x < e->res[r].elems; x++)
                    e->out[r].e[x] = env[i->res[r]].e[x] = call_var(nevents - 1, r, x, e->res[r].bits[x]);
            }
        } else if (!strcmp(op, "return")) {
            Outcome *o = add_outcome(alive, 1);
            for (int r = 0; r < i->nops; r++) o->args[o->count++] = env[i->ops[r]];
        } else if (!strcmp(op, "unreachable")) {
            defined = pm_and(defined, pm_not(alive));
        } else if (!strcmp(op, "br") || !strcmp(op, "cond_br") || !strcmp(op, "switch_value")) {
            int none = pm_num(1, 1), v = i->nops ? env[i->ops[0]].e[0] : -1;
            for (int s = 0; s < i->nsucc; s++) {
                if (i->succ[s].kind == 1)
                    none = pm_and(none, pm_not(pm_rel(PM_EQ, v, pm_num(i->succ[s].number, pm_T[v].w))));
            }
            for (int s = 0; s < i->nsucc; s++) {
                const PmSucc *to = &i->succ[s];
                int c = op[0] == 'b' ? pm_num(1, 1)
                      : op[0] == 'c' ? (s ? pm_not(v) : v)
                      : to->kind == 1 ? pm_rel(PM_EQ, v, pm_num(to->number, pm_T[v].w)) : none;
                Outcome *o = add_outcome(pm_and(alive, c), 0);
                o->target = to->block;
                for (int a = 0; a < to->count; a++) {
                    if (!usable(to->args[a])) return fail_msg("block %d: edge arg unmodelled", b->id);
                    o->args[o->count++] = env[to->args[a]];
                }
            }
        } else {
            return fail_msg("block %d: unmodelled IR op %s", b->id, op);
        }
    }
    return true;
}

/* ---- Liveness and frame invariants ---- */

static bool live[PM_MAXB][PM_MAXV];

static int block_index(const PmFunc *fn, int id) {
    for (int b = 0; b < fn->nb; b++) if (fn->b[b].id == id) return b;
    return -1;
}

static bool compute_liveness(void) {
    memset(live, 0, sizeof live);
    for (bool again = true; again;) {
        again = false;
        for (int b = F->nb - 1; b >= 0; b--) {
            static bool need[PM_MAXV];
            memset(need, 0, sizeof need);
            for (int k = F->b[b].first + F->b[b].count - 1; k >= F->b[b].first; k--) {
                const PmInst *i = &F->in[k];
                for (int s = 0; s < i->nsucc; s++) {
                    int t = block_index(F, i->succ[s].block);
                    if (t < 0) return fail_msg("invalid successor block %d", i->succ[s].block);
                    for (int v = 0; v < F->nv; v++) need[v] |= live[t][v];
                }
                for (int r = 0; r < i->nres; r++) need[i->res[r]] = false;
                for (int o = 0; o < i->nops; o++) need[i->ops[o]] = true;
                for (int s = 0; s < i->nsucc; s++)
                    for (int a = 0; a < i->succ[s].count; a++) need[i->succ[s].args[a]] = true;
            }
            for (int p = 0; p < F->b[b].nparams; p++) need[F->b[b].params[p]] = false;
            for (int v = 0; v < F->nv; v++) {
                if (need[v] && !live[b][v]) { live[b][v] = true; again = true; }
            }
        }
    }
    return true;
}

static struct {
    bool known;
    bool frameless;
    int sp, x29, nslots;
    struct { int at, reg; } slot[16];
    bool keeps[31];
} frame_inv;

static int entry_x[31], entry_d[32];

static void init_entry_state(PmArmState *s) {
    memset(s, -1, sizeof *s);
    s->sp = pm_E;
    s->low = 0;
    for (int r = 19; r < 31; r++) s->x[r] = entry_x[r];
    for (int r = 8; r < 16; r++) s->d[r] = entry_d[r];
}

static void init_cut_state(PmArmState *s) {
    init_entry_state(s);
    s->sp = pm_bin(PM_ADD, pm_E, pm_num((pm_u128)(pm_s128)frame_inv.sp, 64));
    s->low = frame_inv.sp;
    s->x[30] = frame_inv.frameless ? entry_x[30] : -1;
    for (int r = 19; r < 29; r++) if (!frame_inv.keeps[r]) s->x[r] = pm_var(64, "any x%d", r);
    s->x[29] = frame_inv.frameless ? entry_x[29] : pm_bin(PM_ADD, pm_E, pm_num((pm_u128)(pm_s128)frame_inv.x29, 64));
    for (int k = 0; k < frame_inv.nslots; k++)
        pm_arm_store(s, frame_inv.slot[k].at, 8, entry_x[frame_inv.slot[k].reg]);
}

static bool meet_frame(PmArmState *s, bool *changed) {
    int64_t sp = 0, fp = 0;
    bool has_sp = pm_stack_offset(s->sp, &sp);
    bool has_fp = pm_stack_offset(s->x[29], &fp);
    bool is_frameless = !has_fp && s->x[29] == entry_x[29] && s->x[30] == entry_x[30];
    if (!has_sp || (!has_fp && !is_frameless))
        return fail_msg("sp or x29 lost at a cut");
    if (!frame_inv.known) {
        frame_inv.known = true;
        frame_inv.frameless = is_frameless;
        frame_inv.sp = (int)sp;
        frame_inv.x29 = is_frameless ? 0 : (int)fp;
        frame_inv.nslots = 0;
        for (int at = (int)sp & ~7; at < 0; at += 8) {
            for (int r = 19; r < 31; r++) {
                bool same = true;
                for (int i = 0; i < 8; i++)
                    same &= s->mem[PM_BELOW + at + i] == pm_cut(entry_x[r], i * 8, 8);
                if (same && frame_inv.nslots < 16) {
                    frame_inv.slot[frame_inv.nslots].at = at;
                    frame_inv.slot[frame_inv.nslots++].reg = r;
                }
            }
        }
        for (int r = 19; r < 29; r++) frame_inv.keeps[r] = true;
        *changed = true;
    }
    if (is_frameless != frame_inv.frameless || sp != frame_inv.sp || (!is_frameless && fp != frame_inv.x29))
        return fail_msg("sp or x29 differ across incoming paths to a cut");
    for (int r = 19; r < 29; r++) {
        if (frame_inv.keeps[r] && s->x[r] != entry_x[r]) { frame_inv.keeps[r] = false; *changed = true; }
    }
    for (int k = 0; k < frame_inv.nslots; k++) {
        bool same = true;
        for (int i = 0; i < 8; i++)
            same &= s->mem[PM_BELOW + frame_inv.slot[k].at + i] == pm_cut(entry_x[frame_inv.slot[k].reg], i * 8, 8);
        if (!same) { frame_inv.slot[k--] = frame_inv.slot[--frame_inv.nslots]; *changed = true; }
    }
    for (int r = 8; r < 16; r++) if (s->d[r] != entry_d[r]) return fail_msg("d%d clobbered", r);
    return true;
}

static int home_at(const PmValue *v, int e) {
    return (frame_inv.frameless ? frame_inv.sp : frame_inv.x29) + v->home + place_of(v, e);
}

static bool home_fits(const PmValue *v) {
    int need = place_of(v, v->elems - 1) + box_bits(v->bits[v->elems - 1]) / 8;
    int top = frame_inv.frameless ? 0 : frame_inv.x29;
    return v->size == need && home_at(v, 0) >= frame_inv.sp && home_at(v, 0) + need <= top;
}

static void put_home(PmArmState *s, int id) {
    const PmValue *v = &F->v[id];
    for (int e = 0; e < v->elems; e++) {
        env[id].e[e] = pm_var(v->bits[e], "%%%d.%d", id, e);
        pm_arm_store(s, home_at(v, e), box_bits(v->bits[e]) / 8, pm_zext(env[id].e[e], box_bits(v->bits[e])));
    }
}

/* ---- Calling convention packing (lanes / give / take) ---- */

typedef struct {
    int count, words;
    struct { int word, at, bits, value, elem; } part[PM_MAXARG * 2];
} Lanes;

static bool compute_lanes(const PmValue *list, int n, Lanes *l) {
    int at = 0;
    l->count = 0;
    for (int v = 0; v < n; v++) {
        int align = 1, end = 0;
        for (int e = 0; e < list[v].elems; e++) {
            int b = box_bits(list[v].bits[e]) / 8;
            if (b > align) align = b;
        }
        at = (at + align - 1) / align * align;
        for (int e = 0; e < list[v].elems; e++) {
            if (l->count == PM_MAXARG * 2) return fail_msg("too many register lanes");
            int here = at + place_of(&list[v], e);
            int k = l->count++;
            l->part[k].word = here / 8;
            l->part[k].at = (here % 8) * 8;
            l->part[k].bits = list[v].bits[e];
            l->part[k].value = v;
            l->part[k].elem = e;
            end = here + box_bits(list[v].bits[e]) / 8;
        }
        if (list[v].elems) at = end;
    }
    l->words = (at + 7) / 8;
    return true;
}

static bool give_regs(PmArmState *s, int *reg, const PmValue *list, int n, const Bits *t, bool concrete_pad) {
    Lanes l;
    if (!compute_lanes(list, n, &l)) return false;
    if (*reg + l.words > 8) return fail_msg("more values than argument registers");
    for (int w = 0; w < l.words; w++) {
        int have = -1, bits = 0;
        for (int k = 0; k < l.count; k++) {
            int x = t[l.part[k].value].e[l.part[k].elem], n1 = l.part[k].bits;
            if (n1 > 64 && (l.part[k].word == w || l.part[k].word + 1 == w)) {
                have = pm_cut(pm_zext(x, 128), l.part[k].word == w ? 0 : 64, 64);
                bits = 64;
                break;
            }
            if (l.part[k].word != w) continue;
            if (l.part[k].at > bits) {
                int pad = concrete_pad ? pm_num(pm_pick(), l.part[k].at - bits) : pm_var(l.part[k].at - bits, "pad");
                have = have < 0 ? pad : pm_cat(pad, have);
                bits = l.part[k].at;
            }
            int part = n1 == 1 ? x : pm_zext(x, box_bits(n1));
            have = have < 0 ? part : pm_cat(part, have);
            bits += pm_T[part].w;
        }
        if (have < 0) return fail_msg("empty argument register");
        s->x[(*reg)++] = bits == 64 ? have
            : pm_cat(concrete_pad ? pm_num(pm_pick(), 64 - bits) : pm_var(64 - bits, "pad"), have);
    }
    return true;
}

static bool take_regs(const PmArmState *s, int *reg, const PmValue *list, int n, const Bits *t,
                      int assume, const char *what) {
    Lanes l;
    if (!compute_lanes(list, n, &l)) return false;
    if (*reg + l.words > 8) return fail_msg("more values than return/arg registers");
    for (int w = 0; w < l.words; w++)
        if (s->x[*reg + w] < 0) return fail_msg("%s: x%d uninitialized", what, *reg + w);
    for (int k = 0; k < l.count; k++) {
        int r = *reg + l.part[k].word;
        int b = box_bits(l.part[k].bits);
        int x = t[l.part[k].value].e[l.part[k].elem];
        int have = b > 64 ? pm_cat(s->x[r + 1], s->x[r]) : pm_cut(s->x[r], l.part[k].at, b);
        add_duty(assume, pm_rel(PM_EQ, have, pm_zext(x, b)), "%s %d.%d", what, l.part[k].value, l.part[k].elem);
    }
    *reg += l.words;
    return true;
}

/* ---- Machine-code symbolic walk ---- */

static int paths_seen = 0;
static int steps_seen = 0;
typedef struct { PmArmState s; int pc, path, calls; } Walk;

static int all_outcomes(int kind, int target, int calls) {
    int any = pm_num(0, 1);
    for (int k = 0; k < nouts; k++) {
        if (outs[k].kind == kind && outs[k].events == calls && (kind || outs[k].target == target))
            any = pm_or(any, outs[k].cond);
    }
    return any;
}

static int expected_arg(int kind, int target, int calls, int arg, int e) {
    int t = -1;
    for (int k = nouts - 1; k >= 0; k--) {
        const Outcome *o = &outs[k];
        if (o->kind != kind || o->events != calls || (!kind && o->target != target)) continue;
        t = t < 0 ? o->args[arg].e[e] : pm_ite(o->cond, o->args[arg].e[e], t);
    }
    return t;
}

static bool arrive(Walk *w, int from, int t, bool *changed) {
    const PmBlock *to = &F->b[t];
    int assume = pm_and(w->path, defined);
    if (!meet_frame(&w->s, changed)) return false;
    if (from < 0) {
        for (int p = 0; p < to->nparams; p++) {
            const PmValue *v = &F->v[to->params[p]];
            if (v->opaque || v->addr) return fail_msg("unmodelled parameter type");
            if (!home_fits(v)) return fail_msg("home of %%%d outside frame", to->params[p]);
            for (int e = 0; e < v->elems; e++) {
                add_duty(assume,
                         pm_rel(PM_EQ, pm_arm_load(&w->s, home_at(v, e), box_bits(v->bits[e]) / 8),
                                pm_zext(env[to->params[p]].e[e], box_bits(v->bits[e]))),
                         "prologue: %%%d.%d in home", to->params[p], e);
            }
        }
        return true;
    }
    add_duty(assume, all_outcomes(0, to->id, w->calls), "block %d -> %d: IR jumps there too", F->b[from].id, to->id);
    for (int p = 0; p < to->nparams; p++) {
        const PmValue *v = &F->v[to->params[p]];
        if (v->opaque || v->addr) return fail_msg("unmodelled block param type");
        if (!home_fits(v)) return fail_msg("home of %%%d outside frame", to->params[p]);
        for (int e = 0; e < v->elems; e++) {
            int want = expected_arg(0, to->id, w->calls, p, e);
            if (want < 0) {
                add_duty(assume, pm_num(0, 1), "block %d -> %d: unreachable IR edge", F->b[from].id, to->id);
                return true;
            }
            add_duty(assume,
                     pm_rel(PM_EQ, pm_arm_load(&w->s, home_at(v, e), box_bits(v->bits[e]) / 8),
                            pm_zext(want, box_bits(v->bits[e]))),
                     "block %d -> %d: %%%d.%d value", F->b[from].id, to->id, to->params[p], e);
        }
    }
    for (int id = 0; id < F->nv; id++) {
        const PmValue *v = &F->v[id];
        if (!live[t][id] || v->opaque) continue;
        if (!home_fits(v)) return fail_msg("home of %%%d outside frame", id);
        for (int e = 0; e < v->elems; e++) {
            add_duty(assume,
                     env[id].e[e] < 0 ? pm_num(0, 1)
                                      : pm_rel(PM_EQ, pm_arm_load(&w->s, home_at(v, e), box_bits(v->bits[e]) / 8),
                                               pm_zext(env[id].e[e], box_bits(v->bits[e]))),
                     "block %d -> %d: %%%d.%d preserved", F->b[from].id, to->id, id, e);
        }
    }
    return true;
}

static bool handle_call(Walk *w, const char *to, int from) {
    PmArmState *s = &w->s;
    int64_t o = 0;
    int assume = pm_and(w->path, defined), reg = 0, x0 = -1;
    char what[160];
    if (from < 0) return fail_msg("call in prologue not modelled");
    if (!to[0]) return fail_msg("call without relocation symbol");
    if (!pm_stack_offset(s->sp, &o) || (o & 15)) return fail_msg("sp not 16-byte aligned at call");

    static const struct { const char *name; PmOp op; } wide[] = {
        {"___divti3", PM_SDIV}, {"___udivti3", PM_UDIV}, {"___modti3", PM_SREM}, {"___umodti3", PM_UREM}
    };
    for (int k = 0; k < 4; k++) {
        if (!strcmp(to, wide[k].name)) {
            for (int r = 0; r < 4; r++) if (s->x[r] < 0) return fail_msg("%s: x%d uninitialized", to, r);
            x0 = divided(wide[k].op, pm_cat(s->x[1], s->x[0]), pm_cat(s->x[3], s->x[2]));
        }
    }

    const Event *e = NULL;
    if (x0 < 0) {
        if (w->calls >= nevents || strcmp(events[w->calls].func, to))
            return fail_msg("block %d: unexpected call to %s", F->b[from].id, to);
        e = &events[w->calls++];
        add_duty(assume, e->cond, "block %d: IR calls %s too", F->b[from].id, to);
        for (int a = 0; a < e->nargs; a++) {
            snprintf(what, sizeof what, "block %d: arg %d of %s", F->b[from].id, a, to);
            if (!take_regs(s, &reg, &e->type[a], 1, &e->arg[a], assume, what)) return false;
        }
    }
    for (int r = 0; r <= 18; r++) s->x[r] = -1;
    s->x[30] = -1;
    if (e) s->x[20] = pm_var(64, "x20_call");
    for (int r = 0; r < 32; r++) if (r < 8 || r > 15) s->d[r] = -1;
    s->n = s->z = s->c = s->v = -1;
    reg = 0;
    if (!e) {
        const PmValue v = {.elems = 1, .bits = {128}};
        const Bits t = {{x0}};
        return give_regs(s, &reg, &v, 1, &t, false);
    }
    return give_regs(s, &reg, e->res, e->nres, e->out, false);
}

static bool check_restored(const PmArmState *s) {
    if (s->sp != pm_E) return fail_msg("sp not restored at return");
    for (int r = 19; r < 31; r++)
        if (s->x[r] != entry_x[r]) return fail_msg("x%d not restored at return", r);
    for (int r = 8; r < 16; r++)
        if (s->d[r] != entry_d[r]) return fail_msg("d%d not restored at return", r);
    return true;
}

static bool check_return(Walk *w, int from, int assume) {
    add_duty(assume, all_outcomes(1, 0, w->calls), "block %d: IR returns too", F->b[from].id);
    int reg = 0;
    Bits want[PM_MAXARG];
    char what[80];
    snprintf(what, sizeof what, "block %d: result", F->b[from].id);
    for (int r = 0; r < F->nresults; r++) {
        for (int e = 0; e < F->results[r].elems; e++) {
            if ((want[r].e[e] = expected_arg(1, 0, w->calls, r, e)) < 0) {
                add_duty(assume, pm_num(0, 1), "%s: IR never returns", what);
                return true;
            }
        }
    }
    return take_regs(&w->s, &reg, F->results, F->nresults, want, assume, what);
}

static bool walk_machine(Walk *w, int from, bool *changed, bool first) {
    for (; ; first = false) {
        if (w->pc < 0 || w->pc >= F->ncode) return fail_msg("pc out of bounds at word %d", w->pc);
        if (!first || from < 0) {
            for (int b = 0; b < F->nb; b++) {
                if (F->b[b].pc == w->pc) { paths_seen++; return arrive(w, from, b, changed); }
            }
        }
        if (++steps_seen > 200000) return fail_msg("path exceeded step limit");
        PmStep t = pm_arm_step(&w->s, F->code[w->pc]);
        int assume = pm_and(w->path, defined);
        switch (t.kind) {
        case PM_S_ERROR:
            return fail_msg("word %d: %s", w->pc, t.why);
        case PM_S_INDIR_JUMP:
            return fail_msg("word %d: indirect jump br x%d not modelled in block-cut verifier", w->pc, t.reg);
        case PM_S_NEXT:
            w->pc++;
            break;
        case PM_S_JUMP:
            if (F->to[w->pc][0]) {
                paths_seen++;
                if (from < 0) return fail_msg("tail call in prologue not modelled");
                if (!check_restored(&w->s)) return false;
                if (!handle_call(w, F->to[w->pc], from)) return false;
                return check_return(w, from, assume);
            }
            w->pc += (int)(t.delta / 4);
            break;
        case PM_S_COND: {
            int yes = pm_and(w->path, t.cond), no = pm_and(w->path, pm_not(t.cond));
            if (!pm_isv(yes, 0) && !pm_isv(no, 0)) {
                Walk *other = malloc(sizeof *other);
                *other = *w;
                other->path = yes;
                other->pc += (int)(t.delta / 4);
                if (++paths_seen > 4096) { free(other); return fail_msg("too many paths"); }
                bool ok = walk_machine(other, from, changed, false);
                free(other);
                if (!ok) return false;
                w->path = no;
                w->pc++;
            } else if (pm_isv(no, 0)) {
                w->pc += (int)(t.delta / 4);
            } else {
                w->pc++;
            }
            break;
        }
        case PM_S_CALL:
            if (!handle_call(w, F->to[w->pc], from)) return false;
            w->pc++;
            break;
        case PM_S_BRK:
            if (from < 0) return fail_msg("trap in prologue");
            paths_seen++;
            add_duty(assume, all_outcomes(2, 0, w->calls), "block %d: IR traps too", F->b[from].id);
            return true;
        case PM_S_RET:
            paths_seen++;
            if (from < 0) return fail_msg("return in prologue");
            if (!check_restored(&w->s)) return false;
            return check_return(w, from, assume);
        }
    }
}

static bool build_duties(const PmFunc *fn) {
    F = fn;
    pm_term_reset();
    nduties = 0;
    trouble[0] = 0;
    paths_seen = steps_seen = 0;
    (void)call_var(-1, 0, 0, 0);
    pm_E = pm_var(64, "sp");
    for (int r = 0; r < 31; r++) entry_x[r] = pm_var(64, "x%d", r);
    for (int r = 0; r < 32; r++) entry_d[r] = pm_var(64, "d%d", r);
    memset(&frame_inv, 0, sizeof frame_inv);

    for (int r = 0; r < F->nparams; r++) if (F->params[r].opaque) return fail_msg("unmodelled param type");
    for (int r = 0; r < F->nresults; r++) if (F->results[r].opaque) return fail_msg("unmodelled result type");
    if (!F->nb || F->b[0].nparams != F->nparams) return fail_msg("params and entry block differ");
    for (int b = 0; b < F->nb; b++) if (F->b[b].pc <= 0 || F->b[b].pc >= F->ncode) return fail_msg("block without code");
    if (!compute_liveness()) return false;
    for (int v = 0; v < F->nv; v++) if (live[0][v]) return fail_msg("value %%%d live at entry", v);

    Walk *w = malloc(sizeof *w);
    for (bool changed = true; changed;) {
        changed = false;
        nduties = 0;
        paths_seen = 0;
        memset(env, -1, sizeof env);
        init_entry_state(&w->s);
        w->pc = 0;
        w->path = defined = pm_num(1, 1);
        w->calls = 0;
        int reg = 0;
        for (int p = 0; p < F->b[0].nparams; p++) {
            const PmValue *v = &F->v[F->b[0].params[p]];
            for (int e = 0; e < v->elems; e++)
                env[F->b[0].params[p]].e[e] = pm_var(v->bits[e], "%%%d.%d", F->b[0].params[p], e);
            if (!give_regs(&w->s, &reg, v, 1, &env[F->b[0].params[p]], false)) { free(w); return false; }
        }
        if (!walk_machine(w, -1, &changed, true)) { free(w); return false; }
        for (int b = 0; b < F->nb; b++) {
            memset(env, -1, sizeof env);
            init_cut_state(&w->s);
            for (int v = 0; v < F->nv; v++) {
                bool param = false;
                for (int p = 0; p < F->b[b].nparams; p++) param |= (F->b[b].params[p] == v);
                if (!param && !(live[b][v] && !F->v[v].opaque)) continue;
                if (!home_fits(&F->v[v])) { free(w); return fail_msg("home of %%%d outside frame", v); }
                put_home(&w->s, v);
            }
            for (int v = 0; v < F->nv; v++) {
                for (int e = 0; e < F->v[v].elems; e++) {
                    if (env[v].e[e] >= 0 && F->v[v].size &&
                        pm_arm_load(&w->s, home_at(&F->v[v], e), box_bits(F->v[v].bits[e]) / 8) !=
                            pm_zext(env[v].e[e], box_bits(F->v[v].bits[e]))) {
                        free(w);
                        return fail_msg("overlapping live homes at %%%d", v);
                    }
                }
            }
            if (!run_block_ir(&F->b[b])) { free(w); return false; }
            w->pc = F->b[b].pc;
            w->path = pm_num(1, 1);
            w->calls = 0;
            if (!walk_machine(w, b, &changed, true)) { free(w); return false; }
        }
    }
    free(w);
    return true;
}

PmCheckResult pm_verify_func(const PmFunc *f, int rounds, bool verify_rules) {
    PmCheckResult res = {0};
    if (!build_duties(f)) {
        res.ok = false;
        res.structural_ok = false;
        snprintf(res.trouble, sizeof res.trouble, "%s", trouble);
        return res;
    }
    res.structural_ok = true;
    res.duties = nduties;
    res.paths = paths_seen;

    if (verify_rules && !pm_verify_rules(rounds, &res.stats)) {
        res.ok = false;
        snprintf(res.trouble, sizeof res.trouble, "internal simplifier rule failed self-check");
        return res;
    }

    res.ok = true;
    for (int d = 0; d < nduties; d++) {
        PmVerdict v = pm_prove_duty(duties[d].assume, duties[d].goal, rounds);
        switch (v) {
        case PM_VERDICT_SYM: res.stats.sym++; break;
        case PM_VERDICT_EXHAUSTIVE: res.stats.exhaustive++; break;
        case PM_VERDICT_BOUNDED: res.stats.bounded++; break;
        case PM_VERDICT_REFUTED:
            res.stats.refuted++;
            if (res.ok) {
                res.ok = false;
                snprintf(res.trouble, sizeof res.trouble, "REFUTED duty: %s", duties[d].what);
            }
            break;
        }
    }
    return res;
}

/* ---- Concrete end-to-end differential executor (IR vs ARM64 machine code) ---- */

typedef struct {
    char name[128];
    int nargs;
    pm_u128 args[PM_MAXARG * PM_MAXE];
} TraceCall;

typedef struct {
    int kind; /* 0 = return, 1 = trap, 2 = ub, 3 = step_limit, 4 = error */
    int nres;
    pm_u128 res[PM_MAXARG * PM_MAXE];
    int ncalls;
    TraceCall calls[128];
    char err[160];
} ExecOutcome;

static pm_u128 mock_call_result(const char *callee, const pm_u128 *args, int nargs, int r_idx, int e_idx, int bits) {
    uint64_t h = UINT64_C(0x9e3779b97f4a7c15);
    for (const char *p = callee; *p; p++) h = (h ^ (uint8_t)*p) * UINT64_C(1099511628211);
    for (int i = 0; i < nargs; i++) {
        h ^= (uint64_t)args[i];
        h *= UINT64_C(0xbf58476d1ce4e5b9);
        h ^= (uint64_t)(args[i] >> 64);
        h *= UINT64_C(0x94d049bb133111eb);
    }
    h ^= (uint64_t)(r_idx * 37 + e_idx * 131 + 1);
    uint64_t lo = h ^ (h >> 31);
    uint64_t hi = (lo * UINT64_C(0x9e3779b97f4a7c15)) ^ (lo >> 27);
    return (((pm_u128)hi << 64) | lo) & pm_ones(bits);
}

static ExecOutcome exec_ir_concrete(const PmFunc *fn, const pm_u128 *param_vals, int max_steps) {
    ExecOutcome out = {0};
    F = fn;
    pm_term_reset();
    memset(env, -1, sizeof env);
    int bidx = 0, pi = 0;
    for (int p = 0; p < fn->b[0].nparams; p++) {
        int id = fn->b[0].params[p];
        for (int e = 0; e < fn->v[id].elems; e++)
            env[id].e[e] = pm_num(param_vals[pi++], fn->v[id].bits[e]);
    }

    for (int step = 0; step < max_steps; step++) {
        const PmBlock *b = &fn->b[bidx];
        for (int k = b->first; k < b->first + b->count; k++) {
            const PmInst *i = &fn->in[k];
            const char *op = i->op;
            if (!strcmp(op, "builtin")) {
                defined = pm_num(1, 1);
                if (!eval_builtin(i, pm_num(1, 1))) {
                    out.kind = 4;
                    snprintf(out.err, sizeof out.err, "unmodelled builtin %s", i->text);
                    return out;
                }
                if (!pm_isv(defined, 1)) { out.kind = 2; return out; }
            } else if (!strcmp(op, "integer_literal")) {
                env[i->res[0]].e[0] = pm_num(parse_decimal(i->text), fn->v[i->res[0]].bits[0]);
            } else if (!strcmp(op, "tuple_extract")) {
                env[i->res[0]].e[0] = env[i->ops[0]].e[i->index];
            } else if (!strcmp(op, "destructure_tuple")) {
                for (int r = 0; r < i->nres; r++) env[i->res[r]].e[0] = env[i->ops[0]].e[r];
            } else if (!strcmp(op, "tuple")) {
                for (int r = 0; r < i->nops; r++) env[i->res[0]].e[r] = env[i->ops[r]].e[0];
            } else if (!strcmp(op, "function_ref")) {
                env[i->res[0]].e[0] = -1;
            } else if (!strcmp(op, "cond_fail")) {
                if (pm_T[env[i->ops[0]].e[0]].k != 0) { out.kind = 1; return out; }
            } else if (!strcmp(op, "apply")) {
                const char *callee = NULL;
                for (int d = 0; d < fn->ni; d++) {
                    if (fn->in[d].nres && fn->in[d].res[0] == i->ops[0] && !strcmp(fn->in[d].op, "function_ref"))
                        callee = fn->in[d].func;
                }
                if (!callee) { out.kind = 4; snprintf(out.err, sizeof out.err, "bad call"); return out; }
                if (out.ncalls >= 128) { out.kind = 3; return out; }
                TraceCall *tc = &out.calls[out.ncalls++];
                snprintf(tc->name, sizeof tc->name, "_%s", callee);
                tc->nargs = 0;
                for (int a = 1; a < i->nops; a++) {
                    int vid = i->ops[a];
                    for (int e = 0; e < fn->v[vid].elems; e++)
                        tc->args[tc->nargs++] = pm_T[env[vid].e[e]].k & pm_ones(fn->v[vid].bits[e]);
                }
                for (int r = 0; r < i->nres; r++) {
                    int rid = i->res[r];
                    for (int e = 0; e < fn->v[rid].elems; e++) {
                        pm_u128 rv = mock_call_result(tc->name, tc->args, tc->nargs, r, e, fn->v[rid].bits[e]);
                        env[rid].e[e] = pm_num(rv, fn->v[rid].bits[e]);
                    }
                }
            } else if (!strcmp(op, "return")) {
                out.kind = 0;
                out.nres = 0;
                for (int r = 0; r < i->nops; r++) {
                    int vid = i->ops[r];
                    for (int e = 0; e < fn->v[vid].elems; e++)
                        out.res[out.nres++] = pm_T[env[vid].e[e]].k & pm_ones(fn->v[vid].bits[e]);
                }
                return out;
            } else if (!strcmp(op, "unreachable")) {
                out.kind = 2;
                return out;
            } else if (!strcmp(op, "br") || !strcmp(op, "cond_br") || !strcmp(op, "switch_value")) {
                int chosen = -1;
                if (op[0] == 'b') {
                    chosen = 0;
                } else if (op[0] == 'c') {
                    chosen = pm_T[env[i->ops[0]].e[0]].k ? 0 : 1;
                } else {
                    pm_u128 v = pm_T[env[i->ops[0]].e[0]].k;
                    int def = -1;
                    for (int s = 0; s < i->nsucc; s++) {
                        if (i->succ[s].kind == 1 && v == (pm_u128)i->succ[s].number) { chosen = s; break; }
                        if (i->succ[s].kind == 2) def = s;
                    }
                    if (chosen < 0) chosen = def;
                }
                if (chosen < 0 || chosen >= i->nsucc) { out.kind = 4; return out; }
                const PmSucc *to = &i->succ[chosen];
                int next_b = block_index(fn, to->block);
                if (next_b < 0) { out.kind = 4; return out; }
                Bits next_vals[PM_MAXARG];
                for (int a = 0; a < to->count; a++) next_vals[a] = env[to->args[a]];
                for (int a = 0; a < to->count; a++) env[fn->b[next_b].params[a]] = next_vals[a];
                bidx = next_b;
                break;
            }
        }
    }
    out.kind = 3;
    return out;
}

static pm_u128 eval_concrete_term(int t, const pm_u128 *var_vals) {
    if (pm_isk(t)) return pm_T[t].k;
    pm_u128 *vals = calloc((size_t)(pm_nT + 1), sizeof *vals);
    pm_evaluate(var_vals, vals);
    pm_u128 r = vals[t];
    free(vals);
    return r;
}

static void fill_concrete_vars(pm_u128 **var_vals, int *var_cap) {
    if (pm_nvars > *var_cap) {
        int old = *var_cap;
        int cap = *var_cap ? *var_cap * 2 : 64;
        while (cap < pm_nvars) cap *= 2;
        *var_vals = realloc(*var_vals, sizeof(pm_u128) * (size_t)cap);
        for (int i = old; i < cap; i++) (*var_vals)[i] = pm_pick();
        *var_cap = cap;
    }
}

static ExecOutcome exec_arm_concrete(const PmFunc *ir_f, const PmFunc *code_f, const pm_u128 *param_vals, int max_steps) {
    ExecOutcome out = {0};
    pm_term_reset();
    pm_E = pm_var(64, "sp");
    pm_u128 *var_vals = NULL;
    int var_cap = 0;
    fill_concrete_vars(&var_vals, &var_cap);

    PmArmState *sp_state = malloc(sizeof *sp_state);
    memset(sp_state, -1, sizeof *sp_state);
    PmArmState *s = sp_state;
    s->sp = pm_E;
    s->low = 0;
    pm_u128 saved_x[31] = {0}, saved_d[32] = {0};
    for (int r = 19; r < 31; r++) { saved_x[r] = pm_rnd(); s->x[r] = pm_num(saved_x[r], 64); }
    for (int r = 8; r < 16; r++) { saved_d[r] = pm_rnd(); s->d[r] = pm_num(saved_d[r], 64); }

    int reg = 0, pi = 0;
    for (int p = 0; p < ir_f->nparams; p++) {
        Bits t = {0};
        for (int e = 0; e < ir_f->params[p].elems; e++)
            t.e[e] = pm_num(param_vals[pi++], ir_f->params[p].bits[e]);
        if (!give_regs(s, &reg, &ir_f->params[p], 1, &t, true)) {
            free(sp_state);
            free(var_vals);
            out.kind = 4;
            snprintf(out.err, sizeof out.err, "give_regs failed");
            return out;
        }
    }

    int pc = 0;
    for (int step = 0; step < max_steps; step++) {
        if (pc < 0 || pc >= code_f->ncode) {
            free(sp_state);
            free(var_vals);
            out.kind = 4;
            snprintf(out.err, sizeof out.err, "pc %d out of range", pc);
            return out;
        }
        PmStep st = pm_arm_step(s, code_f->code[pc]);
        fill_concrete_vars(&var_vals, &var_cap);
        switch (st.kind) {
        case PM_S_ERROR:
            free(sp_state);
            free(var_vals);
            out.kind = 4;
            snprintf(out.err, sizeof out.err, "word %d: %s", pc, st.why);
            return out;
        case PM_S_INDIR_JUMP:
            free(sp_state);
            free(var_vals);
            out.kind = 4;
            snprintf(out.err, sizeof out.err, "word %d: indirect jump br x%d not modelled", pc, st.reg);
            return out;
        case PM_S_NEXT:
            pc++;
            break;
        case PM_S_JUMP:
            if (!code_f->to[pc][0]) {
                pc += (int)(st.delta / 4);
                break;
            }
            if (s->sp != pm_E) { free(sp_state); free(var_vals); out.kind = 4; snprintf(out.err, sizeof out.err, "sp not restored"); return out; }
            for (int r = 19; r < 31; r++) {
                if (s->x[r] < 0 || eval_concrete_term(s->x[r], var_vals) != saved_x[r]) {
                    free(sp_state); free(var_vals); out.kind = 4; snprintf(out.err, sizeof out.err, "x%d clobbered", r); return out;
                }
            }
            for (int r = 8; r < 16; r++) {
                if (s->d[r] < 0 || eval_concrete_term(s->d[r], var_vals) != saved_d[r]) {
                    free(sp_state); free(var_vals); out.kind = 4; snprintf(out.err, sizeof out.err, "d%d clobbered", r); return out;
                }
            }
            /* fall through to execute relocated tail call, then return its result */
        case PM_S_CALL: {
            bool tail_call = (st.kind == PM_S_JUMP);
            const char *callee = code_f->to[pc];
            int64_t o = 0;
            if (!pm_stack_offset(s->sp, &o) || (o & 15)) {
                free(sp_state); free(var_vals);
                out.kind = 4; snprintf(out.err, sizeof out.err, "misaligned sp at call"); return out;
            }
            static const struct { const char *name; PmOp op; } wide[] = {
                {"___divti3", PM_SDIV}, {"___udivti3", PM_UDIV}, {"___modti3", PM_SREM}, {"___umodti3", PM_UREM}
            };
            int handled_wide = 0;
            for (int k = 0; k < 4; k++) {
                if (!strcmp(callee, wide[k].name)) {
                    for (int r = 0; r < 4; r++) if (s->x[r] < 0) { free(sp_state); free(var_vals); out.kind = 4; return out; }
                    pm_u128 a = (eval_concrete_term(s->x[1], var_vals) << 64) | eval_concrete_term(s->x[0], var_vals);
                    pm_u128 b = (eval_concrete_term(s->x[3], var_vals) << 64) | eval_concrete_term(s->x[2], var_vals);
                    pm_u128 r128 = pm_apply(wide[k].op, 128, 128, a, b, 0, 0);
                    for (int r = 0; r <= 18; r++) s->x[r] = -1;
                    s->x[30] = -1;
                    s->n = s->z = s->c = s->v = -1;
                    s->x[0] = pm_num((uint64_t)r128, 64);
                    s->x[1] = pm_num((uint64_t)(r128 >> 64), 64);
                    handled_wide = 1;
                    break;
                }
            }
            if (!handled_wide) {
                if (out.ncalls >= 128) { free(sp_state); free(var_vals); out.kind = 3; return out; }
                const PmFunc *sig_src = code_f;
                const PmInst *call_i = NULL;
                for (int d = 0; d < sig_src->ni; d++) {
                    if (!strcmp(sig_src->in[d].op, "apply")) {
                        int fn_val = sig_src->in[d].ops[0];
                        for (int q = 0; q < sig_src->ni; q++) {
                            if (sig_src->in[q].nres && sig_src->in[q].res[0] == fn_val &&
                                !strcmp(sig_src->in[q].op, "function_ref")) {
                                char tmp[260];
                                snprintf(tmp, sizeof tmp, "_%s", sig_src->in[q].func);
                                if (!strcmp(tmp, callee)) { call_i = &sig_src->in[d]; break; }
                            }
                        }
                        if (call_i) break;
                    }
                }
                if (!call_i) { free(sp_state); free(var_vals); out.kind = 4; snprintf(out.err, sizeof out.err, "no sig for %s", callee); return out; }
                TraceCall *tc = &out.calls[out.ncalls++];
                snprintf(tc->name, sizeof tc->name, "%s", callee);
                tc->nargs = 0;
                int areg = 0;
                for (int a = 1; a < call_i->nops; a++) {
                    const PmValue *av = &sig_src->v[call_i->ops[a]];
                    Lanes l;
                    if (!compute_lanes(av, 1, &l) || areg + l.words > 8) { free(sp_state); free(var_vals); out.kind = 4; return out; }
                    for (int k = 0; k < l.count; k++) {
                        int r = areg + l.part[k].word;
                        if (s->x[r] < 0) { free(sp_state); free(var_vals); out.kind = 4; return out; }
                        pm_u128 v;
                        if (l.part[k].bits > 64) {
                            if (s->x[r + 1] < 0) { free(sp_state); free(var_vals); out.kind = 4; return out; }
                            v = (eval_concrete_term(s->x[r + 1], var_vals) << 64) | eval_concrete_term(s->x[r], var_vals);
                        } else {
                            v = (eval_concrete_term(s->x[r], var_vals) >> l.part[k].at) & pm_ones(l.part[k].bits);
                        }
                        tc->args[tc->nargs++] = v;
                    }
                    areg += l.words;
                }
                for (int r = 0; r <= 18; r++) s->x[r] = -1;
                s->x[30] = -1;
                s->x[20] = pm_num(pm_rnd(), 64);
                for (int r = 0; r < 32; r++) if (r < 8 || r > 15) s->d[r] = -1;
                s->n = s->z = s->c = s->v = -1;
                int rreg = 0;
                PmValue rtypes[PM_MAXARG];
                Bits rbits[PM_MAXARG];
                for (int r = 0; r < call_i->nres; r++) {
                    rtypes[r] = sig_src->v[call_i->res[r]];
                    for (int e = 0; e < rtypes[r].elems; e++) {
                        pm_u128 rv = mock_call_result(tc->name, tc->args, tc->nargs, r, e, rtypes[r].bits[e]);
                        rbits[r].e[e] = pm_num(rv, rtypes[r].bits[e]);
                    }
                }
                if (!give_regs(s, &rreg, rtypes, call_i->nres, rbits, true)) { free(sp_state); free(var_vals); out.kind = 4; return out; }
            }
            if (!tail_call) {
                pc++;
                break;
            }
            goto collect_return;
        }
        case PM_S_COND: {
            pm_u128 cv = eval_concrete_term(st.cond, var_vals);
            pc += cv ? (int)(st.delta / 4) : 1;
            break;
        }
        case PM_S_BRK:
            free(sp_state);
            free(var_vals);
            out.kind = 1;
            return out;
        case PM_S_RET: {
            if (s->sp != pm_E) { free(sp_state); free(var_vals); out.kind = 4; snprintf(out.err, sizeof out.err, "sp not restored"); return out; }
            for (int r = 19; r < 31; r++) {
                if (s->x[r] < 0 || eval_concrete_term(s->x[r], var_vals) != saved_x[r]) {
                    free(sp_state); free(var_vals); out.kind = 4; snprintf(out.err, sizeof out.err, "x%d clobbered", r); return out;
                }
            }
            for (int r = 8; r < 16; r++) {
                if (s->d[r] < 0 || eval_concrete_term(s->d[r], var_vals) != saved_d[r]) {
                    free(sp_state); free(var_vals); out.kind = 4; snprintf(out.err, sizeof out.err, "d%d clobbered", r); return out;
                }
            }
        collect_return:;
            Lanes l;
            if (!compute_lanes(ir_f->results, ir_f->nresults, &l) || l.words > 8) { free(sp_state); free(var_vals); out.kind = 4; return out; }
            out.kind = 0;
            out.nres = 0;
            for (int k = 0; k < l.count; k++) {
                int r = l.part[k].word;
                if (s->x[r] < 0) { free(sp_state); free(var_vals); out.kind = 4; snprintf(out.err, sizeof out.err, "undef return x%d", r); return out; }
                int b = box_bits(l.part[k].bits);
                pm_u128 val;
                if (b > 64) {
                    if (s->x[r + 1] < 0) { free(sp_state); free(var_vals); out.kind = 4; return out; }
                    val = (eval_concrete_term(s->x[r + 1], var_vals) << 64) | eval_concrete_term(s->x[r], var_vals);
                } else {
                    val = (eval_concrete_term(s->x[r], var_vals) >> l.part[k].at) & pm_ones(b);
                }
                if ((val & ~pm_ones(l.part[k].bits)) != 0) {
                    free(sp_state); free(var_vals); out.kind = 4; snprintf(out.err, sizeof out.err, "dirty upper bits in return"); return out;
                }
                out.res[out.nres++] = val & pm_ones(l.part[k].bits);
            }
            free(sp_state);
            free(var_vals);
            return out;
        }
        }
    }
    free(sp_state);
    free(var_vals);
    out.kind = 3;
    return out;
}

bool pm_diff_exec_func(const PmFunc *ir_f, const PmFunc *code_f, int rounds, bool small_inputs,
                       char *why, size_t why_cap) {
    if (why && why_cap) why[0] = 0;
    int n_scalars = 0;
    int widths[PM_MAXARG * PM_MAXE];
    for (int p = 0; p < ir_f->nparams; p++) {
        for (int e = 0; e < ir_f->params[p].elems; e++)
            widths[n_scalars++] = ir_f->params[p].bits[e];
    }

    for (int round = 0; round < rounds; round++) {
        pm_u128 vals[PM_MAXARG * PM_MAXE] = {0};
        for (int i = 0; i < n_scalars; i++) {
            int w = widths[i];
            if (small_inputs) {
                if (round < 20) {
                    static const int64_t sm[] = {0, 1, 2, 3, 4, 5, 7, 8, -1, -2, -4, 15, 16, 31, -8, 6, 9, 10, 11, 12};
                    vals[i] = (pm_u128)(pm_s128)sm[(round + i * 3) % 20] & pm_ones(w);
                } else if (round < 40) {
                    vals[i] = pm_pick_width(w, (round - 20 + i * 5) % 16);
                } else {
                    int64_t v = (int64_t)(pm_rnd() % 40) - 8;
                    vals[i] = (pm_u128)(pm_s128)v & pm_ones(w);
                }
            } else {
                if (round < 16) vals[i] = pm_pick_width(w, (round + i * 3) % 16);
                else if (i > 0 && pm_rnd() % 6 == 0) vals[i] = vals[pm_rnd() % (uint64_t)i] & pm_ones(w);
                else vals[i] = pm_pick() & pm_ones(w);
            }
        }
        ExecOutcome ir_o = exec_ir_concrete(ir_f, vals, 500);
        if (ir_o.kind == 2 || ir_o.kind == 3) continue; /* IR UB or non-terminating on this input */
        if (ir_o.kind == 4) {
            if (why) snprintf(why, why_cap, "IR exec error: %s", ir_o.err);
            return false;
        }
        ExecOutcome arm_o = exec_arm_concrete(ir_f, code_f, vals, 100000);
        if (arm_o.kind == 4) {
            if (why) snprintf(why, why_cap, "ARM exec error: %s", arm_o.err);
            return false;
        }
        if (ir_o.kind != arm_o.kind) {
            if (why) snprintf(why, why_cap, "outcome differs (ir=%d vs arm=%d) on round %d", ir_o.kind, arm_o.kind, round);
            return false;
        }
        if (ir_o.ncalls != arm_o.ncalls) {
            if (why) snprintf(why, why_cap, "call count differs (%d vs %d)", ir_o.ncalls, arm_o.ncalls);
            return false;
        }
        for (int c = 0; c < ir_o.ncalls; c++) {
            if (strcmp(ir_o.calls[c].name, arm_o.calls[c].name) != 0 ||
                ir_o.calls[c].nargs != arm_o.calls[c].nargs) {
                if (why) snprintf(why, why_cap, "call %d differs (%s vs %s)", c, ir_o.calls[c].name, arm_o.calls[c].name);
                return false;
            }
            for (int a = 0; a < ir_o.calls[c].nargs; a++) {
                if (ir_o.calls[c].args[a] != arm_o.calls[c].args[a]) {
                    if (why) snprintf(why, why_cap, "call %d arg %d differs", c, a);
                    return false;
                }
            }
        }
        if (ir_o.kind == 0) {
            if (ir_o.nres != arm_o.nres) {
                if (why) snprintf(why, why_cap, "result count differs");
                return false;
            }
            for (int r = 0; r < ir_o.nres; r++) {
                if (ir_o.res[r] != arm_o.res[r]) {
                    if (why) snprintf(why, why_cap, "result %d differs on round %d", r, round);
                    return false;
                }
            }
        }
    }
    return true;
}

/* ---- Single-bit mutation testing ---- */

bool pm_mutate_func(const PmFunc *f, PmMutateStats *stats) {
    PmFunc *copy = malloc(sizeof *copy);
    *copy = *f;
    uint32_t *buf = malloc(sizeof(uint32_t) * (size_t)(f->ncode + 1));
    memcpy(buf, f->code, sizeof(uint32_t) * (size_t)f->ncode);
    copy->code = buf;

    bool has_calls = false;
    for (int k = 0; k < f->ncode; k++) if (f->to[k][0]) has_calls = true;

    bool all_sound = true;
    for (int k = 0; k < f->ncode; k++) {
        if (f->to[k][0]) continue; /* relocated word */
        uint32_t orig = buf[k];
        for (int bit = 0; bit < 32; bit++) {
            uint32_t mutated = orig ^ (1u << bit);
            buf[k] = mutated;
            stats->tried++;

            PmCheckResult r = pm_verify_func(copy, 96, false);
            if (!r.structural_ok) {
                stats->rejected_walk++;
            } else if (!r.ok) {
                stats->rejected_proof++;
            } else {
                /* Surviving mutation: verify it is genuinely a no-op via differential exec AND real CPU! */
                char why[160];
                bool diff_ok = pm_diff_exec_func(f, copy, 128, false, why, sizeof why);
                bool hw_ok = true;
                if (diff_ok && !has_calls) {
                    hw_ok = pm_cpu_twin_check(f, k, mutated, 256, false, why, sizeof why);
                }
                if (!diff_ok || !hw_ok) {
                    stats->surviving_diff++;
                    fprintf(stderr, "SOUNDNESS BUG: %s word %d (%08x -> %08x) accepted but differs: %s\n",
                            f->name, k, orig, mutated, why);
                    all_sound = false;
                } else {
                    stats->surviving_noop++;
                }
            }
        }
        buf[k] = orig;
    }

    free(buf);
    free(copy);
    return all_sound;
}

void pm_check_free(void) {
    free(duties); duties = NULL; nduties = capduties = 0;
    free(cv_seen); cv_seen = NULL; cv_n = cv_cap = 0;
}
