/*
 * lw_literal.c: numbers, Bool, strings and nil.
 *
 * A literal is a call. The library's own types take the Builtin value itself (`_ExpressibleByBuiltin...`). Every other
 * type takes a value of its literal type, which is made that way first: `Meters(5)` from an Int 5. An init of a library
 * type cuts off what does not fit without a word, so numbers are compared with the range of their type here.
 */
#include "lw.h"

#include "number_literal.h"

#include <math.h>
#include <string.h>

/* Proposed for lw.h (REVIEW_BUILDERS.md, P21); these lines go when they are there. */
bool lw_opt_none(LwFn *f, const Ty *lowered, IrValue *into, LwVal *out);
bool lw_call_literal_init(LwFn *f, const Ty *type, DclKnown proto, LwVal *args, uint32_t count, LwWant want, LwVal *out);
bool lw_library_literal(LwFn *f, TtExprKind kind, StrView text, DclKnown type, LwWant want, LwVal *out);

typedef struct Lit {
    TtExprKind kind;
    StrView text;
    bool negative;
    bool settled;                /* it is known to fit */
} Lit;

static bool refuse(LwFn *f, OneWhy why, const char *what) {
    return lw_refuse(f, why, ONE_CAP_BASE, f->b.loc, "%s", what);
}

/* ---- Ranges ---- */

typedef struct Range { DclKnown type; uint8_t bits; bool is_signed; } Range;
static const Range ranges[] = {
    {DCL_K_INT, 64, true}, {DCL_K_INT8, 8, true}, {DCL_K_INT16, 16, true}, {DCL_K_INT32, 32, true}, {DCL_K_INT64, 64, true},
    {DCL_K_UINT, 64, false}, {DCL_K_UINT8, 8, false}, {DCL_K_UINT16, 16, false}, {DCL_K_UINT32, 32, false},
    {DCL_K_UINT64, 64, false}, {DCL_K_INT128, 128, true}, {DCL_K_UINT128, 128, false},
};

/* Whether a number fits into that many bits, 128 at most. */
static bool fits(const Lit *l, uint32_t bits, bool is_signed) {
    NumberWide v;
    if (!number_whole(l->text, &v)) return false;
    if (!is_signed) return (!l->negative || !v) && (bits >= 128 || v >> bits == 0);
    const NumberWide half = (NumberWide)1 << (bits - 1);
    return l->negative ? v <= half : v < half;
}

static bool is_swift_type(const Dcl *d, const char *name) {
    return d && d->parent && d->parent->kind == DCL_MODULE &&
           sv_eq_cstr(d->parent->name, "Swift") && sv_eq_cstr(d->name, name);
}

/* `type` is a library type that takes the Builtin number itself. */
static bool check_range(LwFn *f, const Ty *type, const Lit *l) {
    if (l->kind != TT_E_INT || l->settled) return true;
    const Dcl *d = ty_decl(type);
    for (size_t i = 0; i < sizeof ranges / sizeof *ranges; i++) {
        if (!dcl_is_known(f->cx, d, ranges[i].type)) continue;
        if (fits(l, ranges[i].bits, ranges[i].is_signed)) return true;
        return refuse(f, ONE_WHY_SOURCE, "a number does not fit into its type");
    }
    if (dcl_is_known(f->cx, d, DCL_K_DOUBLE) || is_swift_type(d, "Float16")) {
        double wide;
        if (!number_double(f->cx->arena, l->text, &wide))
            return refuse(f, ONE_WHY_BUG, "a number with wrong digits");
        if (dcl_is_known(f->cx, d, DCL_K_DOUBLE) ? isfinite(wide) : isfinite((double)(_Float16)wide)) return true;
        return refuse(f, ONE_WHY_SOURCE, "a number does not fit into its type");
    }
    if (dcl_is_known(f->cx, d, DCL_K_FLOAT)) {
        float narrow;
        if (!number_float(f->cx->arena, l->text, &narrow))
            return refuse(f, ONE_WHY_BUG, "a number with wrong digits");
        if (isfinite(narrow)) return true;
        return refuse(f, ONE_WHY_SOURCE, "a number does not fit into its type");
    }
    if (is_swift_type(d, "StaticBigInt")) return true;
    if (!ty_is(type, TY_NOMINAL)) return true;              /* generic / dependent type: witness checks at runtime */
    if (fits(l, 64, true) && !l->negative) return true;     /* no other type is smaller */
    return refuse(f, ONE_WHY_UNKNOWN, "it is not known whether a number fits into its type");
}

/* ---- Builtin values ---- */

/* The number in "Int32", "FPIEEE64" and the like; 0: another type. */
static uint32_t width(StrView name, const char *prefix) {
    const size_t skip = strlen(prefix);
    uint32_t bits = 0;
    if (!sv_starts_with_cstr(name, prefix) || name.len == skip || name.len > skip + 5) return 0;
    for (size_t i = skip; i < name.len; i++) {
        if (name.ptr[i] < '0' || name.ptr[i] > '9') return 0;
        bits = bits * 10 + (uint32_t)(name.ptr[i] - '0');
    }
    return bits;
}

static bool builtin_int(LwFn *f, const Lit *l, const Ty *type, IrValue **out) {
    const StrView name = type->as.builtin;
    const uint32_t bits = sv_eq_cstr(name, "Word") ? 64 : width(name, "Int");
    if (!bits && !sv_eq_cstr(name, "IntLiteral")) return refuse(f, ONE_WHY_UNKNOWN, "a number of an unknown Builtin type");
    if (bits > 128) return refuse(f, ONE_WHY_TODO, "a Builtin number with more than 128 bits");
    if (bits && !fits(l, bits, true)) return refuse(f, ONE_WHY_SOURCE, "a number does not fit into its type");
    StrView digits = number_decimal(f->cx->arena, l->text);
    if (l->negative && !sv_eq_cstr(digits, "0")) digits = sv_from_cstr(one_printf(f->cx->arena, "-%s", digits.ptr));
    const IrAttrs at = {.ty = type, .text = digits};
    *out = irb_inst(&f->b, IR_INTEGER_LITERAL_OP, NULL, 0, &at, NULL, 0)->results[0];
    return true;
}

/* A whole number is made a value of the type `whole` directly, and only then what the init takes. A fraction is made
 * what the init takes; that the init may round it again is what the stock compiler does too. */
static bool builtin_float(LwFn *f, const Lit *l, const Ty *type, const Ty *whole, IrValue **out) {
    const uint32_t bits = width(type->as.builtin, "FPIEEE");
    uint64_t pattern = 0;
    double wide;
    float narrow;
    if (!number_double(f->cx->arena, l->text, &wide) || !number_float(f->cx->arena, l->text, &narrow))
        return refuse(f, ONE_WHY_BUG, "a number with wrong digits");
    if (whole && dcl_is_known(f->cx, ty_decl(whole), DCL_K_FLOAT)) wide = narrow;
    else if (whole && is_swift_type(ty_decl(whole), "Float16")) wide = (double)(_Float16)wide;
    else if (whole && !dcl_is_known(f->cx, ty_decl(whole), DCL_K_DOUBLE))
        return refuse(f, ONE_WHY_UNKNOWN, "it is not known how a type rounds a whole number with more than 64 bits");
    if (bits == 64) {
        memcpy(&pattern, &wide, sizeof wide);
    } else if (bits == 32) {
        uint32_t half;
        memcpy(&half, &narrow, sizeof narrow);
        pattern = half;
    } else if (bits == 16) {
        uint16_t h;
        _Float16 f16 = (_Float16)wide;
        memcpy(&h, &f16, sizeof h);
        pattern = h;
    } else {
        return refuse(f, ONE_WHY_TODO, "a floating point literal that is neither 16, 32 nor 64 bits wide");
    }
    if (l->negative) pattern |= (uint64_t)1 << (bits - 1);
    *out = irb_float(&f->b, type, pattern);
    return true;
}

/* The one scalar that the text consists of. */
static bool only_scalar(StrView s, int64_t *out) {
    const unsigned char *p = (const unsigned char *)s.ptr;
    if (!s.len) return false;
    const uint32_t length = p[0] < 0x80 ? 1 : p[0] >> 5 == 6 ? 2 : p[0] >> 4 == 14 ? 3 : p[0] >> 3 == 30 ? 4 : 0;
    if (length != s.len) return false;
    static const unsigned char first[5] = {0, 0x7f, 0x1f, 0x0f, 0x07};
    *out = p[0] & first[length];
    for (uint32_t i = 1; i < length; i++) {
        if (p[i] >> 6 != 2) return false;
        *out = *out << 6 | (p[i] & 0x3f);
    }
    return true;
}

static bool is_ascii(StrView s) {
    for (uint32_t i = 0; i < s.len; i++) if ((unsigned char)s.ptr[i] > 127) return false;
    return true;
}

/* A string is given as pointer, number of bytes and whether all are ASCII; a scalar as its number. */
static bool builtin_text(LwFn *f, const Lit *l, const Ty *type, IrValue **out) {
    const StrView name = type->as.builtin;
    int64_t scalar;
    if (sv_eq_cstr(name, "RawPointer")) *out = irb_string(&f->b, l->text, IR_STR_UTF8);
    else if (sv_eq_cstr(name, "Word")) *out = irb_int(&f->b, type, (int64_t)l->text.len);
    else if (sv_eq_cstr(name, "Int1")) *out = irb_int(&f->b, type, is_ascii(l->text) ? -1 : 0);
    else if (!sv_eq_cstr(name, "Int32")) return refuse(f, ONE_WHY_UNKNOWN, "a string of an unknown Builtin type");
    else if (!only_scalar(l->text, &scalar)) return refuse(f, ONE_WHY_SOURCE, "a Unicode scalar has to be exactly one");
    else *out = irb_int(&f->b, type, scalar);
    return true;
}

/* `whole`: the type that a whole number becomes, if it goes the way of a fraction; else NULL. */
static bool builtin_value(LwFn *f, const Lit *l, const Ty *type, const Ty *whole, IrValue **out) {
    if (!ty_is(type, TY_BUILTIN)) return refuse(f, ONE_WHY_UNKNOWN, "a literal needs a Builtin type");
    switch (l->kind) {
    case TT_E_INT: return builtin_int(f, l, type, out);
    case TT_E_FLOAT: return builtin_float(f, l, type, whole, out);
    case TT_E_STRING: return builtin_text(f, l, type, out);
    case TT_E_BOOL:
        if (!sv_eq_cstr(type->as.builtin, "Int1")) return refuse(f, ONE_WHY_BUG, "true or false of another type");
        *out = irb_int(&f->b, type, sv_eq_cstr(l->text, "true") ? -1 : 0);
        return true;
    default: return refuse(f, ONE_WHY_BUG, "no such literal");
    }
}

/* ---- The init that a literal protocol demands ---- */

static const Dcl *demanded_init(LwFn *f, const Dcl *proto) {
    const DclReq *reqs;
    uint32_t count;
    if (!proto || !dcl_requirements(f->cx, proto, &reqs, &count)) return NULL;
    for (uint32_t i = 0; i < count; i++) {
        if (reqs[i].kind == DCL_REQ_FUNC && reqs[i].decl->kind == DCL_INIT) return reqs[i].decl;
    }
    return NULL;
}

typedef struct Init { const Dcl *decl; const Substs *subs; } Init;

/* The init of the type itself if it is known, else the entry of the witness table. */
static bool find_init(LwFn *f, const Conf *conf, Init *out) {
    const Dcl *req = demanded_init(f, conf->proto);
    if (!req) return refuse(f, ONE_WHY_UNKNOWN, "the init that a literal protocol demands is not known");
    if (conf->kind == CONF_CONCRETE && ty_is(conf->type, TY_NOMINAL)) {
        DclWitness w;
        if (!dcl_witness(f->cx, conf->stated, req, &w) || !w.decl) {
            return refuse(f, ONE_WHY_UNKNOWN, one_printf(f->cx->arena, "the init for a literal is not known: %s", dcl_why(f->cx, req)));
        }
        if (!w.is_default) {
            out->decl = w.decl;
            out->subs = w.subs && conf->subs ? ty_substs_compose(f->cx, w.subs, conf->subs, f->sig) : w.subs;
            return true;
        }
    }
    const GenSig *sig;
    out->decl = req;
    if (!dcl_sig(f->cx, conf->proto, &sig) || !sig || sig->param_count != 1 || sig->conf_count != 1) {
        return refuse(f, ONE_WHY_UNKNOWN, "the signature of a literal protocol is not known");
    }
    out->subs = ty_substs_with(f->cx, sig, &conf->type, &conf);
    return true;
}

/* Calls the init that `proto` demands of `type`. */
bool lw_call_literal_init(LwFn *f, const Ty *type, DclKnown proto, LwVal *args, uint32_t count, LwWant want, LwVal *out) {
    const Dcl *p = dcl_known(f->cx, proto);
    const Conf *conf;
    Init init;
    if (!p || ty_conforms(f->cx, type, p, f->sig, &conf) != TY_YES) {
        return refuse(f, ONE_WHY_UNKNOWN, "the conformance to a literal protocol is not known");
    }
    return find_init(f, conf, &init) && lw_call_decl(f, init.decl, init.subs, args, count, want, out);
}

/* ---- Literals ---- */

/* The conformance by which `type` takes the Builtin value itself. *out NULL: it does not. */
static bool builtin_conformance(LwFn *f, TtExprKind kind, const Ty *type, const Conf **out) {
    static const DclKnown of_int[] = {DCL_K_BUILTIN_INTEGER, DCL_K_COUNT}, of_float[] = {DCL_K_BUILTIN_FLOAT, DCL_K_COUNT};
    static const DclKnown of_bool[] = {DCL_K_BUILTIN_BOOL, DCL_K_COUNT};
    static const DclKnown of_text[] = {DCL_K_BUILTIN_STRING, DCL_K_BUILTIN_CLUSTER, DCL_K_BUILTIN_SCALAR, DCL_K_COUNT};
    const DclKnown *p = kind == TT_E_INT ? of_int : kind == TT_E_FLOAT ? of_float : kind == TT_E_BOOL ? of_bool : of_text;
    *out = NULL;
    for (; *p != DCL_K_COUNT; p++) {
        const Dcl *proto = dcl_known(f->cx, *p);
        if (!proto) return refuse(f, ONE_WHY_UNKNOWN, "a protocol for literals is not there");
        const TyAnswer a = ty_conforms(f->cx, type, proto, f->sig, out);
        if (a == TY_CANNOT_TELL) return refuse(f, ONE_WHY_UNKNOWN, "it is not known whether a type takes Builtin values");
        if (a == TY_YES) return true;
        *out = NULL;
    }
    return true;
}

/* Calls `init` with the Builtin values that its parameters name. */
static bool call_with_builtin(LwFn *f, const Lit *l, const Ty *type, const Ty *whole, Init init, LwWant want, LwVal *out) {
    const Ty *t = dcl_type(f->cx, init.decl);
    if (!ty_is(t, TY_FUNC) || !ty_known(t)) return refuse(f, ONE_WHY_UNKNOWN, "the type of an init for literals is not known");
    if (!check_range(f, type, l)) return false;
    const uint32_t count = t->as.func.param_count;
    LwVal *args = ONE_NEW_N(f->cx->arena, LwVal, count + 1);
    for (uint32_t i = 0; i < count; i++) {
        IrValue *v;
        if (!builtin_value(f, l, t->as.func.params[i].type, whole, &v)) return false;
        args[i] = lw_plain(v);
    }
    return lw_call_decl(f, init.decl, init.subs, args, count, want, out);
}

/* *done false: `type` does not take Builtin values, and nothing was made. */
static bool from_builtin(LwFn *f, const Lit *l, const Ty *type, LwWant want, LwVal *out, bool *done) {
    const Conf *conf;
    Init init;
    *done = false;
    if (!builtin_conformance(f, l->kind, type, &conf)) return false;
    if (!conf) return true;
    *done = true;
    /* The library rounds a number of several words while the program runs, and wrongly; the stock compiler never lets it. */
    if (l->kind == TT_E_INT && ty_is(type, TY_NOMINAL) && !fits(l, 64, true)) {
        const Dcl *proto = dcl_known(f->cx, DCL_K_BUILTIN_FLOAT);
        const Conf *by_float = NULL;
        const TyAnswer a = proto ? ty_conforms(f->cx, type, proto, f->sig, &by_float) : TY_CANNOT_TELL;
        if (a == TY_CANNOT_TELL) return refuse(f, ONE_WHY_UNKNOWN, "it is not known whether a type takes Builtin values");
        if (a == TY_YES) {
            if (!check_range(f, type, l)) return false;
            const Lit number = {TT_E_FLOAT, l->text, l->negative, l->settled};
            return find_init(f, by_float, &init) && call_with_builtin(f, &number, type, type, init, want, out);
        }
    }
    return find_init(f, conf, &init) && call_with_builtin(f, l, type, NULL, init, want, out);
}

/* A literal of a type of the library that no node shows. */
bool lw_library_literal(LwFn *f, TtExprKind kind, StrView text, DclKnown type, LwWant want, LwVal *out) {
    const Dcl *d = dcl_known(f->cx, type);
    const Lit l = {kind, text, false, false};
    bool done;
    if (!d) return refuse(f, ONE_WHY_UNKNOWN, "a type of the library is not there");
    if (!from_builtin(f, &l, ty_nominal(f->cx, d, NULL, 0), want, out, &done)) return false;
    return done || refuse(f, ONE_WHY_UNKNOWN, "a type of the library does not take Builtin values");
}

static bool literal(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    const Lit l = {e->kind, e->as.lit.text, e->as.lit.negative, e->as.lit.settled};
    const Init init = {e->as.lit.init.decl, e->as.lit.init.subs};
    const Ty *raw = e->as.lit.raw;
    IrValue *v;
    bool done;
    if (!e->as.lit.conf) {
        if (!builtin_value(f, &l, e->ty, NULL, &v)) return false;
        *out = lw_plain(v);
        return true;
    }
    if (!from_builtin(f, &l, e->ty, want, out, &done)) return false;
    if (done) return true;
    f->b.loc = e->loc;
    if (!init.decl || !ty_known(raw)) return refuse(f, ONE_WHY_BUG, "a literal without its init or its literal type");
    if (ty_is(raw, TY_BUILTIN)) return call_with_builtin(f, &l, e->ty, NULL, init, want, out);
    LwVal value;
    if (!from_builtin(f, &l, raw, lw_want(LW_OWNED), &value, &done)) return false;
    if (!done) return refuse(f, ONE_WHY_UNKNOWN, "a literal type that does not take Builtin values");
    return lw_call_decl(f, init.decl, init.subs, &value, 1, want, out);
}

bool lw_expr_int(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) { return literal(f, e, want, out); }
bool lw_expr_float(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) { return literal(f, e, want, out); }
bool lw_expr_bool(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) { return literal(f, e, want, out); }
bool lw_expr_string(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) { return literal(f, e, want, out); }

bool lw_expr_nil(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    if (!e->as.lit.conf) {
        if (want.use == LW_IGNORE) return true;
        const Ty *lowered = lw_lowered(f, e->ty, want.pattern);
        return lw_opt_none(f, lowered, want.use == LW_INTO ? want.into : NULL, out);
    }
    LwVal nothing = lw_plain(NULL);
    return lw_call_decl(f, e->as.lit.init.decl, e->as.lit.init.subs, &nothing, 1, want, out);
}
