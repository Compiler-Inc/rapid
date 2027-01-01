/*
 * tb_pattern.c: patterns. The checker says what a name, a case or a `~=` means; the shape follows from the type of the
 * value, which goes down from the subject. What the language leaves out is written out here: the `?` around a case that
 * is matched against an Optional, the cast to an enum that is matched against an existential, values nobody asks for.
 *
 * The syntax tree is in the form that one_normal_forms makes (below): PAT_EXPR is an expression to compare with, or
 * the name of a case, and nothing else.
 */
#include "expand.h"
#include "cast_levels.h"
#include "tb.h"

/* The names that the first pattern of a clause binds. */
typedef struct TbNames {
    ONE_VEC(const Dcl *) items;
} TbNames;

#define FEW_NAMES 4

typedef struct Names {
    TbNames *list;                  /* NULL: nobody else has the same names */
    bool again;
    uint32_t next;                  /* where the search for the next name starts: the order is mostly the same */
    StrView few[FEW_NAMES], *own;   /* a hash table of the names of this pattern. NULL: `few` is it */
    uint32_t own_count, own_cap;
} Names;

static TtPat *pattern(TbFn *f, const AstPattern *p, const Ty *ty, Names *names);

TtPat *tb_new_pat(TbFn *f, TtPatKind kind, const Ty *ty, SrcLoc loc) {
    TtPat *p = ONE_NEW(f->cx->arena, TtPat);
    p->kind = kind;
    p->ty = ty;
    p->loc = loc;
    tb_note_type(f, ty);
    return p;
}

static TtPat *with_subs(TbFn *f, TtPat *p, uint32_t count, TtPat ***subs) {
    *subs = count ? ONE_NEW_N(f->cx->arena, TtPat *, count) : NULL;
    p->subs = *subs;
    p->sub_count = count;
    return p;
}

static TtPat *with_sub(TbFn *f, TtPatKind kind, const Ty *ty, SrcLoc loc, TtPat *sub) {
    if (!sub) return NULL;
    TtPat **subs, *p = with_subs(f, tb_new_pat(f, kind, ty, loc), 1, &subs);
    subs[0] = sub;
    return p;
}

/* SOME around `p`, as often as `ty` has more `?` than `inner`. */
static TtPat *in_optionals(TbFn *f, TtPat *p, const Ty *ty, const Ty *inner, SrcLoc loc) {
    if (ty == inner) return p;
    return with_sub(f, TT_P_SOME, ty, loc, in_optionals(f, p, ty_wrapped(f->cx, ty), inner, loc));
}

/* ---- Names ---- */

static const Dcl *earlier_name(Names *names, StrView name) {
    for (uint32_t i = 0; i < names->list->items.count; i++) {
        uint32_t at = (names->next + i) % names->list->items.count;
        if (!sv_eq(names->list->items.items[at]->name, name)) continue;
        names->next = at + 1;
        return names->list->items.items[at];
    }
    return NULL;
}

static StrView *slot_of(StrView *table, uint32_t cap, StrView name) {
    uint32_t i = sv_hash(name) & (cap - 1);
    while (table[i].len && !sv_eq(table[i], name)) i = (i + 1) & (cap - 1);
    return &table[i];
}

/* False: this pattern has the name already. */
static bool enter_name(TbFn *f, Names *names, StrView name) {
    StrView *old = names->own ? names->own : names->few;
    const uint32_t cap = names->own ? names->own_cap : FEW_NAMES;
    StrView *slot = slot_of(old, cap, name);
    if (slot->len) return false;
    if ((names->own_count + 1) * 4 > cap * 3) {                 /* one place has to stay free */
        names->own = ONE_NEW_N(f->cx->arena, StrView, cap * 4);
        names->own_cap = cap * 4;
        for (uint32_t i = 0; i < cap; i++) if (old[i].len) *slot_of(names->own, names->own_cap, old[i]) = old[i];
        slot = slot_of(names->own, names->own_cap, name);
    }
    *slot = name;
    names->own_count++;
    return true;
}

/* The name of a later pattern of a clause is the variable of the first one. */
static const Dcl *declare_again(TbFn *f, const Dcl *d, Names *names, SrcLoc loc) {
    const Dcl *first = earlier_name(names, d->name);
    if (!first) {
        tb_refuse(f, SOURCE, PATTERNS, loc, "a name is not bound in every pattern of a clause");
        return NULL;
    }
    const bool is_let = (d->flags & DCL_F_LET) != 0, was_let = (first->flags & DCL_F_LET) != 0;
    if (is_let != was_let) {
        tb_refuse(f, SOURCE, PATTERNS, loc, "'%s' pattern binding must match previous '%s' pattern binding",
                  is_let ? "let" : "var", was_let ? "let" : "var");
        return NULL;
    }
    tb_declare_same(f, d, first);
    return first;
}

static const Dcl *declare(TbFn *f, const Dcl *d, const Ty *ty, Names *names, SrcLoc loc) {
    if (d->name.len && !enter_name(f, names, d->name)) {
        tb_refuse(f, SOURCE, PATTERNS, loc, "invalid redeclaration of '%.*s'", (int)d->name.len, d->name.ptr);
        return NULL;
    }
    if (names->list && names->again) return declare_again(f, d, names, loc);
    if (names->list) *ONE_PUSH(f->cx->arena, &names->list->items) = d;
    if (dcl_is_in_code(d)) tb_declare(f, d, d->flags & DCL_F_LET ? TB_LET : TB_VAR, ty);
    return d;
}

static TtPat *variable(TbFn *f, const AstPattern *p, const Ty *ty, Names *names) {
    const Dcl *d = f->tq->pattern_var(f->tq->ctx, p);
    const Ty *checked = f->tq->pattern_type(f->tq->ctx, p);
    if (!d) {
        tb_refuse(f, UNKNOWN, PATTERNS, p->loc, "the variable of a pattern is not known");
        return NULL;
    }
    if (ty_known(checked) && checked != ty) {
        tb_refuse(f, BUG, PATTERNS, p->loc, "checker and tree builder give a pattern variable different types");
        return NULL;
    }
    d = declare(f, d, ty, names, p->loc);
    if (!d) return NULL;
    if (sv_eq_cstr(d->name, "self")) f->self = d;
    TtPat *v = tb_new_pat(f, TT_P_VAR, ty, p->loc);
    v->decl = d;
    return v;
}

/* ---- Tuples ---- */

/* Labels in a pattern may be left out. Others than those of the value would bind the wrong ones: `(y: a, x: b)` against
 * `(x:, y:)` is an error for an enum case, and swaps the two for a tuple. */
static bool labels_fit(TbFn *f, const AstPattern *p, uint32_t i, StrView label) {
    StrView written = p->as.tuple.elems[i].label;
    return !written.len || !label.len || sv_eq(written, label) ||
           tb_refuse(f, UNSUPPORTED, TUPLES, p->loc, "a label in a pattern is not that of the value");
}

static TtPat *tuple(TbFn *f, const AstPattern *p, const Ty *ty, Names *names) {
    uint32_t count = p->as.tuple.elem_count;
    if (count == 1) return pattern(f, p->as.tuple.elems[0].pat, ty, names);     /* parentheses */
    if (ty->kind != TY_TUPLE || ty->as.tuple.count != count) {
        tb_refuse(f, SOURCE, TUPLES, p->loc, "a tuple pattern does not fit the value it is matched with");
        return NULL;
    }
    TtPat **subs, *t = with_subs(f, tb_new_pat(f, TT_P_TUPLE, ty, p->loc), count, &subs);
    bool ok = true;
    for (uint32_t i = 0; i < count; i++) {
        subs[i] = pattern(f, p->as.tuple.elems[i].pat, ty->as.tuple.elems[i].type, names);
        ok = ok && subs[i] && labels_fit(f, p, i, ty->as.tuple.elems[i].label);
    }
    return ok ? t : NULL;
}

/* ---- Enum cases ---- */

typedef struct Payload {
    const DclParam *params;
    const Ty **types;               /* in a value of the matched type */
    uint32_t count;
} Payload;

static bool payload_of(TbFn *f, const Dcl *c, const Ty *ty, SrcLoc loc, Payload *out) {
    if (!dcl_params(f->cx, c, &out->params, &out->count)) {
        return tb_refuse(f, UNKNOWN, ENUMS, loc, "the values of an enum case are not known");
    }
    const Substs *subs = ty_nominal_substs(f->cx, ty, f->body->sig);
    out->types = out->count ? ONE_NEW_N(f->cx->arena, const Ty *, out->count) : NULL;
    for (uint32_t i = 0; i < out->count; i++) {
        const Ty *t = out->params[i].type;
        if (ty_known(t)) t = ty_subst(f->cx, t, subs, f->body->sig);
        if (!ty_known(t)) return tb_refuse(f, UNKNOWN, ENUMS, loc, "the type of a value of an enum case is not known");
        out->types[i] = t;
    }
    return true;
}

static const Ty *payload_tuple(TbFn *f, const Payload *v) {
    TyElem *elems = ONE_NEW_N(f->cx->arena, TyElem, v->count);
    for (uint32_t i = 0; i < v->count; i++) elems[i] = (TyElem){.label = v->params[i].label, .type = v->types[i]};
    return ty_tuple(f->cx, elems, v->count);
}

/* What is behind `let` and parentheses. */
static const AstPattern *bare(const AstPattern *p) {
    for (;;) {
        if (p->kind == PAT_VALUE_BINDING) p = p->as.binding.inner;
        else if (p->kind == PAT_TUPLE && p->as.tuple.elem_count == 1) p = p->as.tuple.elems[0].pat;
        else return p;
    }
}

static bool each_value(TbFn *f, const AstPattern *tuple_pat, const Payload *v, TtPat **subs, Names *names) {
    bool ok = true;
    for (uint32_t i = 0; i < v->count; i++) {
        const AstPattern *p = tuple_pat ? tuple_pat->as.tuple.elems[i].pat : NULL;
        subs[i] = p ? pattern(f, p, v->types[i], names) : tb_new_pat(f, TT_P_ANY, v->types[i], f->body->loc);
        ok = ok && subs[i] && (!p || labels_fit(f, tuple_pat, i, v->params[i].label));
    }
    return ok;
}

/* `.a(let all)` where the case has several values: they are bound as one tuple. */
static bool all_values(TbFn *f, const AstPattern *p, const Payload *v, TtPat *c, Names *names) {
    TtPat **subs;
    if (p->kind != PAT_IDENT) {
        return tb_refuse(f, UNSUPPORTED, PATTERNS, p->loc, "one pattern for several values of an enum case");
    }
    with_subs(f, c, 1, &subs);
    subs[0] = pattern(f, p, payload_tuple(f, v), names);
    return subs[0] != NULL;
}

static bool case_values(TbFn *f, const AstPattern *written, const Payload *v, TtPat *c, Names *names) {
    TtPat **subs;
    uint32_t given = written ? written->as.tuple.elem_count : 0;
    if (!v->count) return !given || tb_refuse(f, SOURCE, ENUMS, c->loc, "values for an enum case that has none");
    if (written && v->count == 1) {
        if (given == 1 && !labels_fit(f, written, 0, v->params[0].label)) return false;
        with_subs(f, c, 1, &subs);
        return (subs[0] = tuple(f, written, v->types[0], names)) != NULL;
    }
    const AstPattern *whole = written && given == 1 ? bare(written) : written;
    bool is_list = whole && whole->kind == PAT_TUPLE;
    if (whole && !is_list && whole->kind != PAT_WILDCARD) return all_values(f, whole, v, c, names);
    if (is_list && whole->as.tuple.elem_count != v->count) {
        return tb_refuse(f, SOURCE, ENUMS, c->loc, "the number of values does not fit the enum case");
    }
    with_subs(f, c, v->count, &subs);
    return each_value(f, is_list ? whole : NULL, v, subs, names);
}

/* `c` of exactly the enum `ty`. */
static TtPat *case_pattern(TbFn *f, const Dcl *c, const AstPattern *values, const Ty *ty, SrcLoc loc, Names *names) {
    Payload v = {0};
    if (values && values->kind != PAT_TUPLE) {
        tb_refuse(f, BUG, PATTERNS, loc, "the values of an enum case are not in parentheses");
        return NULL;
    }
    if (!payload_of(f, c, ty, loc, &v)) return NULL;
    bool is_some = ty_wrapped(f->cx, ty) && v.count == 1;
    TtPat *p = tb_new_pat(f, is_some ? TT_P_SOME : TT_P_CASE, ty, loc);
    if (!is_some) p->decl = c;
    return case_values(f, values, &v, p, names) ? p : NULL;
}

/* The type in the Optionals of `ty` that the enum declares. */
static const Ty *enum_in(TbFn *f, const Dcl *decl, const Ty *ty) {
    while (ty && ty_decl(ty) != decl) ty = ty_wrapped(f->cx, ty);
    return ty;
}

static const Dcl *case_enum(OneCx *cx, const Dcl *c) {
    const Dcl *decl = dcl_nominal(cx, c);
    return decl ? decl : c->parent && c->parent->kind == DCL_ENUM ? c->parent : NULL;
}

/* `E.a` against a value of another type, such as `any Error`: is it an E, and then that case? */
static TtPat *cast_then_case(TbFn *f, const AstPattern *p, const Dcl *c, const AstPattern *values, const Ty *ty,
                             Names *names) {
    const Dcl *decl = case_enum(f->cx, c);
    const Ty *to = f->tq->pattern_type(f->tq->ctx, p);
    if ((!ty_known(to) || ty_decl(to) != decl) && p->kind == PAT_ENUM_CASE && p->as.enum_case.type) {
        to = f->tq->written(f->tq->ctx, p->as.enum_case.type);
    }
    if (p->kind == PAT_EXPR) {
        to = f->tq->type(f->tq->ctx, p->as.expr_pat.expr);         /* `catch E.a`, with or without values */
        if (ty_is(to, TY_FUNC) && decl && ty_decl(to->as.func.result) == decl) to = to->as.func.result;
    }
    if (!decl || !ty_known(to) || ty_decl(to) != decl) {
        tb_refuse(f, UNKNOWN, PATTERNS, p->loc, "the enum of a case pattern is not known");
        return NULL;
    }
    TtPat *is = with_sub(f, TT_P_IS, ty, p->loc, case_pattern(f, c, values, to, p->loc, names));
    if (is) is->cast = to;
    return is;
}

static TtPat *enum_case(TbFn *f, const AstPattern *p, const Dcl *c, const AstPattern *values, const Ty *ty,
                        Names *names) {
    const Ty *at = enum_in(f, case_enum(f->cx, c), ty);
    if (!at) return cast_then_case(f, p, c, values, ty, names);
    TtPat *inner = case_pattern(f, c, values, at, p->loc, names);
    return in_optionals(f, inner, ty, at, p->loc);
}

/* ---- Expressions and casts ---- */

static TtPat *compare(TbFn *f, const AstPattern *p, const TqCall *call, const Ty *ty) {
    TtPat *m = tb_new_pat(f, TT_P_EXPR, ty, p->loc);
    m->hole = tt_new_hole(f->cx);
    TtExpr *value = tt_expr(f->cx, TT_E_PLACEHOLDER, ty, p->loc);
    value->as.hole = m->hole;
    m->match = tb_call_with(f, call, 1, value, p->loc);
    if (!m->match) return NULL;
    if (dcl_is_known(f->cx, ty_decl(m->match->ty), DCL_K_BOOL)) return m;
    tb_refuse(f, UNKNOWN, PATTERNS, p->loc, "the comparison of a pattern gives no Bool");
    return NULL;
}

/* `nil` against an Optional is its case `none`. */
static TtPat *nil_pattern(TbFn *f, const Ty *ty, SrcLoc loc) {
    const Dcl *optional = dcl_known(f->cx, DCL_K_OPTIONAL);
    DclList cases = {0};
    if (optional && dcl_cases(f->cx, optional, &cases)) {
        for (uint32_t i = 0; i < cases.count; i++) {
            if (!sv_eq_cstr(cases.items[i]->name, "none")) continue;
            TtPat *p = tb_new_pat(f, TT_P_CASE, ty, loc);
            p->decl = cases.items[i];
            return p;
        }
    }
    tb_refuse(f, UNKNOWN, OPTIONALS, loc, "the cases of Optional are not known");
    return NULL;
}

static TtPat *bool_pattern(TbFn *f, const AstPattern *p, const Ty *ty, const Ty *boolean) {
    TtPat *b = tb_new_pat(f, TT_P_BOOL, boolean, p->loc);
    b->value = p->as.expr_pat.expr->as.bool_val;
    return in_optionals(f, b, ty, boolean, p->loc);
}

static TtPat *member_or_match(TbFn *f, const AstPattern *p, const AstPattern *values, const Ty *ty, Names *names) {
    const Dcl *c = f->tq->pattern_case(f->tq->ctx, p);
    if (c) return enum_case(f, p, c, values, ty, names);
    const TqCall *call = f->tq->pattern_match(f->tq->ctx, p);
    if (call) return compare(f, p, call, ty);
    tb_refuse(f, UNKNOWN, PATTERNS, p->loc, "it is not known what a pattern compares with");
    return NULL;
}

static TtPat *expression(TbFn *f, const AstPattern *p, const Ty *ty, Names *names) {
    const AstExpr *e = p->as.expr_pat.expr;
    if (e->fold_error) {
        tb_refuse(f, SOURCE, PATTERNS, p->loc, "operators in a pattern that are not grouped");
        return NULL;
    }
    if (e->kind == EXPR_NIL && ty_wrapped(f->cx, ty)) return nil_pattern(f, ty, p->loc);
    if (e->kind == EXPR_BOOL) {
        const Dcl *boolean = dcl_known(f->cx, DCL_K_BOOL);
        const Ty *at = boolean ? enum_in(f, boolean, ty) : NULL;
        if (at) return bool_pattern(f, p, ty, at);
    }
    return member_or_match(f, p, NULL, ty, names);
}

/* `is T`, or `x as T` with a pattern for the T. */
static TtPat *cast_pattern(TbFn *f, const AstPattern *p, const Ty *ty, Names *names) {
    const Ty *to = f->tq->written(f->tq->ctx, p->as.is_pat.type);
    if (!ty_known(to)) {
        tb_refuse(f, UNKNOWN, CASTS, p->loc, "the type of a cast in a pattern is not known");
        return NULL;
    }
    const AstPattern *sub = p->as.is_pat.sub;
    if (to == ty) return sub ? pattern(f, sub, ty, names) : tb_new_pat(f, TT_P_ANY, ty, p->loc);
    const Ty *from = ty;
    uint32_t levels = cast_pattern_levels(f->cx, ty, to);
    for (uint32_t i = levels; i; i--) from = ty_wrapped(f->cx, from);
    TtPat *is = sub ? with_sub(f, TT_P_IS, from, p->loc, pattern(f, sub, to, names)) : tb_new_pat(f, TT_P_IS, from, p->loc);
    if (is) is->cast = to;
    for (; levels; levels--) {
        from = ty_optional(f->cx, from);
        is = with_sub(f, TT_P_SOME, from, p->loc, is);
    }
    return is;
}

/* ---- All kinds ---- */

static TtPat *optional(TbFn *f, const AstPattern *p, const Ty *ty, Names *names) {
    const Ty *wrapped = ty_wrapped(f->cx, ty);
    if (wrapped) return with_sub(f, TT_P_SOME, ty, p->loc, pattern(f, p->as.optional.inner, wrapped, names));
    tb_refuse(f, SOURCE, OPTIONALS, p->loc, "a `?` pattern for a value that is no Optional");
    return NULL;
}

static TtPat *pattern(TbFn *f, const AstPattern *p, const Ty *ty, Names *names) {
    switch (p->kind) {
        case PAT_WILDCARD: return tb_new_pat(f, TT_P_ANY, ty, p->loc);
        case PAT_IDENT: return variable(f, p, ty, names);
        case PAT_VALUE_BINDING:
            if (!p->as.binding.is_inout) return pattern(f, p->as.binding.inner, ty, names);
            tb_refuse(f, UNSUPPORTED, OWNERSHIP, p->loc, "an inout binding in a pattern");
            return NULL;
        case PAT_TUPLE: return tuple(f, p, ty, names);
        case PAT_OPTIONAL: return optional(f, p, ty, names);
        case PAT_ENUM_CASE: return member_or_match(f, p, p->as.enum_case.sub_pat, ty, names);
        case PAT_IS: return cast_pattern(f, p, ty, names);
        case PAT_EXPR: return expression(f, p, ty, names);
        case PAT_ERROR: break;
    }
    tb_refuse(f, SOURCE, PATTERNS, p->loc, "a pattern that could not be parsed");
    return NULL;
}

static TtPat *clause_pattern(TbFn *f, const AstPattern *p, const Ty *ty, TbNames *names, bool again) {
    Names n = {.list = names, .again = again};
    if (p && ty_known(ty)) return pattern(f, p, ty, &n);
    tb_refuse(f, UNKNOWN, PATTERNS, p ? p->loc : one_no_loc(), "a pattern or the type of its value is not known");
    return NULL;
}

TtPat *tb_pattern(TbFn *f, const AstPattern *p, const Ty *ty) { return clause_pattern(f, p, ty, NULL, false); }

TtExpr *tb_condition(TbFn *f, const AstExpr *e) {
    const Dcl *d = dcl_known(f->cx, DCL_K_BOOL);
    if (d) return tb_value_as(f, e, ty_nominal(f->cx, d, NULL, 0));
    tb_refuse(f, UNKNOWN, BASE, e->loc, "the type Bool is not known");
    return NULL;
}

bool tb_clause(TbFn *f, AstPattern *const *pats, AstExpr *const *wheres, uint32_t count, const Ty *ty, TtClause *out) {
    TtPat **list = ONE_NEW_N(f->cx->arena, TtPat *, count);
    TtExpr **tests = ONE_NEW_N(f->cx->arena, TtExpr *, count);
    TbNames names = {0};
    bool ok = true;
    for (uint32_t i = 0; i < count; i++) {
        list[i] = clause_pattern(f, pats[i], ty, &names, i > 0);
        if (wheres && wheres[i]) tests[i] = tb_condition(f, wheres[i]);
        ok = ok && list[i] && (tests[i] || !wheres || !wheres[i]);
    }
    out->pats = list;
    out->wheres = tests;
    out->pat_count = count;
    return ok;
}

bool tb_always_matches(TbFn *f, const TtPat *p) {
    if (p->kind == TT_P_ANY || p->kind == TT_P_VAR) return true;
    if (p->kind == TT_P_IS && !tb_converts(f, p->ty, p->cast) && !tt_bridges_to(f->cx, p->ty, p->cast, f->body->sig)) return false;
    if (p->kind != TT_P_TUPLE && p->kind != TT_P_IS) return false;
    for (uint32_t i = 0; i < p->sub_count; i++) {
        if (!tb_always_matches(f, p->subs[i])) return false;
    }
    return true;
}

/* ================ One spelling for what the parser leaves in several ================
 *
 * Runs on our own trees before the checker, so that the checker, its answers (which take an AstPattern) and the builder
 * see the same nodes.
 *
 *   if let x {            if let x = x {
 *   [x], [weak self]      [x = x], [weak self = self]
 *   patterns              a pattern that the parser read as an expression becomes a pattern: names after `let`, `_`,
 *                         `x?`, tuples, `x as T`, `.a` and `E.a(...)`. What stays a PAT_EXPR is compared with `~=`, or is `E.a`.
 *
 * `E.a(1)` may also be a call of a static function. Only the checker can tell; it then answers with pattern_match.
 */

typedef struct Forms { Arena *arena; } Forms;

static void walk_expr(const Forms *w, AstExpr *e);
static void walk_stmts(const Forms *w, AstStmt *const *stmts, uint32_t count);
static void walk_decl(const Forms *w, AstDecl *d);

/* ---- Names that stand for themselves ---- */

static AstExpr *name_expr(const Forms *w, AstIdent name) {
    AstExpr *e = ONE_NEW(w->arena, AstExpr);
    bool is_self = !name.backticked && sv_eq_cstr(name.name, "self");
    e->kind = is_self ? EXPR_SELF : EXPR_IDENT;
    e->loc = name.loc;
    if (!is_self) e->as.ident = name;
    return e;
}

/* ---- Expressions that are patterns ---- */

static AstPattern *new_pattern(const Forms *w, AstPatternKind kind, SrcLoc loc) {
    AstPattern *p = ONE_NEW(w->arena, AstPattern);
    p->kind = kind;
    p->loc = loc;
    return p;
}

static AstPattern *from_expr(const Forms *w, AstExpr *e, bool binds);

static AstPattern *from_items(const Forms *w, const AstCallArg *items, uint32_t count, SrcLoc loc, bool binds) {
    AstPattern *p = new_pattern(w, PAT_TUPLE, loc);
    AstTuplePatElem *elems = count ? ONE_NEW_N(w->arena, AstTuplePatElem, count) : NULL;
    for (uint32_t i = 0; i < count; i++) {
        elems[i] = (AstTuplePatElem){.label = items[i].label, .pat = from_expr(w, items[i].value, binds)};
    }
    p->as.tuple.elems = elems;
    p->as.tuple.elem_count = count;
    return p;
}

/* The type that `A.B<C>` names. NULL: the expression is no such path. */
static AstType *type_path(const Forms *w, const AstExpr *e) {
    if (e->kind == EXPR_TYPE) return e->as.type_expr.type;
    AstType *t = NULL;
    if (e->kind == EXPR_SPECIALIZE) {
        t = type_path(w, e->as.specialize.base);
        if (!t || t->kind != TYPE_NAMED) return NULL;
        t->as.named.generic_args = e->as.specialize.type_args;
        t->as.named.generic_arg_count = e->as.specialize.type_arg_count;
        return t;
    }
    if (e->kind != EXPR_IDENT && e->kind != EXPR_MEMBER) return NULL;
    AstType *base = e->kind == EXPR_MEMBER ? type_path(w, e->as.member.base) : NULL;
    if (e->kind == EXPR_MEMBER && !base) return NULL;
    t = ONE_NEW(w->arena, AstType);
    t->kind = TYPE_NAMED;
    t->loc = e->loc;
    t->as.named.base = base;
    t->as.named.name = e->kind == EXPR_MEMBER ? e->as.member.member : e->as.ident;
    return t;
}

/* `.a`, `.a(...)`, `E.a(...)`. NULL: something else. */
static AstPattern *from_member(const Forms *w, AstExpr *e, bool binds) {
    const AstExpr *callee = e->kind == EXPR_CALL ? e->as.call.callee : e;
    if (e->kind == EXPR_CALL && e->as.call.trailer_count) return NULL;
    AstType *type = NULL;
    if (callee->kind == EXPR_MEMBER) {
        type = e->kind == EXPR_CALL ? type_path(w, callee->as.member.base) : NULL;
        if (!type) return NULL;
    } else if (callee->kind != EXPR_IMPLICIT_MEMBER) {
        return NULL;
    }
    AstPattern *p = new_pattern(w, PAT_ENUM_CASE, e->loc);
    p->as.enum_case.type = type;
    p->as.enum_case.case_name = type ? callee->as.member.member : callee->as.ident;
    if (e->kind == EXPR_CALL) {
        p->as.enum_case.sub_pat = from_items(w, e->as.call.args, e->as.call.arg_count, e->loc, binds);
    }
    return p;
}

static AstPattern *from_expr(const Forms *w, AstExpr *e, bool binds) {
    AstPattern *p = NULL;
    if (e->fold_error) binds = false;
    switch (e->fold_error ? EXPR_ERROR : e->kind) {
        case EXPR_WILDCARD: return new_pattern(w, PAT_WILDCARD, e->loc);
        case EXPR_SELF:
        case EXPR_IDENT:
            if (!binds) break;
            p = new_pattern(w, PAT_IDENT, e->loc);
            p->as.ident = e->kind == EXPR_IDENT ? e->as.ident : (AstIdent){.name = sv_from_cstr("self"), .loc = e->loc};
            return p;
        case EXPR_TUPLE: return from_items(w, e->as.tuple.elems, e->as.tuple.elem_count, e->loc, binds);
        case EXPR_OPTIONAL_CHAIN:
            p = new_pattern(w, PAT_OPTIONAL, e->loc);
            p->as.optional.inner = from_expr(w, e->as.unary.inner, binds);
            return p;
        case EXPR_CAST:
            /* An operator binds closer than `as`, and what it gives is a value. */
            if (!sv_eq_cstr(e->as.cast.op, "as") || e->as.cast.expr->kind == EXPR_BINARY || e->as.cast.expr->kind == EXPR_CAST) break;
            p = new_pattern(w, PAT_IS, e->loc);
            p->as.is_pat.type = e->as.cast.type;
            p->as.is_pat.sub = from_expr(w, e->as.cast.expr, binds);
            return p;
        case EXPR_IMPLICIT_MEMBER:
        case EXPR_CALL: p = from_member(w, e, binds); break;
        default: break;
    }
    if (p) return p;
    walk_expr(w, e);
    p = new_pattern(w, PAT_EXPR, e->loc);
    p->as.expr_pat.expr = e;
    return p;
}

/* In place: others may hold the pointer. */
static void walk_pattern(const Forms *w, AstPattern *p, bool binds) {
    if (!p) return;
    switch (p->kind) {
        case PAT_VALUE_BINDING: walk_pattern(w, p->as.binding.inner, true); break;
        case PAT_OPTIONAL: walk_pattern(w, p->as.optional.inner, binds); break;
        case PAT_ENUM_CASE: walk_pattern(w, p->as.enum_case.sub_pat, binds); break;
        case PAT_IS: walk_pattern(w, p->as.is_pat.sub, binds); break;
        case PAT_TUPLE:
            for (uint32_t i = 0; i < p->as.tuple.elem_count; i++) walk_pattern(w, p->as.tuple.elems[i].pat, binds);
            break;
        case PAT_EXPR:
            if (p->as.expr_pat.expr) *p = *from_expr(w, p->as.expr_pat.expr, binds);
            break;
        default: break;
    }
}

static void walk_patterns(const Forms *w, AstPattern *const *pats, AstExpr *const *wheres, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        walk_pattern(w, pats[i], false);
        if (wheres) walk_expr(w, wheres[i]);
    }
}

/* ---- Expressions ---- */

static void walk_args(const Forms *w, const AstCallArg *args, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) walk_expr(w, args[i].value);
}

static void walk_trailers(const Forms *w, const AstTrailingClosure *trailers, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) walk_expr(w, trailers[i].closure);
}

static void walk_closure(const Forms *w, AstExpr *e) {
    for (uint32_t i = 0; i < e->as.closure.capture_count; i++) {
        AstCaptureItem *item = &e->as.closure.captures[i];
        if (item->init) walk_expr(w, item->init);
        else if (item->name.name.len) item->init = name_expr(w, item->name);
    }
    walk_stmts(w, e->as.closure.body, e->as.closure.body_count);
}

/* A long chain of operators is a deep tree to the left: that side is a loop. */
static void walk_operators(const Forms *w, AstExpr *e) {
    while (e && (e->kind == EXPR_BINARY || e->kind == EXPR_ASSIGN)) {
        walk_expr(w, e->as.op_expr.rhs);
        e = e->as.op_expr.lhs;
    }
    walk_expr(w, e);
}

static void walk_expr(const Forms *w, AstExpr *e) {
    if (!e) return;
    switch (e->kind) {
        case EXPR_STRING_INTERP:
            for (uint32_t i = 0; i < e->as.interp.part_count; i++) walk_expr(w, e->as.interp.parts[i]);
            break;
        case EXPR_MEMBER: walk_expr(w, e->as.member.base); break;
        case EXPR_OPTIONAL_CHAIN:
        case EXPR_FORCE_UNWRAP:
        case EXPR_AWAIT:
        case EXPR_UNSAFE:
        case EXPR_CONSUME:
        case EXPR_COPY:
        case EXPR_EACH:
        case EXPR_REPEAT:
        case EXPR_INOUT: walk_expr(w, e->as.unary.inner); break;
        case EXPR_CALL:
        case EXPR_SUBSCRIPT:
            walk_expr(w, e->as.call.callee);
            walk_args(w, e->as.call.args, e->as.call.arg_count);
            walk_trailers(w, e->as.call.trailers, e->as.call.trailer_count);
            break;
        case EXPR_SPECIALIZE: walk_expr(w, e->as.specialize.base); break;
        case EXPR_BINARY:
        case EXPR_ASSIGN: walk_operators(w, e); break;
        case EXPR_PREFIX:
        case EXPR_POSTFIX:
            walk_expr(w, e->as.op_expr.lhs);
            walk_expr(w, e->as.op_expr.rhs);
            break;
        case EXPR_TERNARY:
            walk_expr(w, e->as.ternary.cond);
            walk_expr(w, e->as.ternary.then_expr);
            walk_expr(w, e->as.ternary.else_expr);
            break;
        case EXPR_CAST: walk_expr(w, e->as.cast.expr); break;
        case EXPR_TRY: walk_expr(w, e->as.try_expr.expr); break;
        case EXPR_CLOSURE: walk_closure(w, e); break;
        case EXPR_TUPLE: walk_args(w, e->as.tuple.elems, e->as.tuple.elem_count); break;
        case EXPR_ARRAY:
            for (uint32_t i = 0; i < e->as.array.elem_count; i++) walk_expr(w, e->as.array.elems[i]);
            break;
        case EXPR_DICT:
            for (uint32_t i = 0; i < e->as.dict.elem_count; i++) {
                walk_expr(w, e->as.dict.elems[i].key);
                walk_expr(w, e->as.dict.elems[i].value);
            }
            break;
        case EXPR_KEYPATH:
            for (uint32_t i = 0; i < e->as.keypath.comp_count; i++) {
                walk_args(w, e->as.keypath.comps[i].args, e->as.keypath.comps[i].arg_count);
            }
            break;
        case EXPR_POUND_EXPR:
            walk_args(w, e->as.pound.args, e->as.pound.arg_count);
            walk_trailers(w, e->as.pound.trailers, e->as.pound.trailer_count);
            walk_expr(w, e->as.pound.expansion);
            break;
        case EXPR_IF:
        case EXPR_SWITCH:
        case EXPR_DO: walk_stmts(w, &e->as.stmt_expr.stmt, 1); break;
        default: break;
    }
}

/* ---- Statements ---- */

static void walk_conditions(const Forms *w, AstCondition *conds, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        AstCondition *c = &conds[i];
        if (c->kind == COND_BINDING && !c->expr && c->pattern && c->pattern->kind == PAT_IDENT) {
            c->expr = name_expr(w, c->pattern->as.ident);
        }
        walk_pattern(w, c->pattern, c->kind == COND_BINDING);
        walk_expr(w, c->expr);
    }
}

static void walk_if(const Forms *w, AstStmt *s) {
    for (; s && s->kind == STMT_IF; s = s->as.if_stmt.else_if) {
        walk_conditions(w, s->as.if_stmt.conds, s->as.if_stmt.cond_count);
        walk_stmts(w, s->as.if_stmt.then_body, s->as.if_stmt.then_count);
        walk_stmts(w, s->as.if_stmt.else_body, s->as.if_stmt.else_count);
    }
}

static void walk_switch(const Forms *w, AstStmt *s) {
    walk_expr(w, s->as.switch_stmt.subject);
    for (uint32_t i = 0; i < s->as.switch_stmt.case_count; i++) {
        AstSwitchCase *c = &s->as.switch_stmt.cases[i];
        walk_patterns(w, c->patterns, c->where_clauses, c->pattern_count);
        walk_stmts(w, c->stmts, c->stmt_count);
    }
}

static void walk_do(const Forms *w, AstStmt *s) {
    walk_stmts(w, s->as.do_stmt.body, s->as.do_stmt.body_count);
    for (uint32_t i = 0; i < s->as.do_stmt.catch_count; i++) {
        AstCatchClause *c = &s->as.do_stmt.catches[i];
        walk_patterns(w, c->patterns, c->where_clauses, c->pattern_count);
        walk_stmts(w, c->body, c->body_count);
    }
}

static void walk_stmt(const Forms *w, AstStmt *s) {
    while (s->kind == STMT_LABELED) s = s->as.labeled.stmt;
    switch (s->kind) {
        case STMT_DECL: walk_decl(w, s->as.decl); break;
        case STMT_EXPR:
        case STMT_RETURN:
        case STMT_THROW: walk_expr(w, s->as.expr); break;
        case STMT_DEFER: walk_stmts(w, s->as.block.body, s->as.block.body_count); break;
        case STMT_IF: walk_if(w, s); break;
        case STMT_GUARD:
            walk_conditions(w, s->as.if_stmt.conds, s->as.if_stmt.cond_count);
            walk_stmts(w, s->as.if_stmt.else_body, s->as.if_stmt.else_count);
            break;
        case STMT_SWITCH: walk_switch(w, s); break;
        case STMT_FOR_IN:
            walk_pattern(w, s->as.for_in.pattern, !s->as.for_in.is_case);
            walk_expr(w, s->as.for_in.sequence);
            walk_expr(w, s->as.for_in.where_expr);
            walk_stmts(w, s->as.for_in.body, s->as.for_in.body_count);
            break;
        case STMT_WHILE:
            walk_conditions(w, s->as.while_stmt.conds, s->as.while_stmt.cond_count);
            walk_stmts(w, s->as.while_stmt.body, s->as.while_stmt.body_count);
            break;
        case STMT_REPEAT_WHILE:
            walk_stmts(w, s->as.repeat_while.body, s->as.repeat_while.body_count);
            walk_expr(w, s->as.repeat_while.cond);
            break;
        case STMT_DO: walk_do(w, s); break;
        default: break;
    }
}

static void walk_stmts(const Forms *w, AstStmt *const *stmts, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) walk_stmt(w, stmts[i]);
}

/* ---- Declarations ---- */

static void walk_accessors(const Forms *w, const AstAccessor *list, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) walk_stmts(w, list[i].body, list[i].body_count);
}

static void walk_params(const Forms *w, const AstParam *params, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) walk_expr(w, params[i].default_val);
}

/* `subscript(i: Int) -> T { body }`, as the parser makes it for a variable. */
static void write_getter(const Forms *w, AstDecl *d) {
    AstAccessor *get = ARENA_ALLOC(w->arena, AstAccessor);
    *get = (AstAccessor){.kind = sv_from_cstr("get"), .has_body = true, .body = d->as.func_decl.body,
                         .body_count = d->as.func_decl.body_count, .body_end = d->as.func_decl.body_end};
    d->as.func_decl.accessors = get;
    d->as.func_decl.accessor_count = 1;
    d->as.func_decl.has_body = false;
    d->as.func_decl.body = NULL;
    d->as.func_decl.body_count = 0;
}

static void walk_decl(const Forms *w, AstDecl *d) {
    switch (d->kind) {
        case DECL_STRUCT:
        case DECL_CLASS:
        case DECL_ACTOR:
        case DECL_ENUM:
        case DECL_PROTOCOL:
        case DECL_EXTENSION:
            for (uint32_t i = 0; i < d->as.type_decl.member_count; i++) walk_decl(w, d->as.type_decl.members[i]);
            break;
        case DECL_ENUM_CASE:
            for (uint32_t i = 0; i < d->as.enum_case.elem_count; i++) {
                walk_params(w, d->as.enum_case.elems[i].assoc_params, d->as.enum_case.elems[i].assoc_count);
                walk_expr(w, d->as.enum_case.elems[i].raw_value);
            }
            break;
        case DECL_FUNC:
        case DECL_INIT:
        case DECL_DEINIT:
        case DECL_SUBSCRIPT:
            if (d->kind == DECL_SUBSCRIPT && d->as.func_decl.has_body && !d->as.func_decl.accessor_count) write_getter(w, d);
            walk_params(w, d->as.func_decl.params, d->as.func_decl.param_count);
            walk_stmts(w, d->as.func_decl.body, d->as.func_decl.body_count);
            walk_accessors(w, d->as.func_decl.accessors, d->as.func_decl.accessor_count);
            break;
        case DECL_VAR:
        case DECL_LET:
            for (uint32_t i = 0; i < d->as.var_decl.binding_count; i++) {
                AstPatternBinding *b = &d->as.var_decl.bindings[i];
                walk_pattern(w, b->pattern, true);
                walk_expr(w, b->init);
                walk_accessors(w, b->accessors, b->accessor_count);
            }
            break;
        case DECL_POUND_EXPR: walk_expr(w, d->as.pound_decl.expr); break;
        case DECL_STMT: walk_stmt(w, d->as.stmt_decl.stmt); break;
        default: break;
    }
}

void one_normal_body(Arena *arena, AstDecl *decl) {
    Forms w = {arena};
    walk_decl(&w, decl);
}

void one_normal_forms(OneCx *cx, SourceFile *file) {
    Forms w = {cx->arena};
    for (uint32_t i = 0; i < file->decl_count; i++) walk_decl(&w, file->decls[i]);
}
