/*
 * own_decl.c: what may be declared about values that cannot be copied or cannot escape. Every declaration is looked at
 * once, by its facts and not by its spelling: `where T: ~Copyable` and an alias of a noncopyable type count like the
 * plain forms. What is not known is passed over here: whoever needs it refuses for that reason.
 */
#include "own.h"
#include "dcl_in.h"
#include "tl.h"
#include "tt_priv.h"
#include "ty_say.h"

#include <string.h>

typedef struct Own {
    OneCx *cx;
    TtMap types;                       /* type to the last signature in which its arguments were checked */
    bool lifetimes;                    /* the feature with which a function may give a value that cannot escape */
} Own;

#define SV(s) (int)(s).len, (s).ptr

static const struct { DclKnown what; uint32_t flag, inverse; const char *name; } markers[] = {
    {DCL_K_COPYABLE, DCL_F_NONCOPYABLE, TY_NOT_COPYABLE, "Copyable"},
    {DCL_K_ESCAPABLE, DCL_F_NONESCAPABLE, TY_NOT_ESCAPABLE, "Escapable"},
};
enum { MARKERS = sizeof markers / sizeof markers[0] };

TyAnswer own_can(OneCx *cx, const Ty *t, DclKnown what, const GenSig *sig) {
    const Dcl *proto = dcl_known(cx, what);
    const Conf *conf;
    return proto && t ? ty_conforms(cx, t, proto, sig, &conf) : TY_CANNOT_TELL;
}

static bool cannot(const Own *o, const Ty *t, DclKnown what, const GenSig *sig) {
    return own_can(o->cx, t, what, sig) == TY_NO;
}

/* A borrow dependence on a consuming parameter or self is allowed only when its type is Copyable and trivial. */
static bool can_borrow_consuming(const Own *o, const Ty *t, const GenSig *sig) {
    return t && own_can(o->cx, t, DCL_K_COPYABLE, sig) == TY_YES && tl_class(o->cx, t, sig).trivial;
}

/* A pack still occupies one substitution slot. Each of its elements has to meet the parameter's requirements. */
static const Ty *missing_argument(OneCx *cx, const GenSig *sig, const GenParam *param, const Ty *arg, uint32_t *marker) {
    if (param->is_value) return NULL;
    const bool may[MARKERS] = {param->not_copyable, param->not_escapable};
    const bool pack = ty_is(arg, TY_PACK);
    const uint32_t count = pack ? arg->as.pack.count : 1;
    for (uint32_t i = 0; i < count; i++) {
        const Ty *t = pack ? arg->as.pack.elems[i] : arg;
        for (uint32_t m = 0; m < MARKERS; m++) {
            if (may[m] || own_can(cx, t, markers[m].what, sig) != TY_NO) continue;
            *marker = m;
            return t;
        }
    }
    return NULL;
}

const Ty *own_missing(OneCx *cx, const GenSig *sig, const GenParam *param, const Ty *arg, const char **marker) {
    uint32_t m;
    const Ty *missing = missing_argument(cx, sig, param, arg, &m);
    if (missing) *marker = markers[m].name;
    return missing;
}

static const GenSig *sig_of(const Own *o, const Dcl *d) {
    const GenSig *sig;
    return dcl_sig(o->cx, d, &sig) ? sig : NULL;
}

/* ---- Places ---- */

/* The last `c` in front of `at` with only blanks between, for messages that point at a sign the tree does not keep. */
static SrcLoc sign_before(const Own *o, SrcLoc at, char c) {
    if (o->cx->file == ONE_NO_FILE) return at;
    const StrView text = o->cx->module->files[o->cx->file].text;
    uint32_t i = at.offset;
    while (i && i <= text.len && at.col > at.offset - i + 1 && (text.ptr[i - 1] == ' ' || text.ptr[i - 1] == '\t')) i--;
    const uint32_t back = at.offset - i + 1;
    if (!i || i > text.len || text.ptr[i - 1] != c || at.col <= back) return at;
    return (SrcLoc){.offset = at.offset - back, .len = 1, .line = at.line, .col = at.col - back};
}

/* ---- Written types ---- */

/* `~Copyable`: the number in `markers`; MARKERS for anything else. */
static uint32_t suppressed(const AstType *x) {
    x = dcl_plain_type(x);
    const AstType *inner = x && x->kind == TYPE_SUPPRESSED ? dcl_plain_type(x->as.unary.inner) : NULL;
    uint32_t i = inner && inner->kind == TYPE_NAMED ? 0 : MARKERS;
    while (i < MARKERS && !sv_eq_cstr(inner->as.named.name.name, markers[i].name)) i++;
    return i;
}

/* A single name can stand for both inverse requirements. Keep them separate when checking each subject. */
static uint32_t inverses(Own *o, const AstType *x, const Dcl *scope) {
    x = dcl_plain_type(x);
    if (!x) return 0;
    if (x->kind == TYPE_COMPOSITION) {
        uint32_t flags = 0;
        for (uint32_t i = 0; i < x->as.comp.type_count; i++) flags |= inverses(o, x->as.comp.types[i], scope);
        return flags;
    }
    if (x->kind == TYPE_NAMED) {
        const Ty *t = dcl_resolve(o->cx, x, scope);
        return ty_is(t, TY_EXIST) ? t->as.exist.inverses : 0;
    }
    const uint32_t m = suppressed(x);
    return m < MARKERS ? markers[m].inverse : 0;
}

static const char *word_of(const AstType *type) {
    static const char *const words[] = {"inout", "borrowing", "consuming", "__owned", "__shared"};
    for (; type && type->kind == TYPE_ATTRIBUTED; type = type->as.attributed.inner)
        for (size_t i = 0; i < sizeof words / sizeof words[0]; i++)
            if (ast_has_specifier(type, words[i])) return words[i];
    return NULL;
}

/* A protocol asks for Copyable unless it says that it does not. The language's own markers ask for nothing else. */
static bool asks_for(const Dcl *proto, uint32_t marker) {
    return proto->kind == DCL_PROTOCOL && !(proto->flags & (markers[marker].flag | DCL_F_MARKER));
}

/* `P & ~Copyable` */
static void look_at_composition(Own *o, const AstType *x, const Dcl *scope) {
    const uint32_t flags = inverses(o, x, scope);
    for (uint32_t m = 0; m < MARKERS; m++) {
        if (!(flags & markers[m].inverse)) continue;
        for (uint32_t k = 0; k < x->as.comp.type_count; k++) {
            const AstType *other = dcl_plain_type(x->as.comp.types[k]);
            const char *name = markers[m].name;
            if (other->kind != TYPE_NAMED) continue;
            const Dcl *proto = dcl_protocol_of(o->cx, other, scope);
            const Ty *t = proto ? NULL : dcl_resolve(o->cx, other, scope);
            if (proto && (asks_for(proto, m) || dcl_is_known(o->cx, proto, markers[m].what))) {
                own_error(o->cx, sign_before(o, x->as.comp.types[1]->loc, '&'), inverse_conflicts_explicit_composition, name, name);
            } else if (ty_is(t, TY_EXIST) && t->as.exist.any_object) {
                own_error(o->cx, x->as.comp.types[0]->loc, inverse_with_class_constraint, "'AnyObject'", name);
            } else if (ty_is(t, TY_NOMINAL) && dcl_is_reference(t->as.nominal.decl)) {
                const char *cls = one_printf(o->cx->arena, "class requirement '%s'", ty_say(o->cx, t, scope));
                own_error(o->cx, x->as.comp.types[0]->loc, inverse_with_class_constraint, cls, name);
            }
        }
    }
}

static void look_at_written(Own *o, const AstType *x, const Dcl *scope);

static void needs_word(Own *o, const Ty *t, const GenSig *sig, const Dcl *scope, SrcLoc loc) {
    if (cannot(o, t, DCL_K_COPYABLE, sig))
        own_error(o->cx, loc, noncopyable_parameter_requires_ownership, ty_say(o->cx, t, scope));
}

/* A value that cannot escape may only be given back by a function that says what it depends on. */
static void look_at_result_plain(Own *o, const Ty *t, const GenSig *sig, SrcLoc loc, const char *who) {
    if (!cannot(o, t, DCL_K_ESCAPABLE, sig)) return;
    if (!o->lifetimes) own_error(o->cx, loc, lifetime_dependence_feature_required_return, who);
}

/* ---- @_lifetime / @lifetime parsing and declaration validation ---- */

typedef enum LtKind { LT_BORROW = 0, LT_COPY, LT_MUTATE, LT_IMMORTAL, LT_INFER } LtKind;

typedef struct LtSource {
    LtKind kind;
    StrView name;
} LtSource;

typedef struct LtSpec {
    bool has_target;
    StrView target;
    LtSource sources[16];
    uint32_t source_count;
} LtSpec;

static bool is_lifetime_attr_name(StrView name) {
    return sv_eq_cstr(name, "@_lifetime") || sv_eq_cstr(name, "@lifetime");
}

static bool has_lifetime_attr(AstAttrList attrs) {
    for (uint32_t i = 0; i < attrs.count; i++)
        if (is_lifetime_attr_name(attrs.items[i].name)) return true;
    return false;
}

static void skip_lt_ws(StrView *s) {
    while (s->len && (s->ptr[0] == ' ' || s->ptr[0] == '\t' || s->ptr[0] == '\n' || s->ptr[0] == '\r')) {
        s->ptr++;
        s->len--;
    }
}

static StrView next_lt_tok(StrView *s) {
    skip_lt_ws(s);
    if (!s->len) return sv_empty();
    if (s->ptr[0] == ',' || s->ptr[0] == ':' || s->ptr[0] == '&') {
        StrView t = sv_make(s->ptr, 1);
        s->ptr++;
        s->len--;
        return t;
    }
    if (s->ptr[0] == '`') {
        s->ptr++;
        s->len--;
        uint32_t n = 0;
        while (n < s->len && s->ptr[n] != '`') n++;
        StrView t = sv_make(s->ptr, n);
        s->ptr += n + (n < s->len ? 1u : 0u);
        s->len -= n + (n < s->len ? 1u : 0u);
        return t;
    }
    uint32_t n = 0;
    while (n < s->len && !strchr(" \t\n\r(),:&`", s->ptr[n])) n++;
    if (!n) {
        s->ptr++;
        s->len--;
        return next_lt_tok(s);
    }
    StrView t = sv_make(s->ptr, n);
    s->ptr += n;
    s->len -= n;
    return t;
}

static bool parse_lifetime_attr(const AstAttr *a, LtSpec *out) {
    *out = (LtSpec){0};
    StrView s = a->raw_args;
    skip_lt_ws(&s);
    if (s.len && s.ptr[0] == '(') { s.ptr++; s.len--; }
    while (s.len && (s.ptr[s.len - 1] == ' ' || s.ptr[s.len - 1] == '\t' || s.ptr[s.len - 1] == '\n' || s.ptr[s.len - 1] == '\r')) s.len--;
    if (s.len && s.ptr[s.len - 1] == ')') s.len--;

    StrView probe = s;
    StrView first = next_lt_tok(&probe);
    StrView second = next_lt_tok(&probe);
    if (first.len && sv_eq_cstr(second, ":")) {
        out->has_target = true;
        out->target = first;
        s = probe;
    }

    while (s.len && out->source_count < 16) {
        StrView tok = next_lt_tok(&s);
        if (!tok.len) break;
        if (sv_eq_cstr(tok, ",")) continue;
        LtSource src = {0};
        if (sv_eq_cstr(tok, "&")) {
            src.kind = LT_MUTATE;
            src.name = next_lt_tok(&s);
        } else if (sv_eq_cstr(tok, "immortal")) {
            src.kind = LT_IMMORTAL;
        } else if (sv_eq_cstr(tok, "borrow") || sv_eq_cstr(tok, "copy")) {
            StrView peek = s;
            StrView after = next_lt_tok(&peek);
            if (after.len && !sv_eq_cstr(after, ",")) {
                src.kind = sv_eq_cstr(tok, "borrow") ? LT_BORROW : LT_COPY;
                src.name = after;
                s = peek;
            } else {
                src.kind = LT_INFER;
                src.name = tok;
            }
        } else {
            src.kind = LT_INFER;
            src.name = tok;
        }
        out->sources[out->source_count++] = src;
        StrView sep = next_lt_tok(&s);
        if (!sep.len) break;
        if (!sv_eq_cstr(sep, ",")) return false;
    }
    return out->source_count > 0;
}

static void reject_lifetime_on_decl(Own *o, AstAttrList attrs) {
    if (!o->lifetimes) return;
    for (uint32_t i = 0; i < attrs.count; i++) {
        const AstAttr *a = &attrs.items[i];
        if (is_lifetime_attr_name(a->name))
            one_refuse(o->cx, ONE_CHECK, ONE_WHY_SOURCE, ONE_CAP_OWNERSHIP, a->loc,
                       "'%.*s' attribute cannot be applied to this declaration", SV(a->name));
    }
}

static bool find_lt_param(StrView name, const AstParam *written, uint32_t wcount, const DclParam *params, uint32_t pcount,
                          uint32_t *index) {
    for (uint32_t i = 0; i < pcount; i++) {
        if (sv_eq(params[i].name, name) || (written && i < wcount && sv_eq(written[i].name.name, name))) {
            *index = i;
            return true;
        }
    }
    return false;
}

static const char *own_word(TyOwn own) {
    switch (own) {
    case TY_OWN_CONSUMING: return "consuming";
    case TY_OWN_INOUT: return "inout";
    default: return "borrowing";
    }
}

typedef struct CallableCtx {
    const Dcl *decl;
    const GenSig *sig;
    const AstParam *written;
    uint32_t written_count;
    const DclParam *params;
    uint32_t param_count;
    bool has_self;
    bool self_mutating;
    bool self_consuming;
    bool is_init;
    const Ty *self_type;
    const Ty *result_type;
} CallableCtx;

static void check_lt_attrs(Own *o, const CallableCtx *c, AstAttrList attrs, bool *has_result_dep) {
    bool seen_result = false, seen_self = false;
    uint64_t seen_params = 0;
    for (uint32_t i = 0; i < attrs.count; i++) {
        const AstAttr *a = &attrs.items[i];
        if (!is_lifetime_attr_name(a->name)) continue;
        if (!o->lifetimes) continue;
        LtSpec spec;
        if (!parse_lifetime_attr(a, &spec)) {
            one_refuse(o->cx, ONE_CHECK, ONE_WHY_SOURCE, ONE_CAP_OWNERSHIP, a->loc,
                       "invalid lifetime dependence specifier in '%.*s'", SV(a->name));
            continue;
        }
        /* Validate target */
        if (!spec.has_target) {
            if (seen_result)
                one_refuse(o->cx, ONE_CHECK, ONE_WHY_SOURCE, ONE_CAP_OWNERSHIP, a->loc,
                           "invalid duplicate target lifetime dependencies on function");
            seen_result = true;
            if (has_result_dep) *has_result_dep = true;
            if (c->result_type && own_can(o->cx, c->result_type, DCL_K_ESCAPABLE, c->sig) == TY_YES)
                one_refuse(o->cx, ONE_CHECK, ONE_WHY_SOURCE, ONE_CAP_OWNERSHIP, a->loc,
                           "invalid lifetime dependence on an Escapable result");
        } else if (sv_eq_cstr(spec.target, "self")) {
            if (!c->has_self || c->is_init) {
                one_refuse(o->cx, ONE_CHECK, ONE_WHY_SOURCE, ONE_CAP_OWNERSHIP, a->loc,
                           "invalid lifetime dependence specifier on non-existent self");
            } else {
                if (seen_self)
                    one_refuse(o->cx, ONE_CHECK, ONE_WHY_SOURCE, ONE_CAP_OWNERSHIP, a->loc,
                               "invalid duplicate target lifetime dependencies on function");
                seen_self = true;
                if (!c->self_mutating)
                    one_refuse(o->cx, ONE_CHECK, ONE_WHY_SOURCE, ONE_CAP_OWNERSHIP, a->loc,
                               "lifetime-dependent parameter 'self' must be 'inout'");
                else if (c->self_type && own_can(o->cx, c->self_type, DCL_K_ESCAPABLE, c->sig) == TY_YES)
                    one_refuse(o->cx, ONE_CHECK, ONE_WHY_SOURCE, ONE_CAP_OWNERSHIP, a->loc,
                               "invalid lifetime dependence on an Escapable target");
            }
        } else {
            uint32_t pi = 0;
            if (!find_lt_param(spec.target, c->written, c->written_count, c->params, c->param_count, &pi)) {
                one_refuse(o->cx, ONE_CHECK, ONE_WHY_SOURCE, ONE_CAP_OWNERSHIP, a->loc,
                           "invalid parameter name specified '%.*s'", SV(spec.target));
            } else {
                if (pi < 64 && (seen_params & (1ULL << pi)))
                    one_refuse(o->cx, ONE_CHECK, ONE_WHY_SOURCE, ONE_CAP_OWNERSHIP, a->loc,
                               "invalid duplicate target lifetime dependencies on function");
                if (pi < 64) seen_params |= 1ULL << pi;
                if (c->params[pi].own != TY_OWN_INOUT) {
                    const SrcLoc ploc = c->written && pi < c->written_count && c->written[pi].name.loc.line
                                            ? c->written[pi].name.loc : a->loc;
                    one_refuse(o->cx, ONE_CHECK, ONE_WHY_SOURCE, ONE_CAP_OWNERSHIP, ploc,
                               "lifetime-dependent parameter '%.*s' must be 'inout'", SV(spec.target));
                } else if (own_can(o->cx, c->params[pi].type, DCL_K_ESCAPABLE, c->sig) == TY_YES) {
                    const SrcLoc ploc = c->written && pi < c->written_count && c->written[pi].name.loc.line
                                            ? c->written[pi].name.loc : a->loc;
                    one_refuse(o->cx, ONE_CHECK, ONE_WHY_SOURCE, ONE_CAP_OWNERSHIP, ploc,
                               "invalid lifetime dependence on an Escapable target");
                }
            }
        }

        /* Validate sources */
        bool has_immortal = false;
        for (uint32_t s = 0; s < spec.source_count; s++) has_immortal |= spec.sources[s].kind == LT_IMMORTAL;
        if (has_immortal && spec.source_count > 1) {
            one_refuse(o->cx, ONE_CHECK, ONE_WHY_SOURCE, ONE_CAP_OWNERSHIP, a->loc,
                       "cannot specify any other dependence source along with immortal");
            continue;
        }
        for (uint32_t s = 0; s < spec.source_count; s++) {
            const LtSource *src = &spec.sources[s];
            if (src->kind == LT_IMMORTAL) continue;
            const Ty *src_ty = NULL;
            TyOwn src_own = TY_OWN_BORROWING;
            if (sv_eq_cstr(src->name, "self")) {
                if (!c->has_self || c->is_init) {
                    one_refuse(o->cx, ONE_CHECK, ONE_WHY_SOURCE, ONE_CAP_OWNERSHIP, a->loc,
                               "invalid lifetime dependence specifier on non-existent self");
                    continue;
                }
                src_ty = c->self_type;
                src_own = c->self_mutating ? TY_OWN_INOUT : c->self_consuming ? TY_OWN_CONSUMING : TY_OWN_BORROWING;
            } else {
                uint32_t pi = 0;
                if (!find_lt_param(src->name, c->written, c->written_count, c->params, c->param_count, &pi)) {
                    one_refuse(o->cx, ONE_CHECK, ONE_WHY_SOURCE, ONE_CAP_OWNERSHIP, a->loc,
                               "invalid parameter name specified '%.*s'", SV(src->name));
                    continue;
                }
                src_ty = c->params[pi].type;
                src_own = c->params[pi].own;
                if (src_own == TY_OWN_DEFAULT) src_own = c->is_init ? TY_OWN_CONSUMING : TY_OWN_BORROWING;
            }
            const TyAnswer escapable = src_ty ? own_can(o->cx, src_ty, DCL_K_ESCAPABLE, c->sig) : TY_CANNOT_TELL;
            if (src->kind == LT_COPY && escapable == TY_YES)
                one_refuse(o->cx, ONE_CHECK, ONE_WHY_SOURCE, ONE_CAP_OWNERSHIP, a->loc,
                           "cannot copy the lifetime of an Escapable type");
            else if (src->kind == LT_BORROW && src_own == TY_OWN_CONSUMING && !can_borrow_consuming(o, src_ty, c->sig))
                one_refuse(o->cx, ONE_CHECK, ONE_WHY_SOURCE, ONE_CAP_OWNERSHIP, a->loc,
                           "invalid use of borrow dependence with consuming ownership");
            else if (src->kind == LT_MUTATE && src_own != TY_OWN_INOUT)
                one_refuse(o->cx, ONE_CHECK, ONE_WHY_SOURCE, ONE_CAP_OWNERSHIP, a->loc,
                           "invalid use of & dependence with %s ownership", own_word(src_own));
            else if (src->kind == LT_INFER && escapable == TY_YES && src_own == TY_OWN_CONSUMING &&
                     !can_borrow_consuming(o, src_ty, c->sig))
                one_refuse(o->cx, ONE_CHECK, ONE_WHY_SOURCE, ONE_CAP_OWNERSHIP, a->loc,
                           "invalid use of borrow dependence with consuming ownership");
        }
    }
}

/* Check a ~Escapable return when Lifetimes is enabled and no explicit @_lifetime targets the result. */
static void check_inferred_return(Own *o, const CallableCtx *c, SrcLoc loc, const char *who) {
    if (!c->result_type || !cannot(o, c->result_type, DCL_K_ESCAPABLE, c->sig)) return;
    if (!o->lifetimes) {
        own_error(o->cx, loc, lifetime_dependence_feature_required_return, who);
        return;
    }
    if (c->is_init) {
        if (!c->param_count) {
            one_refuse(o->cx, ONE_CHECK, ONE_WHY_SOURCE, ONE_CAP_OWNERSHIP, loc,
                       "%s with a ~Escapable result needs a parameter to depend on", who);
        } else if (c->param_count > 1) {
            one_refuse(o->cx, ONE_CHECK, ONE_WHY_SOURCE, ONE_CAP_OWNERSHIP, loc,
                       "%s with a ~Escapable result requires '@_lifetime(...)'", who);
        } else if (cannot(o, c->params[0].type, DCL_K_ESCAPABLE, c->sig)) {
            one_refuse(o->cx, ONE_CHECK, ONE_WHY_SOURCE, ONE_CAP_OWNERSHIP, loc,
                       "cannot infer the lifetime dependence scope on %s with a ~Escapable parameter", who);
        } else {
            const TyOwn own = c->params[0].own == TY_OWN_DEFAULT ? TY_OWN_CONSUMING : c->params[0].own;
            if (own == TY_OWN_CONSUMING && !can_borrow_consuming(o, c->params[0].type, c->sig))
                one_refuse(o->cx, ONE_CHECK, ONE_WHY_SOURCE, ONE_CAP_OWNERSHIP, loc,
                           "invalid use of borrow dependence with consuming ownership");
        }
        return;
    }
    if (c->has_self) {
        if (c->param_count > 0) {
            one_refuse(o->cx, ONE_CHECK, ONE_WHY_SOURCE, ONE_CAP_OWNERSHIP, loc,
                       "%s with a ~Escapable result requires '@_lifetime(...)'", who);
        } else if (c->self_type && cannot(o, c->self_type, DCL_K_ESCAPABLE, c->sig)) {
            one_refuse(o->cx, ONE_CHECK, ONE_WHY_SOURCE, ONE_CAP_OWNERSHIP, loc,
                       "cannot infer the lifetime dependence scope on %s with a ~Escapable parameter", who);
        }
        return;
    }
    /* Free or static function */
    if (!c->param_count) {
        one_refuse(o->cx, ONE_CHECK, ONE_WHY_SOURCE, ONE_CAP_OWNERSHIP, loc,
                   "%s with a ~Escapable result needs a parameter to depend on", who);
        return;
    }
    bool any_nonescapable = false;
    for (uint32_t i = 0; i < c->param_count; i++)
        any_nonescapable |= cannot(o, c->params[i].type, DCL_K_ESCAPABLE, c->sig);
    if (any_nonescapable) return;
    if (c->param_count > 1) {
        one_refuse(o->cx, ONE_CHECK, ONE_WHY_SOURCE, ONE_CAP_OWNERSHIP, loc,
                   "%s with a ~Escapable result requires '@_lifetime(...)'", who);
    } else if (c->params[0].own == TY_OWN_CONSUMING && !can_borrow_consuming(o, c->params[0].type, c->sig)) {
        one_refuse(o->cx, ONE_CHECK, ONE_WHY_SOURCE, ONE_CAP_OWNERSHIP, loc,
                   "invalid use of borrow dependence with consuming ownership");
    }
}

static bool is_plain(const AstType *x) {
    x = dcl_plain_type(x);
    return x && x->kind != TYPE_FUNC && x->kind != TYPE_TUPLE;
}

static void look_at_arguments(Own *o, const Ty *t, const GenSig *sig, const Dcl *scope, SrcLoc loc);

static void look_at_function_type(Own *o, const AstType *x, const Dcl *scope) {
    const GenSig *sig = sig_of(o, scope);
    for (uint32_t i = 0; i < x->as.func.param_count; i++) {
        const AstType *p = x->as.func.params[i];
        look_at_written(o, p, scope);
        if (!is_plain(p)) continue;
        const Ty *t = dcl_resolve(o->cx, p, scope);
        look_at_arguments(o, t, sig, scope, p->loc);
        if (!word_of(p)) needs_word(o, t, sig, scope, p->loc);
    }
    const AstType *result = x->as.func.ret_type;
    look_at_written(o, result, scope);
    if (is_plain(result)) {
        const Ty *t = dcl_resolve(o->cx, result, scope);
        look_at_arguments(o, t, sig, scope, result->loc);
        if (cannot(o, t, DCL_K_ESCAPABLE, sig)) {
            if (!o->lifetimes) own_error(o->cx, result->loc, lifetime_dependence_feature_required_return, "a function");
            else if (!x->as.func.param_count)
                one_refuse(o->cx, ONE_CHECK, ONE_WHY_SOURCE, ONE_CAP_OWNERSHIP, result->loc,
                           "a function with a ~Escapable result needs a parameter to depend on");
        }
    }
}

static void look_at_tuple(Own *o, const AstType *x, const Dcl *scope) {
    const GenSig *sig = sig_of(o, scope);
    for (uint32_t i = 0; i < x->as.tuple.elem_count; i++) {
        const AstType *e = x->as.tuple.elems[i].type;
        look_at_written(o, e, scope);
        if (x->as.tuple.elem_count < 2 || !is_plain(e)) continue;
        const Ty *t = dcl_resolve(o->cx, e, scope);
        look_at_arguments(o, t, sig, scope, e->loc);
        if (cannot(o, t, DCL_K_COPYABLE, sig))
            own_error(o->cx, e->loc, tuple_move_only_not_supported, ty_say(o->cx, t, scope));
    }
}

static void look_at_written(Own *o, const AstType *x, const Dcl *scope) {
    if (!x) return;
    switch (x->kind) {
    case TYPE_NAMED:
        look_at_written(o, x->as.named.base, scope);
        for (uint32_t i = 0; i < x->as.named.generic_arg_count; i++) look_at_written(o, x->as.named.generic_args[i], scope);
        break;
    case TYPE_OPTIONAL: case TYPE_IUO: case TYPE_ARRAY: case TYPE_OPAQUE: case TYPE_EXISTENTIAL:
        look_at_written(o, x->as.unary.inner, scope);
        break;
    case TYPE_DICT:
        look_at_written(o, x->as.dict.key, scope);
        look_at_written(o, x->as.dict.value, scope);
        break;
    case TYPE_INLINE_ARRAY: look_at_written(o, x->as.inline_array.elem_type, scope); break;
    case TYPE_ATTRIBUTED:
        if (o->lifetimes && has_lifetime_attr(x->as.attributed.attrs)) {
            const AstType *inner = dcl_plain_type(x->as.attributed.inner);
            if (!inner || inner->kind != TYPE_FUNC) {
                reject_lifetime_on_decl(o, x->as.attributed.attrs);
            } else {
                const Ty *rt = dcl_resolve(o->cx, inner->as.func.ret_type, scope);
                if (rt && own_can(o->cx, rt, DCL_K_ESCAPABLE, sig_of(o, scope)) == TY_YES) {
                    for (uint32_t i = 0; i < x->as.attributed.attrs.count; i++) {
                        if (is_lifetime_attr_name(x->as.attributed.attrs.items[i].name))
                            one_refuse(o->cx, ONE_CHECK, ONE_WHY_SOURCE, ONE_CAP_OWNERSHIP,
                                       x->as.attributed.attrs.items[i].loc,
                                       "invalid lifetime dependence on an Escapable result");
                    }
                }
            }
        }
        look_at_written(o, x->as.attributed.inner, scope);
        break;
    case TYPE_TUPLE: look_at_tuple(o, x, scope); break;
    case TYPE_FUNC: look_at_function_type(o, x, scope); break;
    case TYPE_COMPOSITION:
        look_at_composition(o, x, scope);
        for (uint32_t i = 0; i < x->as.comp.type_count; i++) look_at_written(o, x->as.comp.types[i], scope);
        break;
    default: break;
    }
}

/* ---- Types as they are meant ---- */

/* The same interned Box<T> can stand in two functions where T has different constraints. */
static bool enter(Own *o, const Ty *t, const GenSig *sig) {
    void **last = tt_map_at(&o->types, t);
    void *key = sig && ty_is_dependent(t) ? (void *)(uintptr_t)sig : o;
    if (*last == key) return false;
    *last = key;
    return true;
}

/* A declaration can contradict an inverse it introduces. With a concrete argument or a parameter of an outer
 * declaration, the error belongs to the use instead. */
static bool conflicts_here(Own *o, const Ty *arg, const GenSig *sig, const Dcl *scope, uint32_t marker) {
    AstGenericClause clause;
    AstWhereClause where;
    if (!ty_is(arg, TY_PARAM) || !sig || arg->as.param.depth + 1 != sig->depth_count ||
        !dcl_own_generics(scope, &clause, &where) || arg->as.param.index >= clause.param_count) return false;
    const AstGenericParam *p = &clause.params[arg->as.param.index];
    const char *name = markers[marker].name;
    const uint32_t bit = markers[marker].inverse;
    bool reported = false;
    if (inverses(o, p->constraint, scope) & bit) {
        own_error(o->cx, p->constraint->loc, inverse_generic_but_also_conforms, ty_say(o->cx, arg, scope), name, name);
        reported = true;
    }
    for (uint32_t i = 0; i < where.req_count; i++) {
        const AstGenericReq *r = &where.reqs[i];
        if (r->kind != REQ_CONFORM || !(inverses(o, r->rhs, scope) & bit) || dcl_resolve(o->cx, r->lhs, scope) != arg) continue;
        own_error(o->cx, sign_before(o, r->rhs->loc, ':'), inverse_generic_but_also_conforms, ty_say(o->cx, arg, scope), name, name);
        reported = true;
    }
    return reported;
}

/* `[T]` and `Box<T>` where the parameter has to be copyable and T is not. */
static void look_at_arguments(Own *o, const Ty *t, const GenSig *sig, const Dcl *scope, SrcLoc loc) {
    if (!ty_known(t)) return;
    if (t->kind != TY_TUPLE && t->kind != TY_METATYPE && t->kind != TY_FUNC && t->kind != TY_PACK &&
        t->kind != TY_PACK_EXPANSION && !(t->kind == TY_NOMINAL && t->as.nominal.arg_count)) return;
    if (!enter(o, t, sig)) return;
    if (t->kind == TY_TUPLE) {
        for (uint32_t i = 0; i < t->as.tuple.count; i++) look_at_arguments(o, t->as.tuple.elems[i].type, sig, scope, loc);
    } else if (t->kind == TY_FUNC) {
        for (uint32_t i = 0; i < t->as.func.param_count; i++)
            look_at_arguments(o, t->as.func.params[i].type, sig, scope, loc);
        look_at_arguments(o, t->as.func.result, sig, scope, loc);
        if (t->as.func.thrown) look_at_arguments(o, t->as.func.thrown, sig, scope, loc);
    } else if (t->kind == TY_METATYPE || t->kind == TY_PACK_EXPANSION) {
        look_at_arguments(o, t->as.inner, sig, scope, loc);
    } else if (t->kind == TY_PACK) {
        for (uint32_t i = 0; i < t->as.pack.count; i++) look_at_arguments(o, t->as.pack.elems[i], sig, scope, loc);
    }
    if (t->kind != TY_NOMINAL || !t->as.nominal.arg_count) return;
    const GenSig *of = sig_of(o, t->as.nominal.decl);
    for (uint32_t i = 0; of && i < t->as.nominal.arg_count && i < of->param_count; i++) {
        if (of->params[i].is_value) continue;
        const Ty *arg = t->as.nominal.args[i];
        uint32_t marker;
        const Ty *missing = missing_argument(o->cx, sig, &of->params[i], arg, &marker);
        if (missing && !conflicts_here(o, missing, sig, scope, marker))
            own_error(o->cx, loc, type_does_not_conform, ty_say(o->cx, missing, scope), markers[marker].name);
        look_at_arguments(o, arg, sig, scope, loc);
    }
}

/* ---- Functions ---- */

static bool lives_in_a_value(const Dcl *member) {
    return member->parent && member->parent->kind != DCL_MODULE && !(member->flags & DCL_F_STATIC) && !dcl_is_local(member);
}

static const char *who_gives(const Dcl *func) {
    if (func->kind == DCL_INIT) return "an initializer";
    if (!lives_in_a_value(func)) return "a function";
    return func->flags & DCL_F_MUTATING ? "a mutating method" : "a method";
}

static void look_at_param(Own *o, const Dcl *func, const AstParam *a, const DclParam *p, const GenSig *sig) {
    const char *word = word_of(a->type);
    look_at_written(o, a->type, func);
    look_at_arguments(o, p->type, sig, func, a->type->loc);
    if (func->kind == DCL_SUBSCRIPT) {
        if (word) own_error(o->cx, a->type->loc, attr_only_valid_on_func_or_init_params, word);
        else if (cannot(o, p->type, DCL_K_COPYABLE, sig))
            own_error_plain(o->cx, dcl_plain_type(a->type)->loc, noncopyable_parameter_subscript_unsupported);
        return;
    }
    if (word && a->is_variadic) own_error(o->cx, a->type->loc, attr_not_on_variadic_parameters, word);
    else if (!word) needs_word(o, p->type, sig, func, dcl_plain_type(a->type)->loc);
    if (p->own == TY_OWN_INOUT && a->default_val) {
        const StrView name = a->name.name.len ? a->name.name : a->label;
        own_error(o->cx, a->default_val->loc, cannot_provide_default_value_inout, SV(name));
    }
    if (p->own == TY_OWN_CONSUMING && ty_is(p->type, TY_FUNC) && !p->type->as.func.escaping)
        own_error(o->cx, a->type->loc, ownership_specifier_nonescaping_closure, word ? word : "consuming");
}

static void look_at_generics(Own *o, const Dcl *d);

static void look_at_function(Own *o, const Dcl *d) {
    const AstParam *written = NULL;
    const DclParam *params = NULL;
    uint32_t count = 0, known = 0;
    const GenSig *sig = sig_of(o, d);
    look_at_generics(o, d);
    if (dcl_param_list(d, &written, &count) && dcl_params(o->cx, d, &params, &known) && known == count) {
        for (uint32_t i = 0; i < count; i++) {
            if (written[i].type) look_at_param(o, d, &written[i], &params[i], sig);
            reject_lifetime_on_decl(o, written[i].attrs);
        }
    }
    const uint64_t mods = d->kind == DCL_FUNC ? dcl_mods(d) : 0;
    const char *lends = mods & MOD_CONSUMING ? "consuming" : mods & MOD_BORROWING ? "borrowing" : NULL;
    if (lends && (mods & MOD_MUTATING)) own_error(o->cx, d->ast->loc, functions_mutating_and_not, "mutating", lends);
    const Ty *type = dcl_type(o->cx, d);
    const Dcl *owner = lives_in_a_value(d) ? dcl_nominal(o->cx, d) : NULL;
    const Ty *self_ty = owner ? dcl_self_type(o->cx, owner) : NULL;
    if (d->kind == DCL_SUBSCRIPT) {
        const Ty *res = ty_is(type, TY_FUNC) ? type->as.func.result : NULL;
        const CallableCtx ctx = {
            .decl = d, .sig = sig, .written = written, .written_count = count, .params = params, .param_count = known,
            .has_self = owner != NULL, .self_mutating = (d->flags & DCL_F_MUTATING) != 0,
            .self_consuming = (d->flags & DCL_F_CONSUMING) != 0, .is_init = false, .self_type = self_ty, .result_type = res,
        };
        if (d->ast) check_lt_attrs(o, &ctx, d->ast->attrs, NULL);
        return;                 /* its accessors give the value */
    }
    if (!ty_is(type, TY_FUNC)) return;
    const AstType *result = dcl_result_ast(d);
    look_at_written(o, result, d);
    look_at_arguments(o, type->as.func.result, sig, d, result ? result->loc : d->loc);
    const Ty *res = d->kind == DCL_INIT && owner ? self_ty : type->as.func.result;
    const CallableCtx ctx = {
        .decl = d, .sig = sig, .written = written, .written_count = count, .params = params, .param_count = known,
        .has_self = owner != NULL, .self_mutating = (d->flags & DCL_F_MUTATING) != 0,
        .self_consuming = (d->flags & DCL_F_CONSUMING) != 0, .is_init = d->kind == DCL_INIT,
        .self_type = self_ty, .result_type = res,
    };
    bool has_result_dep = false;
    if (d->ast) check_lt_attrs(o, &ctx, d->ast->attrs, &has_result_dep);
    if (!has_result_dep) check_inferred_return(o, &ctx, result ? result->loc : d->loc, who_gives(d));
}

/* ---- Variables ---- */

static bool computes(const Dcl *d) {
    DclAcc acc;
    const AstAccessor *accs;
    uint32_t count;
    if (!dcl_storage_ast(d, &accs, &count, NULL, NULL)) return false;
    for (uint32_t i = 0; i < count; i++)
        if (!dcl_acc_of_word(accs[i].kind, &acc) || (acc != DCL_WILL_SET && acc != DCL_DID_SET)) return true;
    return false;
}

static void look_at_accessors(Own *o, const Dcl *d, const Ty *value, const GenSig *sig) {
    const AstAccessor *accs;
    uint32_t count;
    bool reads = false, sets = false;
    if (!dcl_storage_ast(d, &accs, &count, NULL, NULL)) return;
    const bool solid = !cannot(o, value, DCL_K_COPYABLE, sig);
    const Dcl *owner = lives_in_a_value(d) ? dcl_nominal(o->cx, d) : NULL;
    const Ty *self_ty = owner ? dcl_self_type(o->cx, owner) : NULL;
    const AstParam *written = NULL;
    const DclParam *params = NULL;
    uint32_t wcount = 0, pcount = 0;
    if (d->kind == DCL_SUBSCRIPT) {
        if (!dcl_param_list(d, &written, &wcount)) written = NULL, wcount = 0;
        if (!dcl_params(o->cx, d, &params, &pcount)) params = NULL, pcount = 0;
    }
    const bool decl_has_lt = d->kind == DCL_SUBSCRIPT && d->ast && has_lifetime_attr(d->ast->attrs);
    for (uint32_t i = 0; i < count; i++) {
        DclAcc acc;
        if (!dcl_acc_of_word(accs[i].kind, &acc)) continue;
        const SrcLoc loc = accs[i].loc.line ? accs[i].loc : d->loc;
        reads |= acc == DCL_READ || acc == DCL_BORROW;
        sets |= acc == DCL_SET;
        if (!solid && acc == DCL_GET && (accs[i].is_async || accs[i].is_throws))
            own_error(o->cx, loc, noncopyable_effectful_getter, "getter");
        const Dcl *getter = acc == DCL_GET || acc == DCL_READ || acc == DCL_BORROW ? dcl_accessor(o->cx, d, acc) : NULL;
        const bool is_mut = getter ? (getter->flags & DCL_F_MUTATING) != 0 :
                                     (acc == DCL_SET || acc == DCL_MODIFY || acc == DCL_MUTATE);
        const bool is_reader = acc == DCL_GET || acc == DCL_READ || acc == DCL_BORROW;
        const CallableCtx ctx = {
            .decl = getter ? getter : d, .sig = sig, .written = written, .written_count = wcount,
            .params = params, .param_count = pcount, .has_self = owner != NULL,
            .self_mutating = is_mut, .self_consuming = getter && (getter->flags & DCL_F_CONSUMING),
            .is_init = false, .self_type = self_ty, .result_type = is_reader ? value : NULL,
        };
        bool has_result_dep = decl_has_lt;
        check_lt_attrs(o, &ctx, accs[i].attrs, &has_result_dep);
        if (is_reader && !has_result_dep)
            check_inferred_return(o, &ctx, loc, !owner ? "a function" : is_mut ? "a mutating method" : "a method");
        if (acc == DCL_READ && !has_result_dep && !o->lifetimes)
            look_at_result_plain(o, value, sig, d->loc, "the 'get' accessor");
    }
    if (!solid && reads && sets)
        own_error(o->cx, d->loc, noncopyable_cannot_have_read_set_accessor, d->kind == DCL_VAR ? "variable" : "subscript");
}

static void look_at_variable(Own *o, const Dcl *d) {
    const AstType *written = NULL;
    if (!d->ast) return;
    if (d->kind == DCL_VAR) {
        reject_lifetime_on_decl(o, d->ast->attrs);
        uint32_t binding;
        if ((d->ast->kind != DECL_VAR && d->ast->kind != DECL_LET) || !dcl_name_at(d->ast, d->sub, &binding, NULL)) return;
        written = d->ast->as.var_decl.bindings[binding].type;
        if (!written && dcl_is_in_code(d)) return;  /* the initializer itself carries the arguments */
    }
    const GenSig *sig = sig_of(o, d);
    const Ty *type = dcl_type(o->cx, d);
    if (!ty_known(type)) return;
    if (d->kind == DCL_SUBSCRIPT) {
        look_at_function(o, d);
        written = dcl_result_ast(d);
        if (!ty_is(type, TY_FUNC)) return;
        type = type->as.func.result;
    }
    look_at_written(o, written, d);
    look_at_arguments(o, type, sig, d, written ? written->loc : d->loc);
    if (d->kind == DCL_SUBSCRIPT || computes(d)) {
        look_at_accessors(o, d, type, sig);
    } else if (d->parent && d->parent->kind != DCL_MODULE && !dcl_is_local(d)) {
        look_at_result_plain(o, type, sig, d->loc, "the 'get' accessor");
        if (!(d->flags & DCL_F_LET)) look_at_result_plain(o, type, sig, d->loc, "the '_modify' accessor");
    }
}

/* ---- Generic parameters ---- */

static bool names_marker(Own *o, const Dcl *d, const AstType *x, uint32_t marker) {
    x = dcl_plain_type(x);
    if (!x) return false;
    if (x->kind == TYPE_COMPOSITION) {
        for (uint32_t i = 0; i < x->as.comp.type_count; i++)
            if (names_marker(o, d, x->as.comp.types[i], marker)) return true;
        return false;
    }
    return x->kind == TYPE_NAMED && dcl_is_known(o->cx, dcl_protocol_of(o->cx, x, d), markers[marker].what);
}

/* The minimal signature drops an explicit Copyable or Escapable on a parameter. Check the written requirements too. */
static bool also_requires(Own *o, const Dcl *d, const Ty *subject, const AstType *inverse, uint32_t marker) {
    AstGenericClause clause;
    AstWhereClause where;
    const GenSig *sig = sig_of(o, d);
    if (!sig || !dcl_own_generics(d, &clause, &where)) return false;
    if (subject->kind == TY_PARAM && subject->as.param.depth + 1 == sig->depth_count && subject->as.param.index < clause.param_count) {
        const AstType *x = clause.params[subject->as.param.index].constraint;
        if (x != inverse && names_marker(o, d, x, marker)) return true;
    }
    for (uint32_t i = 0; i < where.req_count; i++) {
        const AstGenericReq *r = &where.reqs[i];
        if (r->kind == REQ_CONFORM && r->rhs != inverse && names_marker(o, d, r->rhs, marker) &&
            dcl_resolve(o->cx, r->lhs, d) == subject) return true;
    }
    return false;
}

/* `where T: ~Copyable`, which only the declaration that introduces T can say. */
static void look_at_inverse(Own *o, const Dcl *d, const Ty *subject, const AstType *rhs, SrcLoc loc, uint32_t marker) {
    const char *name = markers[marker].name;
    const Dcl *around = d->kind == DCL_EXTENSION ? dcl_nominal(o->cx, d) : d->parent;
    const GenSig *own = sig_of(o, d), *outer = around && around->kind != DCL_MODULE ? sig_of(o, around) : NULL;
    const Ty *base = subject;
    while (ty_is(base, TY_ASSOC)) base = base->as.assoc.base;
    if (!ty_is(base, TY_PARAM)) return;
    const bool from_outside = outer && base->as.param.depth < outer->depth_count;
    if (from_outside && d->kind != DCL_EXTENSION && subject->kind == TY_PARAM)
        own_error(o->cx, loc, requires_not_suitable_inverse_outer_subject, name,
                  SV(dcl_generic_name(o->cx, d, base->as.param.depth, base->as.param.index)));
    if (own_can(o->cx, subject, markers[marker].what, from_outside ? outer : own) == TY_YES ||
        also_requires(o, d, subject, rhs, marker))
        own_error(o->cx, loc, inverse_generic_but_also_conforms, ty_say(o->cx, subject, around && from_outside ? around : d),
                  name, name);
}

static void look_at_generics(Own *o, const Dcl *d) {
    AstGenericClause clause;
    AstWhereClause where;
    if (!dcl_own_generics(d, &clause, &where)) return;
    for (uint32_t i = 0; i < clause.param_count; i++) {
        const AstGenericParam *p = &clause.params[i];
        look_at_written(o, p->constraint, d);
        if (!where.req_count || !p->constraint) continue;
        const uint32_t flags = inverses(o, p->constraint, d);
        const GenSig *sig = flags ? sig_of(o, d) : NULL;
        if (!sig || !sig->depth_count || i >= sig->depth_counts[sig->depth_count - 1]) continue;
        const Ty *subject = ty_param(o->cx, sig->depth_count - 1, i, p->is_pack);
        for (uint32_t m = 0; m < MARKERS; m++)
            if (flags & markers[m].inverse) look_at_inverse(o, d, subject, p->constraint, p->constraint->loc, m);
    }
    for (uint32_t i = 0; i < where.req_count; i++) {
        const AstGenericReq *r = &where.reqs[i];
        const uint32_t flags = r->kind == REQ_CONFORM ? inverses(o, r->rhs, d) : 0;
        look_at_written(o, r->rhs, d);
        if (!flags) continue;
        const Ty *subject = dcl_resolve(o->cx, r->lhs, d);
        for (uint32_t m = 0; m < MARKERS; m++)
            if (flags & markers[m].inverse) look_at_inverse(o, d, subject, r->rhs, sign_before(o, r->rhs->loc, ':'), m);
    }
}

/* ---- Types ---- */

/* `~P` stands behind the name of a type: only four protocols can be left out like that. */
static void look_at_suppressed(Own *o, const Dcl *d, const AstType *x) {
    const AstType *inner = dcl_plain_type(x->as.unary.inner);
    const Dcl *proto = inner && inner->kind == TYPE_NAMED ? dcl_protocol_of(o->cx, inner, d) : NULL;
    const Ty *type = proto || !inner ? NULL : dcl_resolve(o->cx, inner, d);
    static const DclKnown can_be[] = {DCL_K_COPYABLE, DCL_K_ESCAPABLE, DCL_K_BITWISE_COPYABLE, DCL_K_SENDABLE};
    for (size_t i = 0; i < sizeof can_be / sizeof can_be[0]; i++)
        if (dcl_is_known(o->cx, proto, can_be[i])) return;
    const Dcl *equatable = dcl_known(o->cx, DCL_K_EQUATABLE);
    if (proto && equatable && dcl_module_of(proto) == dcl_module_of(equatable))
        own_error(o->cx, x->loc, suppress_nonsuppressable_protocol, SV(proto->name));
    else if (proto) own_error(o->cx, x->loc, inverse_type_not_invertible, one_printf(o->cx->arena, "%.*s", SV(proto->name)));
    else if (ty_known(type)) own_error(o->cx, x->loc, inverse_type_not_invertible, ty_say(o->cx, type, d));
}

/* What stands behind the colon. `also`: the bits of the markers that are asked for by name. */
static void look_at_clause(Own *o, const Dcl *d, AstType *const *items, uint32_t count, uint32_t depth) {
    uint32_t also = 0, not = 0;
    for (uint32_t i = 0; i < count; i++) {
        const AstType *x = dcl_plain_type(items[i]);
        const uint32_t m = suppressed(x);
        if (x->kind == TYPE_COMPOSITION && depth < 64) {
            look_at_clause(o, d, x->as.comp.types, x->as.comp.type_count, depth + 1);
            look_at_composition(o, x, d);
        }
        if (m < MARKERS) not |= 1u << m;
        else if (x->kind == TYPE_SUPPRESSED && d->kind != DCL_EXTENSION) look_at_suppressed(o, d, x);
        const Dcl *proto = x->kind == TYPE_NAMED ? dcl_protocol_of(o->cx, x, d) : NULL;
        for (uint32_t k = 0; proto && k < MARKERS; k++) if (dcl_is_known(o->cx, proto, markers[k].what)) also |= 1u << k;
        if (d->kind != DCL_PROTOCOL || !proto) continue;
        for (uint32_t k = 0; k < count; k++) {
            const uint32_t n = suppressed(items[k]);
            if (n < MARKERS && asks_for(proto, n))
                own_error(o->cx, items[k]->loc, inverse_generic_but_also_conforms, "Self", markers[n].name, markers[n].name);
        }
    }
    for (uint32_t m = 0; m < MARKERS; m++) {
        const char *name = markers[m].name;
        if (!(not & (1u << m))) continue;
        if (d->kind == DCL_CLASS || d->kind == DCL_ACTOR)
            own_error(o->cx, d->loc, inverse_on_class, d->kind == DCL_CLASS ? "classes" : "actors", name);
        else if (d->kind == DCL_EXTENSION) own_error(o->cx, d->ast->loc, inverse_extension, name);
        else if (also & (1u << m))
            own_error(o->cx, d->loc, inverse_but_also_conforms, ty_say_kind(d), SV(d->name), name, name);
    }
}

/* The conformance that says when a noncopyable type can be copied after all; NULL: none does. */
static const DclConf *conditional(const Own *o, const Dcl *type, uint32_t marker) {
    const Dcl *proto = dcl_known(o->cx, markers[marker].what);
    const DclConf *conf = NULL;
    if (!proto || !(type->flags & markers[marker].flag)) return NULL;
    return dcl_find_conformance(o->cx, type, proto, &conf) ? conf : NULL;
}

static void look_at_stored(Own *o, const Dcl *type, const Dcl *d, const Ty *t, uint32_t marker, const GenSig *sig) {
    if (!t || !cannot(o, t, markers[marker].what, sig)) return;
    const char *name = markers[marker].name;
    own_error(o->cx, d->loc, inverse_type_member_in_conforming_type, d->kind == DCL_CASE ? "associated value" : "stored property",
              SV(d->name), name, ty_say_kind(type), SV(type->name), name, ty_say(o->cx, t, type));
}

/* A copyable value consists of copyable ones, and one that may escape of such as may. */
static void look_at_parts(Own *o, const Dcl *type) {
    DclList parts = {0};
    if (type->kind != DCL_STRUCT && type->kind != DCL_ENUM) return;
    const bool known = type->kind == DCL_ENUM ? dcl_cases(o->cx, type, &parts) : dcl_fields(o->cx, type, &parts);
    for (uint32_t m = 0; known && m < MARKERS; m++) {
        const DclConf *conf = conditional(o, type, m);
        if ((type->flags & markers[m].flag) && !conf) continue;
        const GenSig *sig = conf ? conf->sig : sig_of(o, type);
        for (uint32_t i = 0; i < parts.count; i++) {
            const Dcl *d = parts.items[i];
            const DclParam *payload = NULL;
            uint32_t count = 0;
            if (d->kind != DCL_CASE) look_at_stored(o, type, d, dcl_type(o->cx, d), m, sig);
            else if (!dcl_params(o->cx, d, &payload, &count)) continue;
            for (uint32_t k = 0; k < count; k++) look_at_stored(o, type, d, payload[k].type, m, sig);
        }
    }
}

static bool names_param(const AstType *x, StrView name) {
    x = dcl_plain_type(x);
    return x && x->kind == TYPE_NAMED && !x->as.named.base && sv_eq(x->as.named.name.name, name);
}

static bool says(const Own *o, const AstType *x, uint32_t marker, const Dcl *scope) {
    x = dcl_plain_type(x);
    if (x->kind != TYPE_COMPOSITION)
        return suppressed(x) == marker ||
               (x->kind == TYPE_NAMED && dcl_is_known(o->cx, dcl_protocol_of(o->cx, x, scope), markers[marker].what));
    for (uint32_t i = 0; i < x->as.comp.type_count; i++) if (says(o, x->as.comp.types[i], marker, scope)) return true;
    return false;
}

static const char *req_text(const Own *o, const AstGenericReq *r, const Dcl *scope) {
    const Ty *lhs = dcl_resolve(o->cx, r->lhs, scope);
    const Dcl *proto = r->kind == REQ_CONFORM ? dcl_protocol_of(o->cx, dcl_plain_type(r->rhs), scope) : NULL;
    const Ty *rhs = proto ? NULL : dcl_resolve(o->cx, r->rhs, scope);
    if (!ty_known(lhs) || (!proto && !ty_known(rhs))) return NULL;
    const char *left = ty_say(o->cx, lhs, scope);
    if (proto) return one_printf(o->cx->arena, "%s: %.*s", left, SV(proto->name));
    return one_printf(o->cx->arena, "%s %s %s", left, r->kind == REQ_CONFORM ? ":" : "==", ty_say(o->cx, rhs, scope));
}

/* `extension G: Copyable where V: Copyable`: every parameter that need not be copyable is named, and nothing else is asked. */
static void look_at_conditional(Own *o, const Dcl *type, uint32_t marker) {
    const DclConf *conf = conditional(o, type, marker);
    const char *name = markers[marker].name;
    if (!conf || conf->where->kind != DCL_EXTENSION || !conf->where->ast || conf->where->file != o->cx->file) return;
    const Dcl *ext = conf->where;
    const AstWhereClause *where = &ext->ast->as.type_decl.where_clause;
    const GenSig *sig = sig_of(o, type);
    if (!sig) own_error(o->cx, ext->ast->loc, inverse_but_also_conforms, ty_say_kind(type), SV(type->name), name, name);
    for (uint32_t depth = 0, at = 0; sig && depth < sig->depth_count; depth++) {
        for (uint32_t i = 0; i < sig->depth_counts[depth]; i++, at++) {
            for (uint32_t m = 0; m < MARKERS; m++) {
                if (!(m ? sig->params[at].not_escapable : sig->params[at].not_copyable)) continue;
                const StrView param = dcl_generic_name(o->cx, type, depth, i);
                bool said = false;
                for (uint32_t k = 0; k < where->req_count && !said; k++)
                    said = where->reqs[k].kind == REQ_CONFORM && names_param(where->reqs[k].lhs, param) && says(o, where->reqs[k].rhs, m, ext);
                if (!said) own_error(o->cx, ext->ast->loc, inverse_conditional_must_be_fully_explicit, name, SV(param), markers[m].name);
            }
        }
    }
    for (uint32_t k = 0; k < where->req_count; k++) {
        const AstGenericReq *r = &where->reqs[k];
        if (r->kind == REQ_CONFORM && (says(o, r->rhs, 0, ext) || says(o, r->rhs, 1, ext))) continue;
        const char *text = req_text(o, r, ext);
        if (text) own_error(o->cx, ext->ast->loc, inverse_cannot_be_conditional_on_requirement, name, text);
    }
}

/* Most protocols are for copyable types only. */
static void look_at_conformances(Own *o, const Dcl *type) {
    const DclConf *const *confs;
    uint32_t count;
    if (!(type->flags & (DCL_F_NONCOPYABLE | DCL_F_NONESCAPABLE)) || !dcl_conformances(o->cx, type, &confs, &count)) return;
    const Ty *self = dcl_self_type(o->cx, type);
    for (uint32_t i = 0; i < count; i++) {
        const DclConf *c = confs[i];
        if (c->where->file != o->cx->file || c->implied) continue;
        for (uint32_t m = 0; m < MARKERS; m++) {
            if (!(type->flags & markers[m].flag) || !asks_for(c->proto, m) || !cannot(o, self, markers[m].what, c->sig)) continue;
            const SrcLoc loc = c->where->kind == DCL_EXTENSION && c->where->ast ? c->where->ast->loc : type->loc;
            own_error(o->cx, loc, type_does_not_conform, ty_say(o->cx, self, type), markers[m].name);
        }
    }
}

static void look_at_enum(Own *o, const Dcl *d) {
    DclList cases;
    bool raw;
    if (!(d->flags & DCL_F_NONCOPYABLE)) return;
    if (d->flags & DCL_F_INDIRECT) own_error(o->cx, d->loc, noncopyable_enums_do_not_support_indirect, SV(d->name));
    else if (dcl_cases(o->cx, d, &cases)) {
        for (uint32_t i = 0; i < cases.count; i++)
            if (cases.items[i]->flags & DCL_F_INDIRECT)
                own_error(o->cx, cases.items[i]->loc, noncopyable_enums_do_not_support_indirect, SV(d->name));
    }
    if (d->ast->as.type_decl.inherit_count && dcl_has_raw_type(o->cx, d, &raw) && raw) {
        const AstType *x = d->ast->as.type_decl.inherits[0];
        const Ty *t = dcl_resolve(o->cx, x, d);
        if (ty_known(t))
            own_error(o->cx, x->loc, enum_raw_type_nonconforming_and_noncopyable, SV(d->name), ty_say(o->cx, t, d));
    }
    if (d->flags & DCL_F_OBJC) own_error_plain(o->cx, d->loc, noncopyable_objc_enum);
}

static void look_at_deinit(Own *o, const Dcl *type, const Dcl *d) {
    if (!d->ast || (type->kind != DCL_STRUCT && type->kind != DCL_ENUM)) return;
    if (!(type->flags & DCL_F_NONCOPYABLE) || conditional(o, type, 0))
        own_error(o->cx, d->loc, copyable_illegal_deinit, ty_say_kind(type), SV(type->name));
    else if (type->kind == DCL_ENUM) own_error_plain(o->cx, d->loc, destructor_decl_on_noncopyable_enum);
}

static void look_at_decl(Own *o, const Dcl *d);

static void look_at_implicit_init(Own *o, const Dcl *d) {
    const Ty *self = dcl_self_type(o->cx, d);
    const GenSig *sig = sig_of(o, d);
    if (!cannot(o, self, DCL_K_ESCAPABLE, sig)) return;
    if (!o->lifetimes) {
        own_error(o->cx, d->loc, lifetime_dependence_feature_required_return, "an implicit initializer");
        return;
    }
    DclList fields = {0};
    if (!dcl_fields(o->cx, d, &fields) || fields.count <= 1) return;
    for (uint32_t i = 0; i < fields.count; i++) {
        if (cannot(o, dcl_type(o->cx, fields.items[i]), DCL_K_ESCAPABLE, sig)) {
            one_refuse(o->cx, ONE_CHECK, ONE_WHY_SOURCE, ONE_CAP_OWNERSHIP, d->loc,
                       "cannot infer implicit initialization lifetime. Add an initializer with '@_lifetime(...)'");
            return;
        }
    }
}

static void look_at_type_decl(Own *o, const Dcl *d) {
    DclList members;
    reject_lifetime_on_decl(o, d->ast->attrs);
    look_at_clause(o, d, d->ast->as.type_decl.inherits, d->ast->as.type_decl.inherit_count, 0);
    look_at_generics(o, d);
    if (dcl_is_type(d)) {
        look_at_parts(o, d);
        look_at_conformances(o, d);
    }
    if (d->kind == DCL_ENUM) look_at_enum(o, d);
    if (!dcl_members(o->cx, d, &members)) return;
    for (uint32_t i = 0; i < members.count; i++) {
        const Dcl *m = members.items[i];
        if (m->kind == DCL_DEINIT) look_at_deinit(o, d, m);
        else if (m->kind == DCL_INIT && (m->flags & DCL_F_IMPLICIT) && d->kind == DCL_STRUCT)
            look_at_implicit_init(o, d);
        else look_at_decl(o, m);
    }
}

static void look_at_decl(Own *o, const Dcl *d) {
    if (!d->ast || d->file != o->cx->file) return;
    switch (d->kind) {
    case DCL_STRUCT: case DCL_ENUM: case DCL_CLASS: case DCL_ACTOR: case DCL_PROTOCOL: case DCL_EXTENSION:
        look_at_type_decl(o, d);
        break;
    case DCL_FUNC: case DCL_INIT: look_at_function(o, d); break;
    case DCL_VAR: case DCL_SUBSCRIPT: look_at_variable(o, d); break;
    case DCL_CASE: {
        reject_lifetime_on_decl(o, d->ast->attrs);
        const AstParam *written;
        uint32_t count;
        if (!dcl_param_list(d, &written, &count)) break;
        for (uint32_t i = 0; i < count; i++) look_at_written(o, written[i].type, d);
        break;
    }
    case DCL_TYPEALIAS:
        reject_lifetime_on_decl(o, d->ast->attrs);
        look_at_generics(o, d);
        look_at_written(o, d->ast->as.alias_decl.aliased_type, d);
        break;
    default: break;
    }
}

static Own start(OneCx *cx) {
    return (Own){.cx = cx, .types = {.arena = cx->arena},
                 .lifetimes = one_feature(cx->options, "Lifetimes") || one_feature(cx->options, "LifetimeDependence")};
}

void own_check_local(OneCx *cx, const Dcl *d) {
    Own o = start(cx);
    look_at_decl(&o, d);
}

void own_check_decls(OneCx *cx) {
    Own o = start(cx);
    DclList top;
    if (!dcl_top_level(cx, cx->file, &top)) return;
    for (uint32_t i = 0; i < top.count; i++) {
        const Dcl *d = top.items[i];
        look_at_decl(&o, d);
        if (dcl_is_type(d) && d->ast)
            for (uint32_t m = 0; m < MARKERS; m++) look_at_conditional(&o, d, m);
    }
}
