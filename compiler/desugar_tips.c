/* The macros of tips: `@Parameter` and `#Rule`.
 *
 * `@Parameter static var x: T = v` adds the stored property `$x` and makes `x` read and write it.
 *
 * `#Rule(input) { ... }` turns the closure into calls that build an expression. There are three languages for it, and
 * the reference compiler's macro tells them apart by how the use is written:
 * - A parameter, an input whose name starts with `$`: that of `#Predicate`, except for `== nil`.
 * - An event, any other input: only a comparison of `donations.count` with an integer literal.
 * - Several inputs, or `&&` and `||` over one event: a rule for each condition, and rules of rules.
 * Everything else, and what that macro accepts but translates into something else than was written, is refused. */

#include "desugar_macro.h"
#include <string.h>

/* A `#line` in code that a macro moves was replaced before, and is another thing for the reference compiler. */
static bool has_pound(const Mac *m, uint32_t from, uint32_t end) {
    for (uint32_t i = from; i < end; i++) {
        if (m->tokens[i].kind == TOK_HASH_IDENT || m->tokens[i].kind == TOK_HASH_IF) return true;
    }
    return false;
}

/* ---- @Parameter ---- */

static bool is_word(const Mac *m, uint32_t i, const char *word) { return sv_eq_cstr(mac_token_text(m, i), word); }

/* Is `i` an operator or cast that needs more on its right? A `!` or `?` that ends a value touches it. */
static bool goes_on(const Mac *m, uint32_t i) {
    const TokKind k = m->tokens[i].kind;
    if (k == TOK_OP) return m->tokens[i].start != mac_token_end(m, i - 1);
    return k == TOK_COLON || is_word(m, i, "as") || is_word(m, i, "is");
}

/* The last token of the initial value that starts at `i`: the declaration ends with its line, or before `;` or `}`. */
static uint32_t value_end(const Mac *m, uint32_t i) {
    for (;; i++) {
        const TokKind k = m->tokens[i].kind, next = m->tokens[i + 1].kind;
        const bool opens = k == TOK_LPAREN || k == TOK_LBRACE || k == TOK_LBRACKET || k == TOK_STRING_HEAD;
        const uint32_t close = opens ? mac_closing(m, i) : 0;
        if (close) {
            i = close - 1;
            continue;
        }
        if (next == TOK_EOF || next == TOK_SEMI || next == TOK_RBRACE) return i;
        const uint32_t end = mac_token_end(m, i);
        const bool same_line = !memchr(m->c->source.ptr + end, '\n', m->tokens[i + 1].start - end);
        const bool joined = next == TOK_OP || next == TOK_COLON || is_word(m, i + 1, "as") || is_word(m, i + 1, "is");
        if (!same_line && !joined && !goes_on(m, i)) return i;
    }
}

/* The macro copies the text up to the end of the line, and a `//` there hides what it writes after that. */
static bool ends_in_comment(const Mac *m, uint32_t last) {
    const char *s = m->c->source.ptr;
    for (uint32_t i = mac_token_end(m, last); i + 1 < m->tokens[last + 1].start && s[i] != '\n'; i++) {
        if (s[i] == '/' && s[i + 1] == '/') return true;
    }
    return false;
}

#define ACCESS_MODS (MOD_PUBLIC | MOD_PRIVATE | MOD_FILEPRIVATE | MOD_INTERNAL | MOD_PACKAGE)
#define SETTER_MODS (MOD_PUBLIC_SET | MOD_PRIVATE_SET | MOD_FILEPRIV_SET | MOD_INTERNAL_SET | MOD_PACKAGE_SET)

/* The access of `$x`. `private(set)` alone becomes `private`: the macro copies the word and not what is behind it. */
static const char *access_of(uint64_t mods) {
    if (mods & (MOD_PUBLIC | MOD_PUBLIC_SET)) return "public ";
    if (mods & (MOD_PACKAGE | MOD_PACKAGE_SET)) return "package ";
    if (mods & (MOD_INTERNAL | MOD_INTERNAL_SET)) return "internal ";
    if (mods & (MOD_FILEPRIVATE | MOD_FILEPRIV_SET)) return "fileprivate ";
    return mods & (MOD_PRIVATE | MOD_PRIVATE_SET) ? "private " : "";
}

typedef struct Generics {
    const AstType *of;
    bool found;
} Generics;

/* Is this a generic type with one of the names in `Outer.Inner`? */
static DsWalk find_generic(void *ctx, AstDecl **slot, const DsScope *scope) {
    (void)scope;
    Generics *g = (Generics *)ctx;
    const AstDecl *d = *slot;
    if (d->kind != DECL_STRUCT && d->kind != DECL_ENUM && d->kind != DECL_CLASS) return DS_GO;
    for (const AstType *t = g->of; t && t->kind == TYPE_NAMED && !g->found; t = t->as.named.base) {
        g->found = d->as.type_decl.generics.param_count > 0 && sv_eq(d->as.type_decl.name.name, t->as.named.name.name);
    }
    return g->found ? DS_STOP : DS_GO;
}

static const char *owner_problem(const Mac *m, const AstDecl *owner) {
    if (!owner) return "'@Parameter' outside of a type";
    AstDeclKind kind = owner->kind;
    bool generic = owner->as.type_decl.generics.param_count > 0;
    if (kind == DECL_EXTENSION) {
        const DsFacts *f = m->c->facts;
        Generics g = { .of = owner->as.type_decl.ext_type };
        kind = f->type_kind ? f->type_kind(f->ctx, owner, g.of) : DECL_ERROR;
        ds_walk_file(&(DsVisitor){ .ctx = &g, .decl = find_generic }, m->sf);
        generic = g.found || owner->as.type_decl.where_clause.req_count > 0;
    }
    if (kind == DECL_CLASS || kind == DECL_ACTOR) return "'@Parameter' in a class";
    if (kind == DECL_PROTOCOL) return "'@Parameter' in a protocol";
    if (kind != DECL_STRUCT && kind != DECL_ENUM) return "'@Parameter' in an extension of a type that is not known";
    for (const DsScope *s = m->owner_scope; s; s = s->parent) {
        if (s->decl && (s->decl->kind == DECL_FUNC || s->decl->kind == DECL_INIT)) {
            generic |= s->decl->as.func_decl.generics.param_count > 0;
        } else if (s->decl && (s->decl->kind == DECL_STRUCT || s->decl->kind == DECL_ENUM || s->decl->kind == DECL_CLASS)) {
            generic |= s->decl->as.type_decl.generics.param_count > 0;
        }
    }
    return generic ? "'@Parameter' in a generic type" : NULL;
}

bool mac_expand_tip_parameter(Mac *m, const AstDecl *owner, AstDecl *d, const AstAttr *attr, DsVec *out) {
    const char *problem = owner_problem(m, owner);
    if (problem) return mac_refuse(m, attr->loc, problem);
    AstPatternBinding *b = d->kind == DECL_VAR && d->as.var_decl.binding_count == 1 ? &d->as.var_decl.bindings[0] : NULL;
    if (!b || !b->pattern || b->pattern->kind != PAT_IDENT || b->has_accessor_block || b->accessor_count > 0) {
        return mac_refuse(m, attr->loc, "'@Parameter' on something else than one variable without accessors");
    }
    if (!b->type || !b->init || b->type->kind == TYPE_IUO) {
        return mac_refuse(m, attr->loc, "'@Parameter' needs a type and an initial value");
    }
    const uint64_t mods = d->mods;
    if (!(mods & MOD_STATIC) || (mods & ~(uint64_t)(MOD_STATIC | ACCESS_MODS | SETTER_MODS)) ||
        ((mods & ACCESS_MODS) && (mods & SETTER_MODS))) {
        return mac_refuse(m, attr->loc, "'@Parameter' needs a static property with no more than an access level");
    }
    const DsFacts *f = m->c->facts;
    for (uint32_t i = 0; i < d->attrs.count; i++) {
        const AstAttr *a = &d->attrs.items[i];
        if (a != attr && !(f->plain_attr && f->plain_attr(f->ctx, a))) {
            return mac_refuse(m, attr->loc, "'@Parameter' together with another custom attribute");
        }
    }
    AstCallArg *args;
    uint32_t count;
    if (!ds_parse_attr_args(m->c, attr, &args, &count)) {
        return mac_refuse(m, attr->loc, "the options of '@Parameter' cannot be parsed");
    }
    for (uint32_t i = 0; i < count; i++) {
        const AstExprKind k = args[i].value->kind;
        if (args[i].label.len > 0 || (k != EXPR_IMPLICIT_MEMBER && k != EXPR_MEMBER && k != EXPR_IDENT)) {
            return mac_refuse(m, attr->loc, "an option of '@Parameter' that is more than a name");
        }
    }
    /* The key of the stored value is the name with all that is written up to the colon. */
    if (!mac_lex_file(m, attr->loc)) return false;
    const AstIdent *id = &b->pattern->as.ident;
    const char *source = m->c->source.ptr;
    if (id->backticked) return mac_refuse(m, attr->loc, "'@Parameter' on a name in backticks");
    if (id->name.ptr < source || id->name.ptr + id->name.len >= source + m->c->source.len) {
        return mac_refuse(m, attr->loc, "this property is not in the text of the file");
    }
    const uint32_t at = mac_token_at(m, (uint32_t)(id->name.ptr - source));
    if (id->name.ptr[id->name.len] != ':' || m->tokens[at + 1].kind != TOK_COLON) {
        return mac_refuse(m, attr->loc, "'@Parameter' on a name with something between it and the colon");
    }
    uint32_t first = at + 2;
    while (m->tokens[first].kind != TOK_EOF && !is_word(m, first, "=")) first++;
    if (m->tokens[first].kind == TOK_EOF) return mac_refuse(m, attr->loc, "the initial value was not found in the text");
    const uint32_t last = value_end(m, ++first);
    if (has_pound(m, first, last + 1)) return mac_refuse(m, attr->loc, "'#' in the initial value of a '@Parameter'");
    if (ends_in_comment(m, last)) return mac_refuse(m, attr->loc, "a comment behind the initial value of a '@Parameter'");

    Text t = { .c = m->c };
    mac_begin_members(&t, owner->kind);
    mac_put(&t, "%sstatic nonisolated(unsafe) var " DOLLAR "%v: Tips.Parameter<%t> = Tips.Parameter(Self.self, \"+%v\", %e",
            access_of(mods), id->name, b->type, id->name, b->init);
    for (uint32_t i = 0; i < count; i++) mac_put(&t, ", %e", args[i].value);
    mac_put(&t, ")\n");
    if (!mac_end_members(m, &t, attr->loc, out)) return false;
    Text a = { .c = m->c };
    mac_put(&a, "get { " DOLLAR "%v.wrappedValue }\nset { " DOLLAR "%v.wrappedValue = newValue }", id->name, id->name);
    if (!mac_set_accessors(m, b, &a, attr->loc)) return false;
    b->init = NULL;
    d->attrs = mac_without_attr(m, d->attrs, attr);
    ds_push(m->c, out, d);
    return true;
}

/* ---- #Rule: small questions ---- */

static const struct Comparison {
    const char *op, *build, *name;
} k_comparisons[] = {
    { "==", "build_Equal", "equal" }, { "!=", "build_NotEqual", "notEqual" },
    { "<", "build_Comparison", "lessThan" }, { "<=", "build_Comparison", "lessThanOrEqual" },
    { ">", "build_Comparison", "greaterThan" }, { ">=", "build_Comparison", "greaterThanOrEqual" },
};

static const struct Comparison *comparison(const AstExpr *e) {
    if (e->kind != EXPR_BINARY || e->fold_error) return NULL;
    for (size_t i = 0; i < sizeof(k_comparisons) / sizeof(k_comparisons[0]); i++) {
        if (sv_eq_cstr(e->as.op_expr.op, k_comparisons[i].op)) return &k_comparisons[i];
    }
    return NULL;
}

static bool is_logic(const AstExpr *e) {
    return e->kind == EXPR_BINARY && !e->fold_error &&
           (sv_eq_cstr(e->as.op_expr.op, "&&") || sv_eq_cstr(e->as.op_expr.op, "||"));
}

/* `x` in `(x)`, `((x))` and `x`. */
static AstExpr *inside(AstExpr *e) {
    while (e->kind == EXPR_TUPLE && e->as.tuple.elem_count == 1 && e->as.tuple.elems[0].label.len == 0) {
        e = e->as.tuple.elems[0].value;
    }
    return e;
}

static AstExpr *only_value(const AstExpr *closure, bool *returned) {
    if (closure->as.closure.body_count != 1) return NULL;
    const AstStmt *s = closure->as.closure.body[0];
    *returned = s->kind == STMT_RETURN;
    return s->kind == STMT_EXPR || s->kind == STMT_RETURN ? s->as.expr : NULL;
}

/* The number in `$0`, or -1. */
static int anonymous_index(const AstExpr *e) {
    if (e->kind != EXPR_IDENT || e->as.ident.name.len < 2 || e->as.ident.name.ptr[0] != '$') return -1;
    int n = 0;
    for (size_t i = 1; i < e->as.ident.name.len; i++) {
        const char ch = e->as.ident.name.ptr[i];
        if (ch < '0' || ch > '9' || n > 9999) return -1;
        n = n * 10 + (ch - '0');
    }
    return n;
}

/* Which parameter of the closure `e` names, or -1. In a closure without a list they are `$0`, `$1`, ... */
static int param_index(const AstExpr *closure, const AstExpr *e) {
    if (closure->as.closure.param_count == 0) return anonymous_index(e);
    for (uint32_t i = 0; e->kind == EXPR_IDENT && i < closure->as.closure.param_count; i++) {
        if (sv_eq(closure->as.closure.params[i].first_name.name, e->as.ident.name)) return (int)i;
    }
    return -1;
}

typedef struct Uses {
    DsCtx *c;
    const AstExpr *closure;
    int index;              /* the one parameter that is used, or -1 */
    bool several;
    bool unclear;           /* a statement in a closure, which may declare the name again */
    bool rename;            /* `$1` becomes `$0` */
} Uses;

static DsWalk use_expr(void *ctx, AstExpr **slot, const DsScope *scope) {
    Uses *u = (Uses *)ctx;
    const bool nested = scope && scope->closure;
    const bool named = u->closure->as.closure.param_count > 0;
    const int own = anonymous_index(*slot);
    if (own >= 0 && (nested || named)) {
        u->unclear |= own > 0 || !nested;   /* of the closure in between */
        return DS_GO;
    }
    const int i = param_index(u->closure, *slot);
    if (i < 0) return DS_GO;
    u->several |= u->index >= 0 && u->index != i;
    u->index = i;
    if (u->rename && !named) *slot = ds_ident(u->c, sv_from_cstr("$0"), (*slot)->loc);
    return DS_GO;
}

static DsWalk use_stmt(void *ctx, AstStmt **slot, const DsScope *scope) {
    (void)scope;
    if ((*slot)->kind != STMT_EXPR && (*slot)->kind != STMT_RETURN) ((Uses *)ctx)->unclear = true;
    return DS_GO;
}

/* What `*slot`, a part of the closure's body, uses of the parameters. */
static Uses uses_in(Mac *m, const AstExpr *closure, AstExpr **slot, bool rename) {
    Uses u = { .c = m->c, .closure = closure, .index = -1, .rename = rename };
    const DsVisitor v = { .ctx = &u, .expr = use_expr, .stmt = use_stmt };
    ds_walk_expr(&v, slot, NULL);
    return u;
}

/* ---- #Rule: events ---- */

/* The closure of a rule: the macro keeps a type only if the closure has one parameter. */
static bool put_params(Mac *m, Text *t, const AstExpr *closure) {
    if (closure->as.closure.param_count == 0) return true;
    const AstClosureParam *p = &closure->as.closure.params[0];
    if (closure->as.closure.param_count > 1 || p->is_variadic || p->attrs.count > 0 || p->second_name.name.len > 0) {
        return mac_refuse(m, closure->loc, "this parameter of a rule's closure");
    }
    if (p->type) mac_put(t, "(%n: PredicateExpressions.Variable<%t>) in ", &p->first_name, p->type);
    else mac_put(t, "%n in ", &p->first_name);
    return true;
}

/* `{ $0.name == 1 }`, also the other way round. The operator stays as it is written then. */
static bool put_filter(Mac *m, Text *t, const AstExpr *call) {
    static const char k_why[] = "a filter of donations that is not one comparison of a property with a literal";
    const AstExpr *closure = call->as.call.arg_count == 1 ? call->as.call.args[0].value : NULL;
    if (!closure || closure->kind != EXPR_CLOSURE || call->as.call.args[0].label.len > 0 || closure->as.closure.param_count > 1) {
        return mac_refuse(m, call->loc, k_why);
    }
    bool returned;
    const AstExpr *e = only_value(closure, &returned);
    const struct Comparison *op = e && !returned ? comparison(e) : NULL;
    if (!op) return mac_refuse(m, call->loc, k_why);
    const bool swapped = e->as.op_expr.lhs->kind != EXPR_MEMBER;
    const AstExpr *member = swapped ? e->as.op_expr.rhs : e->as.op_expr.lhs;
    AstExpr *value = swapped ? e->as.op_expr.lhs : e->as.op_expr.rhs;
    const AstExprKind k = value->kind;
    if (member->kind != EXPR_MEMBER || !member->as.member.base || param_index(closure, member->as.member.base) != 0 ||
        (k != EXPR_INT && k != EXPR_FLOAT && k != EXPR_STRING && k != EXPR_STRING_INTERP && k != EXPR_BOOL && k != EXPR_NIL)) {
        return mac_refuse(m, call->loc, k_why);
    }
    const Uses u = uses_in(m, closure, &value, false);
    if (u.index >= 0 || u.unclear) return mac_refuse(m, call->loc, "a donation inside of the literal it is compared with");
    mac_put(t, ", keyPath: \\.%n, op: .%s, value: %e)", &member->as.member.member, op->name, value);
    return true;
}

/* `$0.donations`, and `.donatedWithin(...)`, `.filter(...)` and the like behind it. */
static bool put_donations(Mac *m, Text *t, const AstExpr *closure, const AstExpr *e) {
    if (e->kind == EXPR_MEMBER && sv_eq_cstr(e->as.member.member.name, "donations") && e->as.member.base &&
        param_index(closure, e->as.member.base) == 0) {
        mac_put(t, "PredicateExpressions.build_KeyPath(root: PredicateExpressions.build_Arg(%e), keyPath: \\.donations)",
                e->as.member.base);
        return true;
    }
    const AstExpr *callee = e->kind == EXPR_CALL && e->as.call.trailer_count == 0 ? e->as.call.callee : NULL;
    if (!callee || callee->kind != EXPR_MEMBER || !callee->as.member.base) {
        return mac_refuse(m, e->loc, "a rule of an event has to count its 'donations'");
    }
    const StrView name = callee->as.member.member.name;
    const AstCallArg *arg = e->as.call.arg_count == 1 ? &e->as.call.args[0] : NULL;
    const bool within = sv_eq_cstr(name, "donatedWithin"), filter = sv_eq_cstr(name, "filter");
    /* The macro writes `largestSubset` for both. */
    const bool subset = sv_eq_cstr(name, "largestSubset") || sv_eq_cstr(name, "smallestSubset");
    const bool fits = arg && (within ? arg->label.len == 0
                                     : filter || (subset && sv_eq_cstr(arg->label, "groupedBy") && arg->value->kind == EXPR_KEYPATH));
    if (!fits) return mac_refuse_name(m, e->loc, "not supported in a rule of an event:", name);
    mac_put(t, "PredicateExpressions.build_%s(", within ? "donatedWithin" : filter ? "DonationFilter" : "largestSubset");
    if (!put_donations(m, t, closure, callee->as.member.base)) return false;
    if (filter) return put_filter(m, t, e);
    AstExpr *value = arg->value;
    const Uses u = uses_in(m, closure, &value, false);
    if (u.index >= 0 || u.unclear) return mac_refuse(m, e->loc, "the event in an argument inside of its rule");
    mac_put(t, subset ? ", groupedBy: %e)" : ", %e)", value);
    return true;
}

static bool put_count(Mac *m, Text *t, const AstExpr *closure, AstExpr *e) {
    if (e->kind == EXPR_INT) {
        mac_put(t, "PredicateExpressions.build_Arg(%e)", e);
        return true;
    }
    if (e->kind != EXPR_MEMBER || !e->as.member.base || !sv_eq_cstr(e->as.member.member.name, "count")) {
        return mac_refuse(m, e->loc, "a rule of an event compares something else than 'donations.count' and an integer literal");
    }
    mac_put(t, "PredicateExpressions.build_KeyPath(root: ");
    if (!put_donations(m, t, closure, e->as.member.base)) return false;
    mac_put(t, ", keyPath: \\.count)");
    return true;
}

/* `{ $0.donations.count > 2 }`. NULL after a refusal. */
static AstExpr *event_closure(Mac *m, const AstExpr *closure) {
    bool returned;
    const AstExpr *e = only_value(closure, &returned);
    const struct Comparison *op = e && !returned ? comparison(e) : NULL;
    if (!op || (e->as.op_expr.lhs->kind == EXPR_INT) == (e->as.op_expr.rhs->kind == EXPR_INT)) {
        mac_refuse(m, closure->loc, "a rule of an event has to compare its 'donations.count' with an integer literal");
        return NULL;
    }
    Text t = { .c = m->c };
    mac_put(&t, "let x = { ");
    if (!put_params(m, &t, closure)) return NULL;
    mac_put(&t, "PredicateExpressions.%s(lhs: ", op->build);
    if (!put_count(m, &t, closure, e->as.op_expr.lhs)) return NULL;
    mac_put(&t, ", rhs: ");
    if (!put_count(m, &t, closure, e->as.op_expr.rhs)) return NULL;
    if (strcmp(op->build, "build_Comparison") == 0) mac_put(&t, ", op: .%s", op->name);
    mac_put(&t, ") }\n");
    AstExpr *out;
    return mac_expression(m, &t, closure->loc, &out) ? out : NULL;
}

/* ---- #Rule: parameters ---- */

/* `"\(x.y)"`: the macro writes the calls for `x.y` into the string, on several lines, and that is an error. */
static DsWalk find_interpolation(void *ctx, AstExpr **slot, const DsScope *scope) {
    (void)scope;
    const AstExpr *e = *slot;
    for (uint32_t i = 0; e->kind == EXPR_STRING_INTERP && i < e->as.interp.part_count; i++) {
        const AstExprKind k = e->as.interp.parts[i]->kind;
        if (k != EXPR_STRING && k != EXPR_IDENT) *(bool *)ctx = true;
    }
    return DS_GO;
}

static DsWalk count_nil(void *ctx, AstExpr **slot, const DsScope *scope) {
    (void)scope;
    *(uint32_t *)ctx += (*slot)->kind == EXPR_NIL;
    return DS_GO;
}

/* The closure of a predicate. `x == nil` as a whole becomes an `if` with two spellings of `nil`; in other places that
 * `if` is an error. */
static AstExpr *parameter_closure(Mac *m, AstExpr *closure) {
    uint32_t nils = 0;
    bool calculates = false;
    ds_walk_expr(&(DsVisitor){ .ctx = &calculates, .expr = find_interpolation }, &closure, NULL);
    if (calculates) {
        mac_refuse(m, closure->loc, "an interpolation in a rule that is more than a name");
        return NULL;
    }
    ds_walk_expr(&(DsVisitor){ .ctx = &nils, .expr = count_nil }, &closure, NULL);
    if (nils == 0) return mac_predicate_closure(m, closure);
    bool returned = false;
    AstExpr *e = only_value(closure, &returned);
    if (e) e = inside(e);
    const bool equality = e && e->kind == EXPR_BINARY && (sv_eq_cstr(e->as.op_expr.op, "==") || sv_eq_cstr(e->as.op_expr.op, "!="));
    const bool left = equality && e->as.op_expr.lhs->kind == EXPR_NIL;
    if (nils > 1 || !equality || (!left && e->as.op_expr.rhs->kind != EXPR_NIL)) {
        mac_refuse(m, closure->loc, "'nil' in a rule that is more than a comparison with it");
        return NULL;
    }
    AstExpr *out = mac_predicate_closure(m, closure);
    if (!out) return NULL;
    AstExpr *now = only_value(out, &returned), *before = ds_clone_expr(m->c, now);
    Text a = { .c = m->c }, b = { .c = m->c }, t = { .c = m->c };
    mac_put(&a, "let x = PredicateExpressions.build_NilLiteral()\n");
    mac_put(&b, "let x = PredicateExpressions.build_Arg(nil)\n");
    if (!mac_expression(m, &a, closure->loc, &now->as.call.args[left ? 0 : 1].value) ||
        !mac_expression(m, &b, closure->loc, &before->as.call.args[left ? 0 : 1].value)) {
        return NULL;
    }
    mac_put(&t, "let x = { %sif #available(macOS 15.4, iOS 18.4, macCatalyst 18.4, tvOS 18.4, visionOS 2.4, watchOS 11.4, *) "
            "{\n%e\n} else {\n%e\n}\n}\n", returned ? "return " : "", now, before);
    AstExpr *body;
    if (!mac_expression(m, &t, closure->loc, &body)) return NULL;
    out->as.closure.body = body->as.closure.body;
    out->as.closure.body_count = body->as.closure.body_count;
    return out;
}

/* ---- #Rule: one input, several inputs ---- */

typedef struct Rule {
    Mac *m;
    SrcLoc loc;
    const AstCallArg *inputs;
    uint32_t count;
    const AstExpr *closure;
} Rule;

static bool is_event(const AstExpr *input) {
    const StrView name = input->kind == EXPR_MEMBER ? input->as.member.member.name : input->as.ident.name;
    return name.ptr[0] != '$';
}

/* `Tips.Rule(input) { ... }`. NULL after a refusal. */
static AstExpr *simple_rule(const Rule *r, uint32_t index, AstExpr *closure) {
    Mac *m = r->m;
    AstExpr *input = r->inputs[index].value;
    AstExpr *built = is_event(input) ? event_closure(m, closure) : parameter_closure(m, closure), *out;
    if (!built) return NULL;
    Text t = { .c = m->c };
    mac_put(&t, "let x = Tips.Rule(%e) { }\n", input);
    if (!mac_expression(m, &t, r->loc, &out)) return NULL;
    out->as.call.trailers[0].closure = built;
    return out;
}

/* Does it consist of literals? */
static bool is_constant(const AstExpr *e) {
    switch (e->kind) {
        case EXPR_INT: case EXPR_FLOAT: case EXPR_STRING: case EXPR_STRING_INTERP: case EXPR_BOOL: case EXPR_NIL:
        case EXPR_ARRAY: case EXPR_DICT:
            return true;
        case EXPR_PREFIX: return sv_eq_cstr(e->as.op_expr.op, "-") && e->as.op_expr.rhs && is_constant(e->as.op_expr.rhs);
        case EXPR_BINARY:
            return (sv_eq_cstr(e->as.op_expr.op, "+") || sv_eq_cstr(e->as.op_expr.op, "-") || sv_eq_cstr(e->as.op_expr.op, "*") ||
                    sv_eq_cstr(e->as.op_expr.op, "/")) &&
                   is_constant(e->as.op_expr.lhs) && is_constant(e->as.op_expr.rhs);
        default: return false;
    }
}

/* The macro asks the first operand which input a condition is about, and the next one only after a literal. */
static int subject(const Rule *r, const AstExpr *e) {
    for (;;) {
        switch (e->kind) {
            case EXPR_IDENT: return param_index(r->closure, e);
            case EXPR_MEMBER: e = e->as.member.base; break;
            case EXPR_CALL:
                if (e->as.call.callee->kind != EXPR_MEMBER) return -1;
                e = e->as.call.callee->as.member.base;
                break;
            case EXPR_SUBSCRIPT: e = e->as.call.callee; break;
            case EXPR_BINARY: e = is_constant(e->as.op_expr.lhs) ? e->as.op_expr.rhs : e->as.op_expr.lhs; break;
            default: return -1;
        }
        if (!e) return -1;
    }
}

static bool put_rule(const Rule *r, Text *t, AstExpr *e);

/* `a && (b && c)` is one list. */
static bool put_operands(const Rule *r, Text *t, AstExpr *e, StrView op, uint32_t *n) {
    AstExpr *in = inside(e);
    if (is_logic(in) && sv_eq(in->as.op_expr.op, op)) {
        return put_operands(r, t, in->as.op_expr.lhs, op, n) && put_operands(r, t, in->as.op_expr.rhs, op, n);
    }
    if (in != e && !is_logic(in)) {
        return mac_refuse(r->m, e->loc, "a condition in parentheses: the rule would leave it out");
    }
    if ((*n)++ > 0) mac_put(t, ", ");
    return put_rule(r, t, in);
}

/* A condition about one input, or `&&` or `||` over them, as a hole or a list of rules. */
static bool put_rule(const Rule *r, Text *t, AstExpr *e) {
    Mac *m = r->m;
    if (is_logic(e)) {
        uint32_t n = 0;
        mac_put(t, "Tips.Rule(.%s, [", sv_eq_cstr(e->as.op_expr.op, "&&") ? "conjunction" : "disjunction");
        if (!put_operands(r, t, e, e->as.op_expr.op, &n)) return false;
        mac_put(t, "])");
        return true;
    }
    AstExpr *own = ds_clone_expr(m->c, e);
    const int index = subject(r, e);
    const Uses u = uses_in(m, r->closure, &own, true);
    if (index < 0 || (uint32_t)index >= r->count) {
        return mac_refuse(m, e->loc, "a condition of a rule that does not start with one of its inputs");
    }
    if (u.several || u.unclear || u.index != index) {
        return mac_refuse(m, e->loc, "a condition of a rule that is about more than one of its inputs");
    }
    AstStmt **body = ARENA_ALLOC(m->c->arena, AstStmt *);
    body[0] = ds_expr_stmt(m->c, own);
    AstExpr *closure = ds_closure(m->c, body, 1, e->loc);
    if (r->closure->as.closure.param_count > 0) {
        closure->as.closure.params = ARENA_ALLOC(m->c->arena, AstClosureParam);
        closure->as.closure.params[0] = (AstClosureParam){ .first_name = r->closure->as.closure.params[index].first_name };
        closure->as.closure.param_count = 1;
    }
    AstExpr *rule = simple_rule(r, (uint32_t)index, closure);
    if (rule) mac_put(t, "%e", rule);
    return rule != NULL;
}

bool mac_expand_tip_rule(Mac *m, AstExpr **slot) {
    AstExpr *e = *slot;
    Rule r = { .m = m, .loc = e->loc, .inputs = e->as.pound.args, .count = e->as.pound.arg_count };
    if (r.count == 0 || e->as.pound.trailer_count != 1 || e->as.pound.trailers[0].label.len > 0) {
        return mac_refuse(m, e->loc, "'#Rule' needs an input and a trailing closure");
    }
    for (uint32_t i = 0; i < r.count; i++) {
        const AstExpr *input = r.inputs[i].value;
        const bool named = input->kind == EXPR_IDENT || (input->kind == EXPR_MEMBER && input->as.member.base);
        if (r.inputs[i].label.len > 0 || !named) {
            return mac_refuse(m, e->loc, "an input of '#Rule' that is not the name of a parameter or an event");
        }
    }
    if (!mac_lex_file(m, e->loc)) return false;
    const uint32_t at = mac_token_at(m, e->loc.offset);
    if (m->tokens[at].start != e->loc.offset || m->tokens[at].kind != TOK_HASH_IDENT) {
        return mac_refuse(m, e->loc, "this rule is not in the text of the file");
    }
    uint32_t open = at + 1;
    while (m->tokens[open].kind != TOK_LPAREN && m->tokens[open].kind != TOK_EOF && !is_word(m, open, "<")) open++;
    const uint32_t close = m->tokens[open].kind == TOK_LPAREN ? mac_closing(m, open) : 0;
    const uint32_t end = close ? mac_closing(m, close + 1) : 0;
    if (!end || m->tokens[close + 1].kind != TOK_LBRACE) return mac_refuse(m, e->loc, "this form of '#Rule'");
    if (has_pound(m, open, end)) return mac_refuse(m, e->loc, "'#' inside of a '#Rule'");

    AstExpr *closure = ds_clone_expr(m->c, e->as.pound.trailers[0].closure), *out;
    r.closure = closure;
    if (closure->as.closure.capture_count > 0 || closure->as.closure.attrs.count > 0 || closure->as.closure.is_async ||
        closure->as.closure.is_throws) {
        return mac_refuse(m, e->loc, "a rule's closure with captures, attributes or effects");
    }
    bool returned = false;
    AstExpr *value = only_value(closure, &returned);
    if (value) value = inside(value);
    if (r.count == 1 && !(is_event(r.inputs[0].value) && value && is_logic(value))) {
        out = simple_rule(&r, 0, closure);
        if (!out) return false;
    } else {
        const uint32_t params = closure->as.closure.param_count;
        if (!value || returned || !is_logic(value) || (params > 0 && params != r.count)) {
            return mac_refuse(m, e->loc, "a rule of several inputs has to combine its conditions with '&&' or '||'");
        }
        Text t = { .c = m->c };
        mac_put(&t, "let x = ");
        if (!put_rule(&r, &t, value)) return false;
        mac_put(&t, "\n");
        if (!mac_expression(m, &t, e->loc, &out)) return false;
    }
    *slot = out;
    m->c->rewrites++;
    return true;
}
