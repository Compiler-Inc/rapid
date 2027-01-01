/*
 * tt_fold.c: numbers that do not fit their type, and arithmetic on constants that can only trap: `255 + 1` as UInt8, or
 * `x / 0`. The stock compiler refuses such a program, so we do too.
 *
 * Stock folds constants after it has put the bodies of @_transparent functions in place of their calls. This does the
 * same on the typed tree: it follows the values of literals through local variables and through the real bodies of
 * transparent library functions, down to functions of the Builtin module. So nothing here knows what `+` means. A function
 * without that attribute gives a value that is not known, as with stock.
 *
 * When a variable is still known is also stock's rule. Its value has a number, given by each store and each load; where
 * two paths meet it stays known only with the same number on both. Code behind `if false` and behind a return is not
 * looked at, but behind `if 1 > 2` it is. Where stock follows a value further than this does (a variable from outside a
 * loop, a variable that a closure only reads), nothing is reported and the program traps when it runs.
 */
#include "dcl_image.h"
#include "tt_fold.h"
#include "tq.h"

#include "number_literal.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

static const Cv *value_of(Fold *f, TtExpr *e);
static void run(Fold *f, TtStmt *const *stmts, uint32_t count);
static void run_closure(Fold *f, const TtBody *body);

/* ---- Values ---- */

Cv *fold_value(Fold *f, CvKind kind) {
    Cv *v = ONE_NEW(&f->arena, Cv);
    v->kind = kind;
    return v;
}

static Wide low_bits(Wide n, uint32_t bits) { return bits >= 128 ? n : n & (((Wide)1 << bits) - 1); }

const Cv *fold_int(Fold *f, uint32_t bits, Wide n) {
    Cv *v = fold_value(f, CV_INT);
    v->bits = bits;
    v->n = low_bits(n, bits);
    return v;
}

static SignedWide as_signed(const Cv *v) {
    if (v->bits >= 128 || !(v->n >> (v->bits - 1) & 1)) return (SignedWide)v->n;
    return (SignedWide)(v->n | ~(((Wide)1 << v->bits) - 1));
}

static double rounded(double d, uint32_t bits) {
    return bits == 16 ? (double)(_Float16)d : bits == 32 ? (double)(float)d : d;
}

static const Cv *new_float(Fold *f, uint32_t bits, double d) {
    Cv *v = fold_value(f, CV_FLOAT);
    v->bits = bits;
    v->d = rounded(d, bits);
    return v;
}

Cv *fold_parts(Fold *f, const Ty *ty, uint32_t count) {
    Cv *v = fold_value(f, CV_PARTS);
    v->ty = ty;
    v->count = count;
    v->parts = ONE_NEW_N(&f->arena, const Cv *, count + 1u);
    return v;
}

/* ---- Reporting ---- */

static void put_wide(OneText *t, Wide n, bool negative) {
    char digits[48];
    uint32_t at = sizeof digits;
    do digits[--at] = (char)('0' + (int)(n % 10)); while ((n /= 10) != 0);
    if (negative) digits[--at] = '-';
    one_text(t, "%.*s", (int)(sizeof digits - at), digits + at);
}

static const char *number_text(Fold *f, const Cv *v, bool is_signed) {
    OneText t = {.arena = f->cx->arena};
    const SignedWide s = v->kind == CV_INT ? as_signed(v) : 0;
    if (v->kind == CV_LITERAL) put_wide(&t, v->n, v->negative);
    else if (is_signed && s < 0) put_wide(&t, (Wide)0 - (Wide)s, true);
    else put_wide(&t, v->n, false);
    return t.items;
}

#define report(f, ...) \
    ((void)((f)->now.dead || one_refuse((f)->cx, ONE_TREE, ONE_WHY_SOURCE, ONE_CAP_BASE, (f)->at, __VA_ARGS__)))

/* ---- Variables ---- */

static uint32_t slot_hash(uint32_t key) {
    key ^= key >> 16;
    key *= 0x7feb352du;
    key ^= key >> 15;
    key *= 0x846ca68bu;
    return key ^ (key >> 16);
}

static void slot_map_grow(Fold *f) {
    const uint32_t cap = f->slot_cap ? f->slot_cap * 2u : 64u;
    uint32_t *keys = ONE_NEW_N(&f->arena, uint32_t, cap);
    uint32_t *vals = ONE_NEW_N(&f->arena, uint32_t, cap);
    const uint32_t mask = cap - 1u;
    for (uint32_t i = 0; i < f->slot_cap; i++) {
        if (!f->slot_keys[i]) continue;
        uint32_t at = slot_hash(f->slot_keys[i]) & mask;
        while (keys[at]) at = (at + 1u) & mask;
        keys[at] = f->slot_keys[i];
        vals[at] = f->slot_vals[i];
    }
    f->slot_keys = keys;
    f->slot_vals = vals;
    f->slot_cap = cap;
}

static bool slot_find(const Fold *f, uint32_t id, uint32_t *out) {
    if (!f->slot_cap) return false;
    const uint32_t key = id + 1u, mask = f->slot_cap - 1u;
    uint32_t at = slot_hash(key) & mask;
    while (f->slot_keys[at]) {
        if (f->slot_keys[at] == key) {
            *out = f->slot_vals[at];
            return true;
        }
        at = (at + 1u) & mask;
    }
    return false;
}

static uint32_t slot_index(Fold *f, uint32_t id) {
    uint32_t idx;
    if (slot_find(f, id, &idx)) return idx;
    if (f->slot_used * 2u >= f->slot_cap) slot_map_grow(f);
    const uint32_t key = id + 1u, mask = f->slot_cap - 1u;
    uint32_t at = slot_hash(key) & mask;
    while (f->slot_keys[at]) at = (at + 1u) & mask;
    idx = f->slots.count;
    *ONE_PUSH(&f->arena, &f->slots) = (Slot){0};
    *ONE_PUSH(&f->arena, &f->shared) = 0;
    f->slot_keys[at] = key;
    f->slot_vals[at] = idx;
    f->slot_used++;
    return idx;
}

static void change(Fold *f, uint32_t idx, Slot now) {
    *ONE_PUSH(&f->arena, &f->trail) = (Change){idx, f->slots.items[idx]};
    *ONE_PUSH(&f->arena, &f->touched) = idx;
    f->slots.items[idx] = now;
}

static void set_var(Fold *f, const Dcl *d, const Cv *v) {
    const uint32_t idx = slot_index(f, d->id);
    const Slot *s = &f->slots.items[idx];
    if (s->stamp && s->frame < f->now.floor) f->shared.items[idx] = 1;
    change(f, idx, (Slot){v, ++f->stamp, f->now.frame, f->epoch});
}

static const Cv *get_var(Fold *f, const Dcl *d) {
    uint32_t idx;
    if (!slot_find(f, d->id, &idx)) return NULL;
    const Slot s = f->slots.items[idx];
    if (!s.value || s.frame < f->now.floor) return NULL;
    if (d->flags & DCL_F_LET) return s.value;
    if (s.frame < f->now.loop_floor) {          /* the next round may have another value; a load makes it unknown behind the loop */
        change(f, idx, (Slot){NULL, ++f->stamp, s.frame, s.epoch});
        return NULL;
    }
    if (f->shared.items[idx] && s.epoch != f->epoch) return NULL;
    change(f, idx, (Slot){s.value, ++f->stamp, s.frame, s.epoch});
    return s.value;
}

static void forget(Fold *f, uint32_t id) { change(f, id, (Slot){NULL, ++f->stamp, f->slots.items[id].frame, f->epoch}); }

static void forget_touched(Fold *f, uint32_t since) {
    const uint32_t end = f->touched.count;
    for (uint32_t i = since; i < end; i++)
        if (f->slots.items[f->touched.items[i]].value) forget(f, f->touched.items[i]);
}

/* ---- Paths ---- */

static void rollback(Fold *f, uint32_t mark) {
    while (f->trail.count > mark) {
        const Change c = f->trail.items[--f->trail.count];
        f->slots.items[c.var] = c.old;
    }
}

static int by_var(const void *a, const void *b) {
    const uint32_t x = ((const Change *)a)->var, y = ((const Change *)b)->var;
    return x < y ? -1 : x > y;
}

/* Ends one path: takes the changes since `mark` back and keeps what they led to. */
static Outcome end_path(Fold *f, uint32_t mark, bool was_dead, const Cv *value) {
    Outcome o = {.dead = f->now.dead, .value = value};
    const uint32_t most = f->trail.count - mark;
    if (!f->now.dead && most) {
        o.changes = ONE_NEW_N(&f->arena, Change, most);
        for (uint32_t i = 0; i < most; i++) {
            const uint32_t var = f->trail.items[mark + i].var;
            o.changes[i] = (Change){var, f->slots.items[var]};
        }
        qsort(o.changes, most, sizeof *o.changes, by_var);
        for (uint32_t i = 0; i < most; i++)
            if (!o.count || o.changes[o.count - 1].var != o.changes[i].var) o.changes[o.count++] = o.changes[i];
    }
    rollback(f, mark);
    f->now.dead = was_dead;
    return o;
}

/* Where paths meet. All of them began in the present state. Returns the value if they agree. */
static const Cv *join(Fold *f, const Outcome *paths, uint32_t count) {
    const Outcome *only = NULL;
    uint32_t live = 0;
    for (uint32_t i = 0; i < count; i++)
        if (!paths[i].dead) { only = &paths[i]; live++; }
    if (!live) { f->now.dead = true; return NULL; }
    for (uint32_t i = 0; i < count; i++) {
        for (uint32_t k = 0; !paths[i].dead && k < paths[i].count; k++) {
            if (live == 1) change(f, paths[i].changes[k].var, paths[i].changes[k].old);
            else if (f->slots.items[paths[i].changes[k].var].value) forget(f, paths[i].changes[k].var);
        }
    }
    return live == 1 ? only->value : NULL;
}

/* ---- Literals ---- */

static const Cv *int_literal(Fold *f, StrView s, bool negative) {
    Cv *v = fold_value(f, CV_LITERAL);
    Wide n;
    v->too_big = !number_whole(s, &n);
    v->n = n;
    v->digits = s;
    v->negative = negative && (n || v->too_big);
    return v;
}

static uint32_t width_of(StrView name, const char *prefix) {
    const size_t skip = strlen(prefix);
    uint32_t bits = 0;
    if (sv_eq_cstr(name, "Word")) return *prefix == 'I' ? 64 : 0;
    if (!sv_starts_with_cstr(name, prefix) || name.len == skip || name.len > skip + 4) return 0;
    for (size_t i = skip; i < name.len; i++) {
        if (name.ptr[i] < '0' || name.ptr[i] > '9') return 0;
        bits = bits * 10 + (uint32_t)(name.ptr[i] - '0');
    }
    return bits;
}

static bool literal_fits(const Cv *l, uint32_t bits, bool is_signed) {
    if (l->too_big) return false;
    if (!is_signed) return !l->negative && (bits >= 128 || !(l->n >> bits));
    const Wide half = (Wide)1 << (bits - 1);
    return l->negative ? l->n <= half : l->n < half;
}

static const Cv *cut_literal(Fold *f, const Cv *l, uint32_t bits) {
    return fold_int(f, bits, l->negative ? (Wide)0 - l->n : l->n);
}

/* A literal whose type belongs to the Builtin module. */
static const Cv *builtin_literal(Fold *f, const TtExpr *e, StrView type) {
    const uint32_t is_int = width_of(type, "Int"), is_float = width_of(type, "FPIEEE");
    if (e->kind == TT_E_BOOL) return is_int ? fold_int(f, is_int, sv_eq_cstr(e->as.lit.text, "true")) : NULL;
    if (e->kind == TT_E_FLOAT) {
        if (!is_float || is_float > 64) return NULL;
        double d;
        float narrow;
        if (!number_double(&f->arena, e->as.lit.text, &d) || !number_float(&f->arena, e->as.lit.text, &narrow)) return NULL;
        if (is_float == 32) d = narrow;
        return new_float(f, is_float, e->as.lit.negative ? -d : d);
    }
    const Cv *l = int_literal(f, e->as.lit.text, e->as.lit.negative);
    return l && is_int && is_int <= 128 ? cut_literal(f, l, is_int) : l && sv_eq_cstr(type, "IntLiteral") ? l : NULL;
}

/* ---- Bodies of the library ---- */

/* A body that cannot be read is no reason to refuse the program: then its result is not known. `e`: the value of a default
 * argument, of type `type`, in the scope of `d`. */
static Known read_body(Fold *f, const Dcl *d, const AstExpr *e, const Ty *type) {
    OneCx *cx = f->cx;
    const uint32_t mark = one_mark(cx);
    uint8_t used[ONE_CAP_COUNT];
    memcpy(used, cx->cap_used, sizeof used);
    const TqApi *tq = e ? tq_check_expr(cx, e, type, d) : tq_check_body(cx, d);
    TtBody *body = !tq ? NULL : e ? tt_build_value(cx, tq, e, type, d) : tt_build_body(cx, tq, d);
    if (body && (body->refused || !tt_verify_body(cx, body))) body = NULL;
    Known k = {.body = body, .leads = TY_CANNOT_TELL, .why = "no reason", .place = ""};
    if (!body && cx->refusals.count > mark) k.why = cx->refusals.items[mark].text, k.place = cx->refusals.items[mark].place;
    cx->refusals.count = mark;
    memcpy(cx->cap_used, used, sizeof used);
    return k;
}

static void grow_known(Fold *f) {
    const uint32_t count = f->known.count, size = count ? count * 2 : 64;
    const Known *old = f->known.items;
    f->known.items = ONE_NEW_N(&f->arena, Known, size);
    f->known.count = f->known.cap = size;
    for (uint32_t i = 0; i < count; i++) {
        if (!old[i].decl) continue;
        uint32_t at = old[i].decl->id * 2654435769u & (size - 1);
        while (f->known.items[at].decl) at = (at + 1) & (size - 1);
        f->known.items[at] = old[i];
    }
}

static uint32_t known_at(Fold *f, const Dcl *d) {
    if (f->known_count * 2 >= f->known.count) grow_known(f);
    uint32_t at = d->id * 2654435769u & (f->known.count - 1);
    while (f->known.items[at].decl && f->known.items[at].decl != d) at = (at + 1) & (f->known.count - 1);
    return at;
}

static uint32_t remember(Fold *f, const Dcl *d, Known k) {
    const uint32_t at = known_at(f, d);
    k.decl = d;
    f->known.items[at] = k;
    f->known_count++;
    return at;
}

uint32_t fold_known(Fold *f, const Dcl *d) {
    const uint32_t at = known_at(f, d);
    return f->known.items[at].decl ? at : remember(f, d, read_body(f, d, NULL, NULL));
}

uint32_t fold_known_default(Fold *f, const Dcl *func, uint32_t param) {
    const DclParam *params;
    uint32_t count;
    if (!dcl_params(f->cx, func, &params, &count) || param >= count) return UINT32_MAX;
    const DclParam *p = &params[param];
    const Ty *type = p->decl && p->expr && !p->autoclosure ? tq_default_type(f->cx, func, param) : NULL;
    if (!type || !ty_known(type)) return UINT32_MAX;
    const uint32_t at = known_at(f, p->decl);
    return f->known.items[at].decl ? at : remember(f, p->decl, read_body(f, p->decl, p->expr, type));
}

/* Puts the body of `d` in place of its call. `args` has one more than `count`: self. Afterwards they hold what the
 * parameters do, for those that are inout. */
static const Cv *enter(Fold *f, const Dcl *d, const Substs *subs, const Cv **args, uint32_t count) {
    if (f->now.dead) return NULL;
    f->sought |= f->now.depth >= FOLD_MOST_DEPTH;      /* it could be further in: only what was looked at can be a no */
    if (f->now.depth >= FOLD_MOST_DEPTH) return NULL;
    const uint32_t at = fold_known(f, d);
    const TtBody *body = f->known.items[at].body;
    f->sought |= !body;
    if (!body || f->known.items[at].active || body->param_count != count + body->has_self) return NULL;
    f->known.items[at].active = true;
    const Around out = f->now;
    const uint32_t mark = f->trail.count, touched = f->touched.count;
    f->now = (Around){.depth = out.depth + 1, .subs = subs, .self = body->has_self ? body->params[count] : NULL};
    f->now.frame = f->now.floor = f->now.loop_floor = ++f->stamp;
    for (uint32_t i = 0; i < body->param_count; i++) set_var(f, body->params[i], args[i]);
    run(f, body->stmts, body->stmt_count);
    for (uint32_t i = 0; i < body->param_count; i++) {
        uint32_t idx;
        args[i] = f->now.returns > 1 || (f->now.returns && !f->now.dead) || !slot_find(f, body->params[i]->id, &idx)
                      ? NULL : f->slots.items[idx].value;
    }
    const bool makes_self = d->kind == DCL_INIT && !(d->flags & DCL_F_FAILABLE);
    const bool falls_out = !f->now.dead, never = f->now.dead && !f->now.returns;
    const Cv *result = makes_self ? args[count] : f->now.returns == 1 && !falls_out ? f->now.returned : NULL;
    rollback(f, mark);
    f->touched.count = touched;
    f->now = out;
    f->now.dead = never;
    const uint32_t now_at = fold_known(f, d);
    f->known.items[now_at].active = false;
    return result;
}

bool fold_leads_to_pointer(Fold *f, const Dcl *d) {
    const uint32_t at = fold_known(f, d);              /* first: it may move the table */
    const Known *k = &f->known.items[at];
    if (!k->body || k->leads != TY_CANNOT_TELL) return !k->body || k->leads == TY_YES;
    const uint32_t mark = one_mark(f->cx), count = k->body->param_count - k->body->has_self;
    const Around out = f->now;
    f->now = (Around){.depth = 1};
    f->seeks = true;
    f->sought = false;
    (void)enter(f, d, NULL, ONE_NEW_N(&f->arena, const Cv *, count + 1u), count);
    f->seeks = false;
    f->now = out;
    f->cx->refusals.count = mark;
    const uint32_t now_at = fold_known(f, d);
    f->known.items[now_at].leads = f->sought ? TY_YES : TY_NO;
    return f->sought;
}

/* ---- Looking into a value ---- */

const Ty *fold_here(Fold *f, const Ty *t) { return f->now.subs ? ty_subst(f->cx, t, f->now.subs, NULL) : t; }

/* The init by which `type` takes the Builtin value of such a literal itself. *decided false: not known. */
static const Dcl *builtin_init(Fold *f, const Ty *type, TtExprKind kind, const Substs **subs, bool *decided) {
    const Dcl *proto = dcl_known(f->cx, kind == TT_E_INT ? DCL_K_BUILTIN_INTEGER : kind == TT_E_FLOAT ? DCL_K_BUILTIN_FLOAT
                                                                                                    : DCL_K_BUILTIN_BOOL);
    const Conf *conf = NULL;
    const TyAnswer answer = proto ? ty_conforms(f->cx, type, proto, NULL, &conf) : TY_CANNOT_TELL;
    *decided = answer == TY_NO;
    if (answer != TY_YES || conf->kind != CONF_CONCRETE) return NULL;
    const DclReq *reqs;
    uint32_t count, i = 0;
    DclWitness w;
    if (!dcl_requirements(f->cx, proto, &reqs, &count)) return NULL;
    while (i < count && !(reqs[i].kind == DCL_REQ_FUNC && reqs[i].decl->kind == DCL_INIT)) i++;
    if (i == count || !dcl_witness(f->cx, conf->stated, reqs[i].decl, &w) || !w.decl) return NULL;
    *subs = w.subs && conf->subs ? ty_substs_compose(f->cx, w.subs, conf->subs, NULL) : w.subs;
    *decided = true;
    return w.decl;
}

static const Cv *open_number(Fold *f, const Cv *v) {
    const Substs *subs;
    bool decided;
    const Dcl *init = builtin_init(f, v->ty, v->lit->kind, &subs, &decided);
    const Ty *t = init ? dcl_type(f->cx, init) : NULL;
    if (!t || t->kind != TY_FUNC || t->as.func.param_count != 1 || t->as.func.params[0].type->kind != TY_BUILTIN) return NULL;
    const Cv *args[2] = {builtin_literal(f, v->lit, t->as.func.params[0].type->as.builtin), NULL};
    return args[0] ? enter(f, init, subs, args, 1) : NULL;
}

const Cv *fold_look(Fold *f, const Cv *v) {
    if (v && v->kind == CV_NUMBER) return open_number(f, v);
    if (v && v->kind == CV_LATER) {
        const Cv *self[1] = {fold_value(f, CV_TYPE)};
        return fold_look(f, enter(f, v->getter, v->subs, self, 0));
    }
    return v;
}

static bool is_zero(Fold *f, const Cv *v) {
    if (!v) return false;
    if (v->kind == CV_PARTS) return v->count == 1 && is_zero(f, v->parts[0]);
    if (v->kind == CV_INT) return !v->n;
    if (v->kind != CV_NUMBER || v->lit->kind != TT_E_INT) return false;
    const Cv *l = int_literal(f, v->lit->as.lit.text, false);
    return l && !l->n && !l->too_big;
}

/* ---- Literals of the program ---- */

/* Types of which the range is known without a look into the library, which saves the time for most programs. */
static uint32_t common_width(Fold *f, const Dcl *d, bool *is_signed) {
    static const struct { DclKnown type; uint8_t bits; bool is_signed; } table[] = {
        {DCL_K_INT, 64, true}, {DCL_K_UINT, 64, false}, {DCL_K_UINT8, 8, false}, {DCL_K_INT32, 32, true},
        {DCL_K_UINT32, 32, false}, {DCL_K_INT64, 64, true}, {DCL_K_UINT64, 64, false}, {DCL_K_INT8, 8, true},
        {DCL_K_INT16, 16, true}, {DCL_K_UINT16, 16, false}, {DCL_K_INT128, 128, true}, {DCL_K_UINT128, 128, false},
    };
    for (size_t i = 0; i < sizeof table / sizeof *table; i++) {
        *is_signed = table[i].is_signed;
        if (dcl_is_known(f->cx, d, table[i].type)) return table[i].bits;
    }
    return 0;
}

static void too_big(Fold *f, const Cv *l) {
    const StrView digits = number_decimal(f->cx->arena, l->digits);
    report(f, "integer literal '%s%.*s' does not fit into its type", l->negative ? "-" : "", (int)digits.len, digits.ptr);
}

/* Whether the literal fits into `type`, reported if it does not. False: not known. */
static bool settle(Fold *f, TtExpr *e, const Ty *type) {
    const Cv *l = int_literal(f, e->as.lit.text, e->as.lit.negative);
    const Dcl *d = ty_decl(type);
    bool is_signed;
    if (!l) return false;
    const uint32_t bits = common_width(f, d, &is_signed);
    if (bits) {
        if (!literal_fits(l, bits, is_signed)) too_big(f, l);
        return true;
    }
    if (literal_fits(l, 7, false)) return true;
    if (dcl_is_known(f->cx, d, DCL_K_DOUBLE) && literal_fits(l, 64, false)) return true;
    const uint32_t mark = one_mark(f->cx);
    Cv *v = fold_value(f, CV_NUMBER);
    v->ty = type;
    v->lit = e;
    return fold_look(f, v) || !one_clean_since(f->cx, mark);
}

const Cv *fold_number(Fold *f, TtExpr *e) {
    const Ty *type = fold_here(f, e->ty);
    if (!e->as.lit.conf) return type->kind == TY_BUILTIN ? builtin_literal(f, e, type->as.builtin) : NULL;
    const bool in_program = !f->now.depth;
    if (in_program && f->now.dead) e->as.lit.settled = true;
    if (f->now.dead) return NULL;
    if (in_program) f->at = e->loc;
    bool is_signed, decided = true;
    const Substs *subs;
    const bool common = common_width(f, ty_decl(type), &is_signed) || dcl_is_known(f->cx, ty_decl(type), DCL_K_BOOL) ||
                        dcl_is_known(f->cx, ty_decl(type), DCL_K_DOUBLE);
    const bool direct = common || !in_program || builtin_init(f, type, e->kind, &subs, &decided);
    if (in_program && e->kind == TT_E_INT && decided) {
        const Ty *held = direct ? type : e->as.lit.raw;
        if (held && held->kind != TY_BUILTIN) e->as.lit.settled = settle(f, e, held);
    }
    if (!direct) return NULL;
    Cv *v = fold_value(f, CV_NUMBER);
    v->lit = e;
    v->ty = type;
    return v;
}

/* ---- The Builtin module ---- */

static bool add_wide(Wide a, Wide b, uint32_t bits, bool is_signed, char op, Wide *out) {
    const Cv x = {.kind = CV_INT, .bits = bits, .n = a}, y = {.kind = CV_INT, .bits = bits, .n = b};
    bool over;
    if (is_signed) {
        SignedWide r;
        const SignedWide p = as_signed(&x), q = as_signed(&y);
        over = op == '+' ? __builtin_add_overflow(p, q, &r) : op == '-' ? __builtin_sub_overflow(p, q, &r)
                                                                         : __builtin_mul_overflow(p, q, &r);
        const Cv cut = {.kind = CV_INT, .bits = bits, .n = low_bits((Wide)r, bits)};
        over |= as_signed(&cut) != r;
        *out = cut.n;
        return over;
    }
    Wide r;
    over = op == '+' ? __builtin_add_overflow(a, b, &r) : op == '-' ? __builtin_sub_overflow(a, b, &r)
                                                                     : __builtin_mul_overflow(a, b, &r);
    *out = low_bits(r, bits);
    return over || *out != r;
}

/* The third operand says whether an overflow is an error or an answer. */
static const Cv *with_overflow(Fold *f, const Cv *const *a, uint32_t bits, bool is_signed, char op) {
    if (!a[0] || !a[1]) return NULL;
    Cv *r = fold_parts(f, NULL, 2);
    Wide n;
    const bool over = add_wide(a[0]->n, a[1]->n, bits, is_signed, op, &n);
    if (over && a[2] && a[2]->n) {
        report(f, "arithmetic operation '%s %c %s' results in an overflow", number_text(f, a[0], is_signed), op,
               number_text(f, a[1], is_signed));
    }
    r->parts[0] = fold_int(f, bits, n);
    r->parts[1] = fold_int(f, 1, over);
    return r;
}

static const Cv *divide(Fold *f, const Cv *const *a, uint32_t bits, bool is_signed, bool rest) {
    if (!a[1]) return NULL;
    if (!a[1]->n) { report(f, "division by zero"); return NULL; }
    if (!a[0]) return NULL;
    if (!is_signed) return fold_int(f, bits, rest ? a[0]->n % a[1]->n : a[0]->n / a[1]->n);
    const SignedWide p = as_signed(a[0]), q = as_signed(a[1]);
    if (q == -1 && a[0]->n == (Wide)1 << (bits - 1)) {
        report(f, "division '%s %c %s' results in an overflow", number_text(f, a[0], true), rest ? '%' : '/',
               number_text(f, a[1], true));
        return NULL;
    }
    return fold_int(f, bits, (Wide)(rest ? p % q : p / q));
}

static const Cv *compare(Fold *f, const Cv *a, const Cv *b, StrView how) {
    if (!a || !b || how.len < 2) return NULL;
    const bool less = how.len > 2 && how.ptr[0] == 's' ? as_signed(a) < as_signed(b) : a->n < b->n, equal = a->n == b->n;
    const char x = how.len == 2 ? how.ptr[0] : how.ptr[1], last = how.ptr[how.len - 1];
    if (how.len == 2) return fold_int(f, 1, x == 'e' ? equal : !equal);
    const bool strict = x == 'l' ? less : !less && !equal;
    return fold_int(f, 1, strict || (last == 'e' && equal));
}

/* `how`: o or u says what a NaN gives, and then which orders are asked for. */
static const Cv *compare_floats(Fold *f, const Cv *a, const Cv *b, StrView how) {
    if (!a || !b || a->kind != CV_FLOAT || b->kind != CV_FLOAT || how.len != 3) return NULL;
    if (isnan(a->d) || isnan(b->d)) return fold_int(f, 1, how.ptr[0] == 'u');
    const bool less = a->d < b->d, equal = a->d == b->d;
    switch (how.ptr[1]) {
    case 'e': return fold_int(f, 1, equal);
    case 'n': return fold_int(f, 1, how.ptr[2] == 'e' && !equal);                     /* one, une; uno: neither is a NaN */
    case 'r': return fold_int(f, 1, 1);
    case 'l': return fold_int(f, 1, less || (equal && how.ptr[2] == 'e'));
    case 'g': return fold_int(f, 1, (!less && !equal) || (equal && how.ptr[2] == 'e'));
    default: return NULL;
    }
}

static const Cv *shift(Fold *f, const Cv *a, const Cv *b, IrBuiltin how) {
    if (!a || !b || b->n >= a->bits) return NULL;
    const uint32_t by = (uint32_t)b->n;
    return fold_int(f, a->bits, how == IR_BI_SHL ? a->n << by : how == IR_BI_LSHR ? a->n >> by : (Wide)(as_signed(a) >> by));
}

/* Of a literal only: what a transparent function cuts off a number is not reported. */
static const Cv *checked_literal(Fold *f, const Cv *l, uint32_t bits, bool is_signed) {
    if (!l || l->kind != CV_LITERAL) return NULL;
    const bool fits = literal_fits(l, bits, is_signed);
    if (!fits) too_big(f, l);
    Cv *r = fold_parts(f, NULL, 2);
    r->parts[0] = cut_literal(f, l, bits);
    r->parts[1] = fold_int(f, 1, !fits);
    return r;
}

static const Cv *literal_to_float(Fold *f, const Cv *l, uint32_t bits) {
    if (!l || l->kind != CV_LITERAL) return NULL;
    double d;
    float narrow;
    if (!number_double(&f->arena, l->digits, &d) || !number_float(&f->arena, l->digits, &narrow)) return NULL;
    Cv *r = fold_parts(f, NULL, 2);
    d = bits == 32 ? (double)narrow : rounded(d, bits);
    if (isinf(d)) too_big(f, l);
    r->parts[0] = new_float(f, bits, l->negative ? -d : d);
    r->parts[1] = fold_int(f, 1, isinf(d));
    return r;
}

static const Cv *float_to_int(Fold *f, const Cv *v, uint32_t bits, bool is_signed) {
    if (!v || isnan(v->d)) return NULL;
    const double cut = trunc(v->d), end = ldexp(1.0, (int)(is_signed ? bits - 1 : bits));
    if (cut >= end || (is_signed ? cut < -end : v->d < 0)) {
        report(f, "invalid conversion: '%.17g' does not fit into its new type", v->d);
        return NULL;
    }
    return fold_int(f, bits, cut < 0 ? (Wide)(SignedWide)cut : (Wide)cut);
}

static const Cv *float_operation(Fold *f, const Cv *a, const Cv *b, IrBuiltin how) {
    if (!a || !b) return NULL;
    const double x = a->d, y = b->d;
    return new_float(f, a->bits, how == IR_BI_FADD ? x + y : how == IR_BI_FSUB ? x - y : how == IR_BI_FMUL ? x * y : x / y);
}

static StrView last_word(StrView name) {
    size_t from = name.len;
    while (from && name.ptr[from - 1] != '_') from--;
    return sv_make(name.ptr + from, (uint32_t)(name.len - from));
}

/* Every operand is an integer, a literal or a floating point number: others are as good as unknown. */
const Cv *fold_scalar(const Cv *v) {
    return v && (v->kind == CV_INT || v->kind == CV_FLOAT || v->kind == CV_LITERAL) ? v : NULL;
}

const Cv *fold_builtin(Fold *f, StrView name, const Cv *const *a, uint32_t count) {
    const IrBuiltin id = ir_find_builtin(name);
    const StrView type = last_word(name);
    const uint32_t bits = width_of(type, "Int"), to_float = width_of(type, "FPIEEE");
    if (!count || bits > 128 || to_float > 64) return NULL;
    switch (id) {
    case IR_BI_SADD_O: case IR_BI_SSUB_O: case IR_BI_SMUL_O:
    case IR_BI_UADD_O: case IR_BI_USUB_O: case IR_BI_UMUL_O: {
        const char op = id == IR_BI_SADD_O || id == IR_BI_UADD_O ? '+' : id == IR_BI_SSUB_O || id == IR_BI_USUB_O ? '-' : '*';
        return with_overflow(f, a, bits, id == IR_BI_SADD_O || id == IR_BI_SSUB_O || id == IR_BI_SMUL_O, op);
    }
    case IR_BI_SDIV: case IR_BI_SREM: return divide(f, a, bits, true, id == IR_BI_SREM);
    case IR_BI_UDIV: case IR_BI_UREM: return divide(f, a, bits, false, id == IR_BI_UREM);
    case IR_BI_ADD: return a[0] && a[1] ? fold_int(f, bits, a[0]->n + a[1]->n) : NULL;
    case IR_BI_SUB: return a[0] && a[1] ? fold_int(f, bits, a[0]->n - a[1]->n) : NULL;
    case IR_BI_MUL: return a[0] && a[1] ? fold_int(f, bits, a[0]->n * a[1]->n) : NULL;
    case IR_BI_AND: return a[0] && a[1] ? fold_int(f, bits, a[0]->n & a[1]->n) : NULL;
    case IR_BI_OR: return a[0] && a[1] ? fold_int(f, bits, a[0]->n | a[1]->n) : NULL;
    case IR_BI_XOR: return a[0] && a[1] ? fold_int(f, bits, a[0]->n ^ a[1]->n) : NULL;
    case IR_BI_SHL: case IR_BI_LSHR: case IR_BI_ASHR: return shift(f, a[0], a[1], id);
    case IR_BI_CMP: return compare(f, a[0], a[1], sv_make(name.ptr + 4, (uint32_t)(name.len - type.len - 5)));
    case IR_BI_FCMP: return compare_floats(f, a[0], a[1], sv_make(name.ptr + 5, (uint32_t)(name.len - type.len - 6)));
    case IR_BI_TRUNC: case IR_BI_TRUNC_OR: case IR_BI_ZEXT: case IR_BI_ZEXT_OR:
        return a[0] && a[0]->kind == CV_INT && bits ? fold_int(f, bits, a[0]->n) : NULL;
    case IR_BI_SEXT: case IR_BI_SEXT_OR:
        return a[0] && a[0]->kind == CV_INT && bits ? fold_int(f, bits, (Wide)as_signed(a[0])) : NULL;
    case IR_BI_S_TO_S: case IR_BI_S_TO_U: return bits ? checked_literal(f, a[0], bits, id == IR_BI_S_TO_S) : NULL;
    case IR_BI_EXPECT: return a[0];
    case IR_BI_LIT_TO_FP: return to_float ? literal_to_float(f, a[0], to_float) : NULL;
    case IR_BI_FP_TO_SI: case IR_BI_FP_TO_UI: return bits ? float_to_int(f, a[0], bits, id == IR_BI_FP_TO_SI) : NULL;
    case IR_BI_SI_TO_FP: return a[0] && to_float ? new_float(f, to_float, (double)as_signed(a[0])) : NULL;
    case IR_BI_UI_TO_FP: return a[0] && to_float ? new_float(f, to_float, (double)a[0]->n) : NULL;
    case IR_BI_FPEXT: case IR_BI_FPTRUNC: return a[0] && to_float ? new_float(f, to_float, a[0]->d) : NULL;
    case IR_BI_FNEG: return a[0] ? new_float(f, a[0]->bits, -a[0]->d) : NULL;
    case IR_BI_FADD: case IR_BI_FSUB: case IR_BI_FMUL: case IR_BI_FDIV: return float_operation(f, a[0], a[1], id);
    default: return NULL;
    }
}

static const Cv *builtin(Fold *f, TtExpr *e) {
    const uint32_t count = e->as.builtin.arg_count;
    const Cv *args[3] = {0};
    f->sought |= ir_find_builtin(e->as.builtin.name) == IR_BI_GLOBAL_STRING;
    for (uint32_t i = 0; i < count; i++) {
        const Cv *v = value_of(f, e->as.builtin.args[i]);
        if (i < 3) args[i] = fold_scalar(fold_look(f, v));
    }
    return count <= 3 ? fold_builtin(f, e->as.builtin.name, args, count) : NULL;
}

/* ---- Places ---- */

#define MOST_STEPS 8u
typedef struct Spot {
    const Dcl *root;                    /* NULL: nothing that is followed */
    uint32_t steps, at[MOST_STEPS], of[MOST_STEPS];     /* part number at[i] of of[i] parts, the innermost one first */
    const Ty *types[MOST_STEPS];
} Spot;

/* The place of a stored property among those of its struct. */
bool fold_field(Fold *f, const TtExpr *e, uint32_t *at, uint32_t *of) {
    const Dcl *type = e->as.ref.base ? ty_decl(fold_here(f, e->as.ref.base->ty)) : NULL;
    DclList fields;
    if (!type || type->kind != DCL_STRUCT || (e->as.ref.decl->flags & DCL_F_STATIC) || !dcl_fields(f->cx, type, &fields)) return false;
    *of = fields.count;
    for (*at = 0; *at < fields.count; ++*at)
        if (fields.items[*at] == e->as.ref.decl) return true;
    return false;
}

static bool find_spot(Fold *f, const TtExpr *e, Spot *s) {
    *s = (Spot){0};
    for (;; s->steps++) {
        if (e->kind == TT_E_VAR && !e->as.ref.base && dcl_is_in_code(e->as.ref.decl)) { s->root = e->as.ref.decl; return true; }
        if (s->steps == MOST_STEPS) return false;
        if (e->kind == TT_E_MEMBER && e->as.ref.base && fold_field(f, e, &s->at[s->steps], &s->of[s->steps])) {
            e = e->as.ref.base;
        } else if (e->kind == TT_E_ELEM && e->as.elem.base->ty->kind == TY_TUPLE) {
            s->at[s->steps] = e->as.elem.index;
            s->of[s->steps] = e->as.elem.base->ty->as.tuple.count;
            e = e->as.elem.base;
        } else {
            return false;
        }
        s->types[s->steps] = e->ty;
    }
}

static const Cv *with_part(Fold *f, const Cv *whole, const Spot *s, uint32_t step, const Cv *v) {
    if (!step) return v;
    const uint32_t k = step - 1;
    whole = fold_look(f, whole);
    Cv *now = fold_parts(f, s->types[k], s->of[k]);
    if (whole && whole->kind == CV_PARTS && whole->count == now->count) memcpy(now->parts, whole->parts, sizeof(Cv *) * now->count);
    now->parts[s->at[k]] = with_part(f, now->parts[s->at[k]], s, k, v);
    return now;
}

static void put(Fold *f, const Spot *s, const Cv *v) {
    if (!s->root) return;
    set_var(f, s->root, s->steps ? with_part(f, s->root ? get_var(f, s->root) : NULL, s, s->steps, v) : v);
}

/* The variable that a place is in, whatever is on the way. */
static const Dcl *root_of(const TtExpr *e) {
    while (e) {
        switch (e->kind) {
        case TT_E_VAR: return !e->as.ref.base && dcl_is_in_code(e->as.ref.decl) ? e->as.ref.decl : NULL;
        case TT_E_MEMBER: e = e->as.ref.base; break;
        case TT_E_SUBSCRIPT: e = e->as.call.callee.base; break;
        case TT_E_ELEM: e = e->as.elem.base; break;
        case TT_E_APPLY_KEYPATH: e = e->as.binary.lhs; break;
        case TT_E_LOAD: e = e->as.load.place; break;
        case TT_E_OPT_SCOPE: case TT_E_OPT_BIND: case TT_E_FORCE: case TT_E_INOUT: case TT_E_TRY: e = e->as.unary; break;
        case TT_E_CONVERT: e = e->as.convert.expr; break;
        default: return NULL;
        }
    }
    return NULL;
}

/* Gives what the place holds, and where it is; the variable of a place that is not followed is forgotten. */
static const Cv *open_place(Fold *f, TtExpr *e, Spot *s) {
    const Cv *v = value_of(f, e);
    if (!find_spot(f, e, s)) {
        const Dcl *root = root_of(e);
        if (root) set_var(f, root, NULL);
        s->root = NULL;
    }
    return v;
}

static const Cv *assign(Fold *f, TtExpr *e) {
    Spot s;
    if (find_spot(f, e->as.binary.lhs, &s)) {
        put(f, &s, value_of(f, e->as.binary.rhs));
    } else {
        (void)value_of(f, e->as.binary.rhs);
        (void)open_place(f, e->as.binary.lhs, &s);
    }
    return NULL;
}

/* ---- Calls ---- */

/* The declaration that a use means, with its substitutions in terms of the program. */
const Dcl *fold_meant(Fold *f, const TtRef *r, const Substs **subs) {
    OneCx *cx = f->cx;
    *subs = r->subs && f->now.subs ? ty_substs_compose(cx, r->subs, f->now.subs, NULL) : r->subs;
    if (r->subs && !*subs) return NULL;
    if (r->dispatch == TT_DIRECT) return r->decl;
    if (r->dispatch != TT_WITNESS || !r->conf) return NULL;
    const Conf *conf = f->now.subs ? ty_subst_conf(cx, r->conf, f->now.subs, NULL) : r->conf;
    DclWitness w;
    if (!conf || conf->kind != CONF_CONCRETE) return NULL;
    if (!dcl_witness(cx, conf->stated, r->decl, &w) && !(f->exact && dcl_library_default(cx, conf->stated, r->decl, &w))) return NULL;
    if (!w.decl) return NULL;
    if (w.sig && w.sig->param_count != (conf->subs ? conf->subs->sig->param_count : 0)) return NULL;
    *subs = w.subs && conf->subs ? ty_substs_compose(cx, w.subs, conf->subs, NULL) : w.subs;
    return w.subs && !*subs ? NULL : w.decl;
}

static bool is_function(const Dcl *d) {
    return d && (d->kind == DCL_FUNC || d->kind == DCL_ACCESSOR || d->kind == DCL_INIT);
}

/* Variables that a closure holds by address may be changed whenever it is called. */
static void lend(Fold *f, const TtExpr *arg) {
    while (arg && (arg->kind == TT_E_CONVERT)) arg = arg->as.convert.expr;
    if (!arg || arg->kind != TT_E_CLOSURE || arg->as.closure->autoclosure) return;
    const TtBody *b = arg->as.closure;
    for (uint32_t i = 0; i < b->capture_count; i++)
        if (b->captures[i].kind == TT_CAP_BOX || b->captures[i].kind == TT_CAP_ADDRESS) set_var(f, b->captures[i].var, NULL);
}

static bool runs_other_code(const TtCall *c) {
    if (c->callee.dispatch == TT_VALUE || (c->callee.decl && dcl_is_in_code(c->callee.decl))) return true;
    for (uint32_t i = 0; i < c->arg_count; i++)
        if (c->args[i].kind == TT_ARG_VALUE && c->args[i].expr->ty->kind == TY_FUNC) return true;
    return false;
}

typedef struct Given {
    const Cv **values;                  /* one per argument, then self */
    Spot *spots;                        /* of the inout ones */
    bool all, zero;                     /* every value is known; one of them is 0 */
} Given;

static void give(Fold *f, Given *g, uint32_t i, TtExpr *e, bool is_place) {
    g->spots[i].root = NULL;
    if (is_place) g->values[i] = open_place(f, e->kind == TT_E_INOUT ? e->as.unary : e, &g->spots[i]);
    else g->values[i] = value_of(f, e);
    g->all &= g->values[i] != NULL;
    g->zero |= is_zero(f, g->values[i]);
}

static void give_arg(Fold *f, Given *g, uint32_t i, const TtArg *a) {
    if (a->kind == TT_ARG_VALUE) {
        give(f, g, i, a->expr, a->expr->kind == TT_E_INOUT);
        return;
    }
    g->all = false;
    if (a->kind == TT_ARG_VARIADIC) (void)value_of(f, a->expr);
    for (uint32_t k = 0; a->kind == TT_ARG_PACK && k < a->item_count; k++) (void)value_of(f, a->items[k]);
}

/* With something unknown only a division by 0 can be told to go wrong. */
static bool is_worth(Fold *f, const Given *g, const Ty *result) {
    if (ty_is_never(f->cx, result)) return false;
    return g->all || (g->zero && !dcl_is_known(f->cx, ty_decl(result), DCL_K_BOOL));
}

static const Cv *finish_call(Fold *f, const TtExpr *e, const Dcl *d, const Substs *subs, Given *g, uint32_t count) {
    const Cv *result = NULL;
    const bool inside = is_function(d) && dcl_is_transparent(d) && (f->seeks || is_worth(f, g, e->ty));
    if (!f->now.depth) f->at = e->loc;
    if (inside) result = enter(f, d, subs, g->values, count);
    for (uint32_t i = 0; i <= count; i++) put(f, &g->spots[i], inside ? g->values[i] : NULL);
    return result;
}

static const Cv *call(Fold *f, TtExpr *e) {
    const TtCall *c = &e->as.call;
    const uint32_t n = c->arg_count;
    Given g = {.values = ONE_NEW_N(&f->arena, const Cv *, n + 1u), .spots = ONE_NEW_N(&f->arena, Spot, n + 1u), .all = true};
    TtExpr *base = c->callee.base;
    if (c->value) (void)value_of(f, c->value);
    if (base) give(f, &g, n, base, base->lvalue || base->kind == TT_E_INOUT);
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t at = c->order ? c->order[i] : i;
        give_arg(f, &g, at, &c->args[at]);
    }
    const Substs *subs = NULL;
    const Dcl *d = c->callee.decl ? fold_meant(f, &c->callee, &subs) : NULL;
    const bool sets_self = d && d->kind == DCL_INIT && !c->callee.allocating;
    const Cv *result = finish_call(f, e, d, subs, &g, n);
    if (sets_self && f->now.self) set_var(f, f->now.self, result);
    if (runs_other_code(c)) {
        f->epoch++;
        for (uint32_t i = 0; i < n; i++) if (c->args[i].kind == TT_ARG_VALUE) lend(f, c->args[i].expr);
    }
    const bool wants = c->callee.wants_constant || (f->copy && c->callee.decl && c->callee.decl->kind == DCL_FUNC &&
                                                    dcl_is_transparent(c->callee.decl));
    if (wants && !c->callee.constant && !f->now.depth) fold_find_constant(f, e);
    if (ty_is_never(f->cx, e->ty)) f->now.dead = true;
    return sets_self ? NULL : result;
}

static const Cv *member(Fold *f, TtExpr *e) {
    const TtRef *r = &e->as.ref;
    uint32_t at, of;
    const Cv *base = r->base ? value_of(f, r->base) : NULL;
    if (r->base && fold_field(f, e, &at, &of)) {
        base = fold_look(f, base);
        return base && base->kind == CV_PARTS && base->count == of ? base->parts[at] : NULL;
    }
    if (!base || e->lvalue) return NULL;
    const Substs *subs;
    const Dcl *var = fold_meant(f, r, &subs), *getter = var && var->kind == DCL_VAR ? dcl_accessor(f->cx, var, DCL_GET) : var;
    if (!is_function(getter) || !dcl_is_transparent(getter)) return NULL;
    if (base->kind == CV_TYPE) {
        Cv *later = fold_value(f, CV_LATER);
        later->getter = getter;
        later->subs = subs;
        return later;
    }
    const Cv *self[1] = {base};
    if (!f->now.depth) f->at = e->loc;
    return enter(f, getter, subs, self, 0);
}

/* ---- Expressions ---- */

static bool is_word(const TtExpr *e, const char *word) { return e->kind == TT_E_BOOL && sv_eq_cstr(e->as.lit.text, word); }

/* What the condition is, if stock knows it as well. A body of the library is shared and gets no mark. */
static void mark_condition(Fold *f, TtExpr *e, const Cv *v) {
    const Cv *bit = fold_look(f, v);
    while (bit && bit->kind == CV_PARTS && bit->count == 1) bit = fold_look(f, bit->parts[0]);        /* Bool holds the bit */
    if (!f->now.depth && bit && bit->kind == CV_INT && bit->bits == 1) e->known = bit->n ? IR_ALWAYS : IR_NEVER;
}

static const Cv *condition(Fold *f, TtExpr *e) {
    const Cv *v = value_of(f, e);
    mark_condition(f, e, v);
    return v;
}

static const Cv *ternary(Fold *f, TtExpr *e) {
    TtExpr *cond = e->as.ternary.cond;
    (void)condition(f, cond);
    const bool dead = f->now.dead;
    const uint32_t mark = f->trail.count;
    Outcome paths[2];
    f->now.dead |= is_word(cond, "false");
    const Cv *v = value_of(f, e->as.ternary.yes);
    paths[0] = end_path(f, mark, dead, v);
    f->now.dead |= is_word(cond, "true");
    v = value_of(f, e->as.ternary.no);
    paths[1] = end_path(f, mark, dead, v);
    return join(f, paths, 2);
}

static const Cv *maybe_run(Fold *f, const TtBody *autoclosure) {
    const uint32_t mark = f->trail.count;
    const Around out = f->now;
    f->now.returns = 0;
    run(f, autoclosure->stmts, autoclosure->stmt_count);
    const uint32_t touched = f->touched.count;
    rollback(f, mark);
    f->now = out;
    f->touched.count = touched;
    return NULL;
}

static const Cv *with_hole(Fold *f, uint32_t hole, const Cv *v, TtExpr *body) {
    *ONE_PUSH(&f->arena, &f->holes) = (Hole){hole, v};
    const Cv *result = value_of(f, body);
    f->holes.count--;
    return result;
}

static const Cv *in_hole(const Fold *f, uint32_t hole) {
    for (uint32_t i = f->holes.count; i; i--)
        if (f->holes.items[i - 1].number == hole) return f->holes.items[i - 1].value;
    return NULL;
}

static const Cv *tuple(Fold *f, TtExpr *e) {
    Cv *v = fold_parts(f, NULL, e->as.list.count);
    for (uint32_t i = 0; i < v->count; i++) v->parts[i] = value_of(f, e->as.list.items[i]);
    return v;
}

static void visit_args(Fold *f, const TtArg *args, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        if (args[i].kind != TT_ARG_PACK) (void)value_of(f, args[i].expr->kind == TT_E_INOUT ? args[i].expr->as.unary : args[i].expr);
        for (uint32_t k = 0; args[i].kind == TT_ARG_PACK && k < args[i].item_count; k++) (void)value_of(f, args[i].items[k]);
    }
}

static const Cv *statement_value(Fold *f, TtStmt *s) {
    const Around out = f->now;
    const uint32_t since = f->touched.count;
    f->now.yields = 0;
    run(f, &s, 1);
    const uint32_t yields = f->now.yields;
    const Cv *v = yields == 1 ? f->now.yielded : NULL;
    f->now.yields = out.yields;
    f->now.yielded = out.yielded;
    f->now.dead = f->now.dead && !yields;
    if (yields) forget_touched(f, since);
    return v;
}

static const Cv *chain(Fold *f, TtExpr *e) {
    const uint32_t since = f->touched.count;
    const bool dead = f->now.dead;
    (void)value_of(f, e->as.unary);
    f->now.dead = dead;
    forget_touched(f, since);
    return NULL;
}

static const Cv *element(Fold *f, TtExpr *e) {
    const Cv *v = fold_look(f, value_of(f, e->as.elem.base));
    return v && v->kind == CV_PARTS && e->as.elem.index < v->count ? v->parts[e->as.elem.index] : NULL;
}

static const Cv *value_of(Fold *f, TtExpr *e) {
    if (!e) return NULL;
    switch (e->kind) {
    case TT_E_INT: case TT_E_FLOAT: case TT_E_BOOL: return fold_number(f, e);
    case TT_E_VAR:
        if (e->as.ref.base) return member(f, e);
        return dcl_is_in_code(e->as.ref.decl) ? get_var(f, e->as.ref.decl) : NULL;
    case TT_E_FUNC: (void)value_of(f, e->as.ref.base); return NULL;
    case TT_E_TYPE: return fold_value(f, CV_TYPE);
    case TT_E_MEMBER: return member(f, e);
    case TT_E_ELEM: return element(f, e);
    case TT_E_PLACEHOLDER: return in_hole(f, e->as.hole);
    case TT_E_CALL: return call(f, e);
    case TT_E_SUBSCRIPT: case TT_E_CASE:
        (void)value_of(f, e->as.call.callee.base);
        visit_args(f, e->as.call.args, e->as.call.arg_count);
        return NULL;
    case TT_E_CLOSURE:
        if (e->as.closure->autoclosure) return maybe_run(f, e->as.closure);
        run_closure(f, e->as.closure);
        return NULL;
    case TT_E_KEYPATH:
        for (uint32_t i = 0; i < e->as.keypath->part_count; i++)
            visit_args(f, e->as.keypath->parts[i].args, e->as.keypath->parts[i].arg_count);
        return NULL;
    case TT_E_ASSIGN: return assign(f, e);
    case TT_E_APPLY_KEYPATH: (void)value_of(f, e->as.binary.lhs); (void)value_of(f, e->as.binary.rhs); return NULL;
    case TT_E_LOAD: return value_of(f, e->as.load.place);
    case TT_E_TRY: case TT_E_AWAIT: case TT_E_CONSUME: case TT_E_COPY: return value_of(f, e->as.unary);
    case TT_E_TRY_OPT: case TT_E_OPT_SCOPE: return chain(f, e);
    case TT_E_DISCARD: case TT_E_INOUT: case TT_E_OPT_BIND: case TT_E_FORCE: case TT_E_TRY_FORCE: case TT_E_TYPE_OF:
    case TT_E_PACK_EXPAND: case TT_E_PACK_EACH: case TT_E_TYPE_VALUE: (void)value_of(f, e->as.unary); return NULL;
    case TT_E_NEVER: (void)value_of(f, e->as.unary); f->now.dead = true; return NULL;
    case TT_E_TUPLE: return tuple(f, e);
    case TT_E_ARRAY: case TT_E_DICT:
        for (uint32_t i = 0; i < e->as.list.count; i++) (void)value_of(f, e->as.list.items[i]);
        return NULL;
    case TT_E_TERNARY: return ternary(f, e);
    case TT_E_STMT: return statement_value(f, e->as.stmt);
    case TT_E_IS: case TT_E_AS_OPT: case TT_E_AS_FORCE: (void)value_of(f, e->as.cast.expr); return NULL;
    case TT_E_CONVERT: (void)value_of(f, e->as.convert.expr); return NULL;
    case TT_E_OPEN: case TT_E_LET: case TT_E_MAKE_ESCAPABLE: {
        const Cv *v = value_of(f, e->as.open.value);
        return with_hole(f, e->as.open.hole, e->kind == TT_E_LET ? v : NULL, e->as.open.body);
    }
    case TT_E_BUILTIN: return builtin(f, e);
    default: return NULL;
    }
}

/* ---- Patterns and conditions ---- */

static void bind(Fold *f, const TtPat *p, const Cv *v) {
    if (!p) return;
    if (p->kind == TT_P_VAR) set_var(f, p->decl, v);
    if (p->kind == TT_P_EXPR && p->match) (void)with_hole(f, p->hole, v, p->match);
    v = p->kind == TT_P_TUPLE ? fold_look(f, v) : NULL;
    for (uint32_t i = 0; i < p->sub_count; i++)
        bind(f, p->subs[i], v && v->kind == CV_PARTS && v->count == p->sub_count ? v->parts[i] : NULL);
}

typedef struct Test { bool never, always; } Test;

/* Only the words `true` and `false` decide what is looked at. */
static Test conditions(Fold *f, const TtCond *conds, uint32_t count) {
    Test t = {false, true};
    for (uint32_t i = 0; i < count; i++) {
        const Cv *v = conds[i].kind == TT_COND_BOOL ? condition(f, conds[i].expr) : value_of(f, conds[i].expr);
        t.never |= conds[i].kind == TT_COND_BOOL && is_word(conds[i].expr, "false");
        t.always &= conds[i].kind == TT_COND_BOOL && is_word(conds[i].expr, "true");
        if (conds[i].kind == TT_COND_PATTERN) bind(f, conds[i].pat, v);
    }
    return t;
}

/* ---- Statements ---- */

static void run_if(Fold *f, const TtStmt *s) {
    const Test t = conditions(f, s->as.if_.conds, s->as.if_.cond_count);
    const uint32_t mark = f->trail.count;
    const bool dead = f->now.dead;
    Outcome paths[2];
    f->now.dead |= t.never;
    if (s->kind == TT_S_IF) run(f, s->as.if_.then_items, s->as.if_.then_count);
    paths[0] = end_path(f, mark, dead, NULL);
    f->now.dead |= t.always;
    run(f, s->as.if_.else_items, s->as.if_.else_count);
    paths[1] = end_path(f, mark, dead, NULL);
    (void)join(f, paths, 2);
}

/* One round stands for all: what it changes is unknown afterwards, and variables from outside are unknown in it. */
static void run_loop(Fold *f, const TtStmt *s) {
    const Around out = f->now;
    const uint32_t mark = f->trail.count, since = f->touched.count;
    Target t = {f->now.targets, s, false, false, false};
    f->now.targets = &t;
    f->now.frame = f->now.loop_floor = ++f->stamp;
    bool ends = true;
    if (s->kind == TT_S_FOR_IN) {
        (void)with_hole(f, s->as.for_in.hole, NULL, s->as.for_in.next);
        bind(f, s->as.for_in.pat, NULL);
        (void)value_of(f, s->as.for_in.where);
        run(f, s->as.for_in.items, s->as.for_in.count);
    } else if (s->kind == TT_S_WHILE) {
        const Test test = conditions(f, s->as.loop.conds, s->as.loop.cond_count);
        f->now.dead |= test.never;
        run(f, s->as.loop.items, s->as.loop.count);
        ends = !test.always;
    } else {
        run(f, s->as.loop.items, s->as.loop.count);
        const bool reaches_test = !f->now.dead || t.again;
        f->now.dead = !reaches_test || out.dead;
        ends = !conditions(f, s->as.loop.conds, s->as.loop.cond_count).always && reaches_test;
    }
    rollback(f, mark);
    f->now.frame = out.frame;
    f->now.loop_floor = out.loop_floor;
    f->now.targets = out.targets;
    f->now.dead = out.dead || !(ends || t.left);
    forget_touched(f, since);
}

/* The paths behind `switch` and `do`: clauses, and the places that `break` left from. */
static void meet(Fold *f, const Target *t, const Outcome *paths, uint32_t count, uint32_t since, bool was_dead) {
    (void)join(f, paths, count);
    f->now.targets = t->up;
    if (!t->left) return;
    f->now.dead = was_dead;
    forget_touched(f, since);
}

static Outcome run_clause(Fold *f, const TtClause *c, const Cv *subject, bool forgets, uint32_t since) {
    const uint32_t mark = f->trail.count;
    const bool dead = f->now.dead;
    if (forgets) forget_touched(f, since);
    for (uint32_t i = 0; i < c->pat_count; i++) {
        bind(f, c->pats[i], c->pat_count == 1 ? subject : NULL);
        if (c->wheres) (void)value_of(f, c->wheres[i]);
    }
    run(f, c->body, c->body_count);
    return end_path(f, mark, dead, NULL);
}

static void run_switch(Fold *f, const TtStmt *s) {
    const uint32_t count = s->as.switch_.clause_count, since = f->touched.count;
    const Cv *subject = value_of(f, s->as.switch_.subject);
    const bool dead = f->now.dead;
    Target t = {f->now.targets, s, false, false, false};
    Outcome *paths = ONE_NEW_N(&f->arena, Outcome, count + 1u);
    f->now.targets = &t;
    for (uint32_t i = 0; i < count; i++) {
        const bool falls_in = t.falls;
        t.falls = false;
        paths[i] = run_clause(f, &s->as.switch_.clauses[i], subject, falls_in, since);
    }
    meet(f, &t, paths, count, since, dead);
}

static void run_do(Fold *f, const TtStmt *s) {
    const uint32_t catches = s->as.do_.catch_count, since = f->touched.count, mark = f->trail.count;
    const bool dead = f->now.dead;
    Target t = {f->now.targets, s, false, false, false};
    f->now.targets = &t;
    run(f, s->as.do_.items, s->as.do_.count);
    if (!catches && !t.left) { f->now.targets = t.up; return; }
    Outcome *paths = ONE_NEW_N(&f->arena, Outcome, catches + 1u);
    paths[0] = end_path(f, mark, dead, NULL);
    for (uint32_t i = 0; i < catches; i++) paths[i + 1] = run_clause(f, &s->as.do_.catches[i], NULL, true, since);
    meet(f, &t, paths, catches + 1u, since, dead);
}

static void jump(Fold *f, const TtStmt *s) {
    Target *t = f->now.targets;
    while (t && s->kind != TT_S_FALLTHROUGH && t->stmt != s->as.target) t = t->up;
    while (t && s->kind == TT_S_FALLTHROUGH && t->stmt->kind != TT_S_SWITCH) t = t->up;
    if (t && !f->now.dead) {
        t->left |= s->kind == TT_S_BREAK;
        t->again |= s->kind == TT_S_CONTINUE;
        t->falls |= s->kind == TT_S_FALLTHROUGH;
    }
    f->now.dead = true;
}

static void leave_with(Fold *f, TtStmt *s) {
    const Cv *v = value_of(f, s->as.expr);
    if (f->now.dead) return;
    if (s->kind == TT_S_YIELD_VALUE) { f->now.yields++; f->now.yielded = v; }
    if (s->kind == TT_S_RETURN) { f->now.returns++; f->now.returned = v; }
    f->now.dead = true;
}

/* The value of a `lazy var` is computed by a function of its own. */
static bool is_lazy(const TtPat *p) { return p && p->kind == TT_P_VAR && (p->decl->flags & DCL_F_LAZY); }

/* Code of its own: what is outside is not known in it, and what it sets there is known no longer once it can have run. */
static void run_apart(Fold *f, TtStmt *const *stmts, uint32_t count, const Dcl *const *params, uint32_t param_count) {
    const Around out = f->now;
    const uint32_t mark = f->trail.count;
    f->now.frame = f->now.floor = f->now.loop_floor = ++f->stamp;
    f->now.targets = NULL;
    f->now.returns = f->now.yields = 0;
    for (uint32_t i = 0; i < param_count; i++) set_var(f, params[i], NULL);
    run(f, stmts, count);
    rollback(f, mark);
    f->now = out;
}

static void run_closure(Fold *f, const TtBody *b) {
    if (b->refused) return;
    for (uint32_t i = 0; i < b->capture_count; i++) (void)value_of(f, b->captures[i].init);
    run_apart(f, b->stmts, b->stmt_count, b->params, b->param_count);
}

static void run_one(Fold *f, TtStmt *s) {
    switch (s->kind) {
    case TT_S_EXPR: case TT_S_YIELD: case TT_S_DISCARD: (void)value_of(f, s->as.expr); break;
    case TT_S_LET_VAR: case TT_S_ASYNC_LET: {
        TtStmt value = {.kind = TT_S_EXPR, .loc = s->loc, .as.expr = s->as.let_var.init};
        const bool lazy = is_lazy(s->as.let_var.pat);
        if (lazy) run_apart(f, (TtStmt *[]){&value}, 1, NULL, 0);
        const Cv *v = lazy ? NULL : value_of(f, value.as.expr);
        bind(f, s->as.let_var.pat, s->kind == TT_S_LET_VAR ? v : NULL);
        break;
    }
    case TT_S_FUNC: {
        const bool dead = f->now.dead;      /* a local function is compiled wherever it stands */
        f->now.dead = false;
        run_closure(f, s->as.func);
        f->now.dead = dead;
        break;
    }
    case TT_S_RETURN: case TT_S_THROW: case TT_S_YIELD_VALUE: leave_with(f, s); break;
    case TT_S_BREAK: case TT_S_CONTINUE: case TT_S_FALLTHROUGH: jump(f, s); break;
    case TT_S_DEFER: run_apart(f, s->as.block.items, s->as.block.count, NULL, 0); break;
    case TT_S_BLOCK: run(f, s->as.block.items, s->as.block.count); break;
    case TT_S_IF: case TT_S_GUARD: run_if(f, s); break;
    case TT_S_FOR_IN: (void)value_of(f, s->as.for_in.make_iterator); run_loop(f, s); break;
    case TT_S_WHILE: case TT_S_REPEAT: run_loop(f, s); break;
    case TT_S_SWITCH: run_switch(f, s); break;
    case TT_S_DO: run_do(f, s); break;
    default: break;
    }
}

static void run(Fold *f, TtStmt *const *stmts, uint32_t count) {
    bool defers = false;
    for (uint32_t i = 0; i < count; i++) {
        run_one(f, stmts[i]);
        defers |= stmts[i]->kind == TT_S_DEFER;
    }
    if (defers) f->epoch++;
}

/* ---- A file ---- */

static void whole_body(Fold *f, const TtBody *b) {
    if (!b || b->refused) return;
    f->now = (Around){0};
    run_closure(f, b);
}

static bool finish(Fold *f, uint32_t mark) {
    arena_free(&f->arena);
    return one_clean_since(f->cx, mark);
}

bool tt_check_numbers(OneCx *cx, const TtFile *file) {
    const uint32_t mark = one_mark(cx);
    Fold f = {.cx = cx};
    arena_init(&f.arena, 64u * 1024u);
    for (uint32_t i = 0; i < file->bodies.count; i++) whole_body(&f, file->bodies.items[i]);
    for (uint32_t i = 0; i < file->globals.count; i++) whole_body(&f, file->globals.items[i].init);
    whole_body(&f, file->main);
    return finish(&f, mark);
}

/* Asked for the few functions of one library that say of themselves that they work with constants. */
bool tt_needs_constant(OneCx *cx, const Dcl *d) {
    for (uint32_t i = 0; i < cx->without_constant.count; i++) if (cx->without_constant.items[i] == d) return false;
    Fold f = {.cx = cx};
    arena_init(&f.arena, 16u * 1024u);
    const bool needs = fold_leads_to_pointer(&f, d);
    arena_free(&f.arena);
    if (!needs) *ONE_PUSH(cx->arena, &cx->without_constant) = d;
    return needs;
}

/* The text goes from one transparent function to the next. In the module of String the only one is the last of them, which
 * has no symbol, so that its body is compiled and says so itself. One without a body can only be called. */
bool tt_may_need_constant(OneCx *cx, const Dcl *d) {
    if (!dcl_is_transparent(d)) return false;
    const Dcl *string = dcl_known(cx, DCL_K_STRING);
    if (!string || dcl_module_of(d) == dcl_module_of(string)) return false;
    SdkImage *image = dcl_sdk_image(cx);
    const Dcl *written = d->kind == DCL_ACCESSOR ? d->parent : d;
    return image && written->image_id && sdk_ast_with_body(image, written->image_id);
}

void tt_find_own_constants(OneCx *cx, const TtBody *body) {
    const uint32_t mark = one_mark(cx);
    uint8_t used[ONE_CAP_COUNT];
    memcpy(used, cx->cap_used, sizeof used);
    Fold f = {.cx = cx, .copy = true};
    arena_init(&f.arena, 16u * 1024u);
    whole_body(&f, body);
    arena_free(&f.arena);
    cx->refusals.count = mark;
    memcpy(cx->cap_used, used, sizeof used);
}

bool tt_check_numbers_in(OneCx *cx, const TtBody *body) {
    const uint32_t mark = one_mark(cx);
    Fold f = {.cx = cx};
    arena_init(&f.arena, 16u * 1024u);
    whole_body(&f, body);
    return finish(&f, mark);
}
