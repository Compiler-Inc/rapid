/* String interpolation becomes the statements that the reference compiler runs for it:
 *
 *     "a\(x)b\(y, radix: 2)"
 *
 *     { () -> String in
 *         var $s = DefaultStringInterpolation(literalCapacity: 2, interpolationCount: 2)
 *         $s.appendLiteral("a")
 *         $s.appendInterpolation(x)
 *         $s.appendLiteral("b")
 *         $s.appendInterpolation(y, radix: 2)
 *         $s.appendLiteral("")
 *         return String(stringInterpolation: $s)
 *     }()
 *
 * literalCapacity counts the UTF-8 bytes of the text without its escapes; empty pieces of text are appended too.
 *
 * Which StringInterpolation type is used follows from the type of the whole string, and any type may be expressible by
 * an interpolation. So a string is rewritten only if its type is certain:
 * - facts->expr_type knows it. A type T other than String is asked for `T.StringInterpolation`.
 * - The place says it: the value of a variable or parameter written with the type String (or String?, Any), a value
 *   returned from a function or getter of such a type, `"..." as String`, `_ = "..."`, the base in `"...".count`.
 * Every other interpolation stays in the tree as it is, and is still correct Swift: the type checker gives it a type and
 * may run the pass again with that. ds_interpolation says nothing about those; ds_interpolation_checked(.., true)
 * refuses them, for a caller that has no later stage that could deal with them.
 *
 * The closure is a function of its own, which is why some strings stay although their type is known:
 * - `try` or `await` around the whole string may cover calls in it that are not marked. Those need facts->effects.
 * - A `try` in the string would change the error type of a typed `throws` or of a `do` with `catch`.
 * - In an initializer, a closure may not use a `self` that has no value for some property yet.
 * - A closure cannot capture an `async let` variable.
 * - The arguments of a macro are source text for the macro.
 * `$0` in a string is the argument of the closure outside of it, so it is passed in.
 *
 * ds_interpolate is for a type checker, which knows the type and needs no source that compiles. Its result is the same
 * statements in a `do` used as a value, so none of these limits exist there. */

#include "desugar.h"
#include "text_literal.h"
#include <stdio.h>
#include <stdlib.h>

static const char k_pass[] = "interpolation";

static AstExpr *literal(DsCtx *c, StrView bytes, SrcLoc loc) {
    AstExpr *e = ds_expr(c, EXPR_STRING, loc);
    e->as.lit = text_quoted(c->arena, bytes);
    return e;
}

bool ds_string_value(DsCtx *c, StrView literal_text, StrView *value) {
    TextValue v;
    const bool ok = text_value(c->arena, literal_text, &v);
    *value = v.bytes;
    return ok;
}

/* ---- The pass ---- */

/* A string whose place says what type it has. */
typedef struct Known {
    const AstExpr *string;
    AstType *type;
    struct Known *next;
} Known;

/* What `try`, `await` and `catch` are around the current place, in the innermost function or closure. */
typedef struct Frame {
    uint32_t tries, awaits, catches;
    struct Frame *outer;
} Frame;

typedef struct Pass {
    DsCtx *c;
    bool ok, refuse_unknown;
    bool own_names;                 /* the file declares a type that this pass or a literal means by name */
    Known *known;
    Frame *frame;
    DsVec async_lets;
} Pass;

static bool leave_alone(Pass *p, const AstExpr *e, const char *why) {
    if (p->refuse_unknown) p->ok = ds_refuse(p->c, k_pass, e->loc, why);
    return false;
}

static bool is_name(const AstType *t, const char *name) {
    if (t->kind != TYPE_NAMED || t->as.named.generic_arg_count > 0 || !sv_eq_cstr(t->as.named.name.name, name)) return false;
    const AstType *base = t->as.named.base;
    return !base || (base->kind == TYPE_NAMED && !base->as.named.base && sv_eq_cstr(base->as.named.name.name, "Swift"));
}

/* Is a string literal in a place of this type a String? */
static bool means_string(const AstType *t) {
    while (t && (t->kind == TYPE_OPTIONAL || t->kind == TYPE_IUO)) t = t->as.unary.inner;
    return t && (t->kind == TYPE_ANY || is_name(t, "String") || is_name(t, "Any"));
}

static AstType *string_type(Pass *p, SrcLoc loc) { return ds_named_type(p->c, sv_from_cstr("String"), NULL, 0, loc); }

/* `e` is where a value of type String is expected. */
static void expect_string(Pass *p, const AstExpr *e) {
    while (e) {
        if (e->kind == EXPR_TUPLE && e->as.tuple.elem_count == 1 && e->as.tuple.elems[0].label.len == 0) {
            e = e->as.tuple.elems[0].value;
        } else if (e->kind == EXPR_TRY && e->as.try_expr.qualifier.len == 0) {
            e = e->as.try_expr.expr;
        } else if (e->kind == EXPR_AWAIT) {
            e = e->as.unary.inner;
        } else if (e->kind == EXPR_TERNARY) {
            expect_string(p, e->as.ternary.then_expr);
            e = e->as.ternary.else_expr;
        } else {
            break;
        }
    }
    if (!e || e->kind != EXPR_STRING_INTERP || p->own_names) return;
    Known *k = ARENA_ALLOC(p->c->arena, Known);
    *k = (Known){ e, string_type(p, e->loc), p->known };
    p->known = k;
}

static void expect(Pass *p, const AstExpr *e, const AstType *type) {
    if (e && means_string(type)) expect_string(p, e);
}

static AstType *take_known(Pass *p, const AstExpr *e) {
    for (Known **link = &p->known; *link; link = &(*link)->next) {
        if ((*link)->string != e) continue;
        AstType *t = (*link)->type;
        *link = (*link)->next;
        return t;
    }
    return NULL;
}

/* ---- Places that say the type ---- */

static bool attrs_are_plain(const Pass *p, const AstAttrList *attrs) {
    const DsFacts *f = p->c->facts;
    for (uint32_t i = 0; i < attrs->count; i++) {
        if (!f->plain_attr || !f->plain_attr(f->ctx, &attrs->items[i])) return false;
    }
    return true;
}

/* Is the only expression in the body of `d` its result, and not input for a builder? */
static bool returns_implicitly(const Pass *p, const AstDecl *d, const DsScope *scope) {
    const DsFacts *f = p->c->facts;
    if (!attrs_are_plain(p, &d->attrs)) return false;
    bool is_member = scope && scope->decl && !scope->accessor && scope->decl->kind >= DECL_STRUCT &&
                     scope->decl->kind <= DECL_EXTENSION;
    if (!is_member || !f->member_builder) return true;
    bool known = false;
    return !f->member_builder(f->ctx, scope->decl, d, &known) && known;
}

static const AstExpr *only_expr(AstStmt *const *body, uint32_t count) {
    return count == 1 && body[0]->kind == STMT_EXPR ? body[0]->as.expr : NULL;
}

static bool is_getter(const AstAccessor *a) { return sv_eq_cstr(a->kind, "get"); }

static void expect_getters(Pass *p, const AstAccessor *accessors, uint32_t count, const AstType *type) {
    for (uint32_t i = 0; i < count; i++) {
        if (is_getter(&accessors[i])) expect(p, only_expr(accessors[i].body, accessors[i].body_count), type);
    }
}

static void expect_params(Pass *p, const AstParam *params, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        if (!params[i].is_variadic) expect(p, params[i].default_val, params[i].type);
    }
}

static const AstType *result_type(const DsScope *scope) {
    if (!scope) return NULL;
    if (scope->closure) return scope->closure->as.closure.ret_type;
    const AstDecl *d = scope->decl;
    if (scope->accessor && !is_getter(scope->accessor)) return NULL;
    if (d->kind == DECL_FUNC || d->kind == DECL_SUBSCRIPT) return d->as.func_decl.ret_type;
    if (d->kind != DECL_VAR || !scope->accessor) return NULL;
    for (uint32_t i = 0; i < d->as.var_decl.binding_count; i++) {
        const AstPatternBinding *b = &d->as.var_decl.bindings[i];
        for (uint32_t k = 0; k < b->accessor_count; k++) {
            if (&b->accessors[k] == scope->accessor) return b->type;
        }
    }
    return NULL;
}

static void expect_closure(Pass *p, const AstExpr *e) {
    const DsFacts *f = p->c->facts;
    bool known = false;
    if (!f->closure_builder || f->closure_builder(f->ctx, e, &known) || !known) return;
    expect(p, only_expr(e->as.closure.body, e->as.closure.body_count), e->as.closure.ret_type);
}

/* ---- What a string contains ---- */

typedef struct Marks {
    bool has_try, has_await;
} Marks;

static DsWalk find_marks(void *ctx, AstExpr **slot, const DsScope *scope) {
    (void)scope;
    Marks *m = (Marks *)ctx;
    if ((*slot)->kind == EXPR_CLOSURE) return DS_SKIP;
    if ((*slot)->kind == EXPR_AWAIT) m->has_await = true;
    if ((*slot)->kind == EXPR_TRY && (*slot)->as.try_expr.qualifier.len == 0) m->has_try = true;
    return DS_GO;
}

static DsWalk stop_at_effect(void *ctx, AstExpr **slot, const DsScope *scope) {
    (void)ctx;
    (void)scope;
    switch ((*slot)->kind) {
        case EXPR_INT: case EXPR_FLOAT: case EXPR_STRING: case EXPR_STRING_INTERP: case EXPR_BOOL: case EXPR_NIL:
        case EXPR_SELF: case EXPR_TUPLE: case EXPR_ARRAY: case EXPR_DICT: case EXPR_TERNARY:
            return DS_GO;
        case EXPR_CLOSURE: return DS_SKIP;
        case EXPR_IDENT: return (*slot)->as.ident.name.len > 0 && (*slot)->as.ident.name.ptr[0] == '$' ? DS_GO : DS_STOP;
        default: return DS_STOP; /* a getter or a call may throw or suspend */
    }
}

/* Finds what the closure may do. False if the string has to stay. */
static bool find_effects(Pass *p, AstExpr *e, const DsScope *scope, Marks *marks) {
    DsVisitor v = { .ctx = marks, .expr = find_marks };
    ds_walk_expr(&v, &e, NULL);
    const DsFacts *f = p->c->facts;
    for (uint32_t i = 0; i < e->as.interp.part_count; i++) {
        AstExpr **part = &e->as.interp.parts[i];
        int effects = f->effects ? f->effects(f->ctx, *part) : -1;
        if (effects >= 0) {
            marks->has_try |= (effects & DS_EFFECT_THROWS) != 0;
            marks->has_await |= (effects & DS_EFFECT_ASYNC) != 0;
            continue;
        }
        if (p->frame->tries == 0 && p->frame->awaits == 0) continue; /* everything that needs a mark has one */
        if (!ds_walk_expr(&(DsVisitor){ .expr = stop_at_effect }, part, NULL)) {
            return leave_alone(p, e, "needs to know which calls in the string `try` or `await` in front of it is for");
        }
    }
    bool typed = p->frame->catches > 0;
    if (scope && scope->closure) typed |= scope->closure->as.closure.throws_type != NULL;
    else if (scope && scope->accessor) typed |= scope->accessor->throws_type != NULL;
    else if (scope && scope->decl->kind >= DECL_FUNC && scope->decl->kind <= DECL_INIT) {
        typed |= scope->decl->as.func_decl.throws_type != NULL;
    }
    if (marks->has_try && typed) return leave_alone(p, e, "a `try` in the string whose error type matters");
    return true;
}

typedef struct InitNames {
    const AstDecl *init;
    bool other;
} InitNames;

static void note_init_name(void *ctx, const DsUse *use) {
    InitNames *n = (InitNames *)ctx;
    bool is_param = false;
    const AstDecl *d = n->init;
    for (uint32_t i = 0; d && use->kind == DS_USE_NAME && i < d->as.func_decl.param_count; i++) {
        is_param |= sv_eq(d->as.func_decl.params[i].name.name, use->name);
    }
    n->other |= !is_param;
}

/* In an initializer, any name but a parameter could be a property. */
static bool uses_unfinished_self(Pass *p, AstExpr *e, const DsScope *scope) {
    if (!scope || scope->closure) return false;
    bool in_init = scope->decl->kind == DECL_INIT || (scope->accessor && sv_eq_cstr(scope->accessor->kind, "init"));
    if (!in_init) return false;
    InitNames names = { .init = scope->decl->kind == DECL_INIT ? scope->decl : NULL };
    ds_free_names_expr(p->c, &e, note_init_name, &names);
    return names.other;
}

/* ---- Rewriting ---- */

typedef struct Outer {              /* `$0` and so on */
    Pass *p;
    DsVec names, params;            /* StrView: in the source, and in the new closure */
} Outer;

static void pass_argument(void *ctx, const DsUse *use) {
    Outer *o = (Outer *)ctx;
    DsCtx *c = o->p->c;
    if (use->kind != DS_USE_NAME || !use->slot || use->name.len < 2 || use->name.ptr[0] != '$' ||
        use->name.ptr[1] < '0' || use->name.ptr[1] > '9') return;
    uint32_t i = 0;
    while (i < o->names.count && !sv_eq(*(StrView *)o->names.items[i], use->name)) i++;
    if (i == o->names.count) {
        StrView *pair = ARENA_ALLOC_N(c->arena, StrView, 2);
        pair[0] = use->name;
        pair[1] = ds_fresh(c, "arg");
        ds_push(c, &o->names, &pair[0]);
        ds_push(c, &o->params, &pair[1]);
    }
    *use->slot = ds_ident(c, *(StrView *)o->params.items[i], use->loc);
}

static AstStmt *append(DsCtx *c, StrView name, const char *method, AstCallArg *args, uint32_t count, SrcLoc loc) {
    AstExpr *call = ds_call(c, ds_member(c, ds_ident(c, name, loc), method, loc), NULL, NULL, 0, loc);
    call->as.call.args = args;
    call->as.call.arg_count = count;
    return ds_expr_stmt(c, call);
}

static AstCallArg *one_arg(DsCtx *c, AstExpr *e) {
    AstCallArg *arg = ARENA_ALLOC(c->arena, AstCallArg);
    *arg = (AstCallArg){ .value = e, .loc = e->loc };
    return arg;
}

/* `\(x, k: 1)`: the parser makes one part of it, a call at the place of its first argument. */
static bool is_argument_list(const AstExpr *e) {
    if (e->kind != EXPR_CALL || e->as.call.arg_count == 0 || e->as.call.trailer_count > 0) return false;
    const AstExpr *callee = e->as.call.callee;
    return callee->kind == EXPR_IDENT && sv_eq_cstr(callee->as.ident.name, "appendInterpolation") &&
           callee->loc.offset == e->as.call.args[0].loc.offset;
}

static AstStmt *append_part(DsCtx *c, StrView name, AstExpr *part, const AstExpr *next) {
    static const char k_method[] = "appendInterpolation";
    if (is_argument_list(part)) return append(c, name, k_method, part->as.call.args, part->as.call.arg_count, part->loc);
    /* `\()` stands at the piece of text after it, `\(())` does not */
    bool empty = part->kind == EXPR_TUPLE && part->as.tuple.elem_count == 0 && part->loc.offset == next->loc.offset;
    return append(c, name, k_method, empty ? NULL : one_arg(c, part), empty ? 0 : 1, part->loc);
}

/* An effect is marked where it is, or here. */
static AstExpr *marked(DsCtx *c, AstExpr *e, const Marks *m) {
    if (m->has_await) {
        AstExpr *a = ds_expr(c, EXPR_AWAIT, e->loc);
        a->as.unary.inner = e;
        e = a;
    }
    if (m->has_try) {
        AstExpr *t = ds_expr(c, EXPR_TRY, e->loc);
        t->as.try_expr.expr = e;
        e = t;
    }
    return e;
}

static AstStmt *mark_part(Pass *p, AstStmt *s, const AstExpr *part) {
    const DsFacts *f = p->c->facts;
    int effects = f->effects ? f->effects(f->ctx, part) : 0;
    if (effects <= 0) return s;
    Marks there = {0}, needed = {0};
    AstExpr *call = s->as.expr;
    ds_walk_expr(&(DsVisitor){ .ctx = &there, .expr = find_marks }, &call, NULL);
    needed.has_try = (effects & DS_EFFECT_THROWS) != 0;
    needed.has_await = (effects & DS_EFFECT_ASYNC) != 0;
    if (needed.has_try != there.has_try || needed.has_await != there.has_await) s->as.expr = marked(p->c, call, &needed);
    return s;
}

static AstExpr *interpolation_type(DsCtx *c, const AstType *type, SrcLoc loc) {
    if (is_name(type, "String")) return ds_ident(c, sv_from_cstr("DefaultStringInterpolation"), loc);
    return ds_member(c, ds_type_expr(c, ds_clone_type(c, type), loc), "StringInterpolation", loc);
}

static bool decode_pieces(Pass *p, const AstExpr *e, StrView *pieces, uint64_t *total) {
    uint32_t n = e->as.interp.part_count;
    AstExpr *const *parts = e->as.interp.parts;
    TextQuotes q;
    if (n < 3 || n % 2 == 0 || !text_quotes(parts[0]->as.lit, parts[n - 1]->as.lit, &q)) return false;
    for (uint32_t i = 0; i < n; i += 2) {
        if (parts[i]->kind != EXPR_STRING) return false;
        if (!text_piece_bytes(p->c->arena, parts[i]->as.lit, &q, i == 0, i == n - 1, &pieces[i / 2])) return false;
        *total += pieces[i / 2].len;
    }
    return true;
}

static AstExpr *call_closure(DsCtx *c, AstExpr *closure, const Outer *outer, const Marks *marks) {
    uint32_t n = outer->names.count;
    SrcLoc loc = closure->loc;
    AstExpr **args = ARENA_ALLOC_N(c->arena, AstExpr *, n + 1);
    closure->as.closure.params = ARENA_ALLOC_N(c->arena, AstClosureParam, n + 1);
    closure->as.closure.param_count = n;
    for (uint32_t i = 0; i < n; i++) {
        closure->as.closure.params[i].first_name = ds_id(*(StrView *)outer->params.items[i], loc);
        args[i] = ds_ident(c, *(StrView *)outer->names.items[i], loc);
    }
    closure->as.closure.is_async = marks->has_await;
    closure->as.closure.is_throws = marks->has_try;
    AstExpr *call = ds_call(c, closure, NULL, args, n, loc);
    if (!marks->has_await && !marks->has_try) return call;
    AstExpr *parens = ds_expr(c, EXPR_TUPLE, loc); /* an operator may stand to the left */
    parens->as.tuple.elems = one_arg(c, marked(c, call, marks));
    parens->as.tuple.elem_count = 1;
    return parens;
}

/* What is called first, to collect the pieces, and last, to make the string of them. */
typedef struct Makers { AstExpr *start, *result; } Makers;

static Makers named_makers(DsCtx *c, const AstType *type, SrcLoc loc) {
    AstExpr *start = interpolation_type(c, type, loc);
    return (Makers){start, ds_type_expr(c, ds_clone_type(c, type), loc)};
}

/* The statements that collect the pieces of `e` go to `body`; the result is what makes the string of them. With `outer`
 * they go into a closure, which has marks and arguments of its own. */
static AstExpr *put_pieces(Pass *p, const AstExpr *e, const Makers *makers, const StrView *pieces, uint64_t capacity,
                           Outer *outer, DsVec *body) {
    DsCtx *c = p->c;
    uint32_t n = e->as.interp.part_count;
    StrView name = ds_fresh(c, "string");
    static const char *const k_labels[] = { "literalCapacity", "interpolationCount" };
    AstExpr *sizes[] = { ds_int(c, capacity, e->loc), ds_int(c, n / 2, e->loc) };
    AstExpr *start = ds_call(c, makers->start, k_labels, sizes, 2, e->loc);
    ds_push(c, body, ds_decl_stmt(c, ds_var(c, true, name, NULL, start, e->loc)));
    for (uint32_t i = 0; i < n; i++) {
        AstExpr *part = e->as.interp.parts[i];
        if (i % 2 == 0) {
            AstExpr *text = literal(c, pieces[i / 2], part->loc);
            ds_push(c, body, append(c, name, "appendLiteral", one_arg(c, text), 1, part->loc));
            continue;
        }
        AstStmt *s = append_part(c, name, part, e->as.interp.parts[i + 1]);
        if (outer) {
            s = mark_part(p, s, part);
            ds_free_names_expr(c, &s->as.expr, pass_argument, outer);
        }
        ds_push(c, body, s);
    }
    return ds_call1(c, makers->result, "stringInterpolation", ds_ident(c, name, e->loc), e->loc);
}

static bool rewrite(Pass *p, AstExpr **slot, const DsScope *scope) {
    DsCtx *c = p->c;
    AstExpr *e = *slot;
    AstType *type = c->facts->expr_type ? c->facts->expr_type(c->facts->ctx, e) : NULL;
    AstType *placed = take_known(p, e);
    if (!type) type = placed;
    if (type && type->kind != TYPE_NAMED) return leave_alone(p, e, "a type that is not simply named");
    if (!type) return leave_alone(p, e, "needs type: any type can be made from an interpolation");
    Marks marks = {0};
    if (!find_effects(p, e, scope, &marks)) return false;
    AstStmt *whole = ds_expr_stmt(c, e);
    if (ds_uses_name_of(c, &p->async_lets, &whole, 1)) {
        return leave_alone(p, e, "a closure cannot capture an `async let` variable");
    }
    if (uses_unfinished_self(p, e, scope)) return leave_alone(p, e, "a closure in an initializer may not use `self` yet");

    uint32_t n = e->as.interp.part_count;
    StrView *pieces = ARENA_ALLOC_N(c->arena, StrView, n / 2 + 1);
    uint64_t capacity = 0;
    if (!decode_pieces(p, e, pieces, &capacity)) {
        p->ok = ds_refuse(c, k_pass, e->loc, "the pieces of the string are not as expected");
        return false;
    }
    DsVec body = {0};
    Outer outer = { .p = p };
    Makers makers = named_makers(c, type, e->loc);
    ds_push(c, &body, ds_return(c, put_pieces(p, e, &makers, pieces, capacity, &outer, &body), e->loc));
    AstExpr *closure = ds_closure(c, (AstStmt **)body.items, body.count, e->loc);
    closure->as.closure.ret_type = ds_clone_type(c, type);
    *slot = call_closure(c, closure, &outer, &marks);
    c->rewrites++;
    return true;
}

/* ---- The walk ---- */

static void push_frame(Pass *p) {
    Frame *f = ARENA_ALLOC(p->c->arena, Frame);
    f->outer = p->frame;
    p->frame = f;
}

static bool has_frame(const AstDecl *d) { return d->kind >= DECL_STRUCT && d->kind <= DECL_SUBSCRIPT && d->kind != DECL_ENUM_CASE; }

static DsWalk enter_decl(void *ctx, AstDecl **slot, const DsScope *scope) {
    Pass *p = (Pass *)ctx;
    AstDecl *d = *slot;
    if (d->kind == DECL_MACRO) return DS_SKIP;
    if (has_frame(d)) push_frame(p);
    if (d->kind >= DECL_FUNC && d->kind <= DECL_SUBSCRIPT) {
        expect_params(p, d->as.func_decl.params, d->as.func_decl.param_count);
        if (d->kind == DECL_INIT || d->kind == DECL_DEINIT || !returns_implicitly(p, d, scope)) return DS_GO;
        expect(p, only_expr(d->as.func_decl.body, d->as.func_decl.body_count), d->as.func_decl.ret_type);
        expect_getters(p, d->as.func_decl.accessors, d->as.func_decl.accessor_count, d->as.func_decl.ret_type);
    } else if (d->kind == DECL_VAR || d->kind == DECL_LET) {
        bool implicit = returns_implicitly(p, d, scope);
        for (uint32_t i = 0; i < d->as.var_decl.binding_count; i++) {
            const AstPatternBinding *b = &d->as.var_decl.bindings[i];
            if (attrs_are_plain(p, &d->attrs)) expect(p, b->init, b->type);
            if (implicit) expect_getters(p, b->accessors, b->accessor_count, b->type);
        }
    }
    return DS_GO;
}

static void leave_decl(void *ctx, AstDecl **slot, const DsScope *scope) {
    (void)scope;
    Pass *p = (Pass *)ctx;
    if (has_frame(*slot)) p->frame = p->frame->outer;
}

static DsWalk enter_stmt(void *ctx, AstStmt **slot, const DsScope *scope) {
    Pass *p = (Pass *)ctx;
    if ((*slot)->kind == STMT_RETURN) expect(p, (*slot)->as.expr, result_type(scope));
    if ((*slot)->kind == STMT_DO && ((*slot)->as.do_stmt.catch_count > 0 || (*slot)->as.do_stmt.throws_type)) {
        p->frame->catches++;
    }
    return DS_GO;
}

static void leave_stmt(void *ctx, AstStmt **slot, const DsScope *scope) {
    (void)scope;
    Pass *p = (Pass *)ctx;
    if ((*slot)->kind == STMT_DO && ((*slot)->as.do_stmt.catch_count > 0 || (*slot)->as.do_stmt.throws_type)) {
        p->frame->catches--;
    }
}

static DsWalk enter_expr(void *ctx, AstExpr **slot, const DsScope *scope) {
    (void)scope;
    Pass *p = (Pass *)ctx;
    AstExpr *e = *slot;
    switch (e->kind) {
        case EXPR_POUND_EXPR: return DS_SKIP;
        case EXPR_TRY: p->frame->tries++; break;
        case EXPR_AWAIT: p->frame->awaits++; break;
        case EXPR_CLOSURE:
            push_frame(p);
            expect_closure(p, e);
            break;
        case EXPR_CAST:
            if (sv_eq_cstr(e->as.cast.op, "as")) expect(p, e->as.cast.expr, e->as.cast.type);
            break;
        case EXPR_ASSIGN:
            if (e->as.op_expr.lhs && e->as.op_expr.lhs->kind == EXPR_WILDCARD && sv_eq_cstr(e->as.op_expr.op, "=")) {
                expect_string(p, e->as.op_expr.rhs);
            }
            break;
        case EXPR_MEMBER:
            if (e->as.member.base && e->as.member.base->kind == EXPR_STRING_INTERP) expect_string(p, e->as.member.base);
            break;
        default: break;
    }
    return DS_GO;
}

static void leave_expr(void *ctx, AstExpr **slot, const DsScope *scope) {
    Pass *p = (Pass *)ctx;
    switch ((*slot)->kind) {
        case EXPR_TRY: p->frame->tries--; break;
        case EXPR_AWAIT: p->frame->awaits--; break;
        case EXPR_CLOSURE: p->frame = p->frame->outer; break;
        case EXPR_STRING_INTERP: rewrite(p, slot, scope); break;
        default: break;
    }
}

static DsWalk find_own_names(void *ctx, AstDecl **slot, const DsScope *scope) {
    static const char *const k_names[] = { "String", "Swift", "StringLiteralType", "DefaultStringInterpolation" };
    (void)scope;
    const AstDecl *d = *slot;
    StrView name = d->kind >= DECL_STRUCT && d->kind <= DECL_PROTOCOL ? d->as.type_decl.name.name
                   : d->kind == DECL_TYPEALIAS || d->kind == DECL_ASSOCIATEDTYPE ? d->as.alias_decl.name.name : sv_empty();
    for (size_t i = 0; i < sizeof(k_names) / sizeof(k_names[0]); i++) {
        if (sv_eq_cstr(name, k_names[i])) ((Pass *)ctx)->own_names = true;
    }
    return DS_GO;
}

bool ds_interpolation_checked(DsCtx *c, SourceFile *sf, bool refuse_unknown) {
    Pass p = { .c = c, .ok = true, .refuse_unknown = refuse_unknown };
    ds_walk_file(&(DsVisitor){ .ctx = &p, .decl = find_own_names }, sf);
    ds_async_let_names(c, sf, &p.async_lets);
    push_frame(&p);
    DsVisitor v = { .ctx = &p, .decl = enter_decl, .stmt = enter_stmt, .expr = enter_expr, .leave_decl = leave_decl,
                    .leave_stmt = leave_stmt, .leave_expr = leave_expr };
    ds_walk_file(&v, sf);
    return p.ok;
}

bool ds_interpolation(DsCtx *c, SourceFile *sf) { return ds_interpolation_checked(c, sf, false); }

/* ---- One string whose type is known ---- */

AstExpr *ds_interpolate(DsCtx *c, const AstExpr *e, const AstType *type) {
    if (!type || type->kind != TYPE_NAMED) {
        ds_refuse(c, k_pass, e->loc, "a type that is not simply named");
        return NULL;
    }
    Makers makers = named_makers(c, type, e->loc);
    return ds_interpolate_with(c, ds_clone_expr(c, e), makers.start, makers.result);
}

AstExpr *ds_interpolate_with(DsCtx *c, const AstExpr *e, AstExpr *start, AstExpr *result) {
    Pass p = { .c = c, .ok = true };
    Makers makers = { start, result };
    StrView *pieces = ARENA_ALLOC_N(c->arena, StrView, e->as.interp.part_count / 2 + 1);
    uint64_t capacity = 0;
    if (!decode_pieces(&p, e, pieces, &capacity)) {
        ds_refuse(c, k_pass, e->loc, "the pieces of the string are not as expected");
        return NULL;
    }
    DsVec body = {0};
    ds_push(c, &body, ds_expr_stmt(c, put_pieces(&p, e, &makers, pieces, capacity, NULL, &body)));
    AstStmt *block = ds_stmt(c, STMT_DO, e->loc);
    block->as.do_stmt.body = (AstStmt **)body.items;
    block->as.do_stmt.body_count = body.count;
    AstExpr *value = ds_expr(c, EXPR_DO, e->loc);
    value->as.stmt_expr.stmt = block;
    c->rewrites++;
    return value;
}
