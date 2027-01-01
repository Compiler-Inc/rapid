/* Observers and lazy properties become a stored variable and a computed one. The result is what the reference compiler
 * makes of them inside:
 *
 *     var x: T = e { willSet { A } didSet { B } }        lazy var y: T = e
 *
 *     private var $__observed_storage_$_x: T = e         private var $__lazy_storage_$_y: T? = nil
 *     var x: T {                                         var y: T {
 *         get { return self.$storage }                       mutating get {
 *         set($new) {                                            if let $a = self.$storage { return $a }
 *             let $old: T = self.$storage                        let $b: T = e
 *             do { let newValue: T = $new; do { A } }            self.$storage = .some($b)
 *             self.$storage = $new                               return $b
 *             do { let oldValue: T = $old; do { B } }        }
 *         }                                                  set($new) { self.$storage = .some($new) }
 *     }                                                  }
 *
 * - `$old` is read, before anything else happens, only if didSet names its parameter or uses `oldValue`. Without that
 *   and without willSet there is also `_modify { yield &self.$storage; do { B } }`: a change in place.
 * - `return` in an observer leaves only the observer: `break $label` out of a labelled `do`.
 * - Inside its own observers, and in every init and deinit of its type (extensions included), the property is its
 *   storage. That holds for `x` and `self.x` directly in that body, not in closures or local functions there, nor for
 *   `Self.x` or another instance; for `defer` it holds in language mode 6 and not in 5.
 * - An observed property that overrides one has no storage: `super.x` takes its place, and no use of it is direct. The
 *   same goes for uses of a lazy property.
 * - A struct whose memberwise initializer is the implicit one gets an init accessor, so that the parameter stays `x`.
 *
 * What the tree cannot say, and DS_OBSERVED_STORAGE in desugar.h therefore does: reflection must call the storage `x`,
 * and the implicit memberwise initializer has a parameter `y: T? = nil` for a lazy property. An initializer in another
 * file (an extension of a struct) has to be told that `x` is observed, because it sets the storage too.
 *
 * Getters written without `get` become accessors here as well. Coroutine, address and init accessors stay. */

#include "desugar.h"
#include <stdlib.h>

static const char k_pass[] = "observers and lazy";

/* ---- Names that a body uses but does not declare ---- */

typedef struct BoundName {
    StrView name;                   /* empty: a name that the tree does not have */
    bool maybe;
} BoundName;

typedef struct NameWalk {
    DsCtx *c;
    DsVisitor v;
    DsUseFn use;
    void *ctx;
    BoundName *bound;
    uint32_t count, cap;
    uint32_t where;
    bool maybe;                     /* in a `#if` */
    const AstExpr *callee;
} NameWalk;

static void bind_entry(NameWalk *w, StrView name, bool maybe) {
    if (w->count == w->cap) {
        uint32_t cap = w->cap ? w->cap * 2 : 32;
        BoundName *bigger = ARENA_ALLOC_N(w->c->arena, BoundName, cap);
        if (w->count > 0) memcpy(bigger, w->bound, sizeof(BoundName) * w->count);
        w->bound = bigger;
        w->cap = cap;
    }
    w->bound[w->count++] = (BoundName){ name, maybe };
}

static void bind_name(NameWalk *w, StrView name) {
    if (name.len > 0 && !sv_eq_cstr(name, "_")) bind_entry(w, name, w->maybe);
}

static void bind_unknown(NameWalk *w) { bind_entry(w, sv_empty(), true); }

/* 0: free, DS_UNSURE, or -1: declared inside. */
static int lookup_name(const NameWalk *w, StrView name) {
    int state = 0;
    for (uint32_t i = w->count; i-- > 0;) {
        const BoundName *b = &w->bound[i];
        if (b->name.len > 0 && !sv_eq(b->name, name)) continue;
        if (!b->maybe) return state ? state : -1;
        state = DS_UNSURE;
    }
    return state;
}

static void report_use(NameWalk *w, DsUse use) {
    int state = lookup_name(w, use.kind == DS_USE_NAME ? use.name : sv_from_cstr("self"));
    if (state < 0) return;
    use.where |= w->where | (uint32_t)state;
    if (lookup_name(w, sv_from_cstr("self")) != 0) use.where |= DS_OTHER_SELF;
    w->use(w->ctx, &use);
}

static bool whole_pattern(const AstPattern *p, bool binds) {
    if (!p) return true;
    switch (p->kind) {
        case PAT_ERROR: return false;
        case PAT_WILDCARD: case PAT_IDENT: case PAT_EXPR: return true;
        case PAT_VALUE_BINDING: return whole_pattern(p->as.binding.inner, true);
        case PAT_TUPLE:
            for (uint32_t i = 0; i < p->as.tuple.elem_count; i++) {
                if (!whole_pattern(p->as.tuple.elems[i].pat, binds)) return false;
            }
            return true;
        case PAT_ENUM_CASE: return whole_pattern(p->as.enum_case.sub_pat, binds);
        case PAT_OPTIONAL: return whole_pattern(p->as.optional.inner, binds);
        case PAT_IS: return p->as.is_pat.sub ? whole_pattern(p->as.is_pat.sub, binds) : !binds;
    }
    return false;
}

bool ds_pattern_is_whole(const AstPattern *p) { return whole_pattern(p, false); }

/* Under `let`, the names in what was parsed as an expression are new ones: `case let .a(x)`, `case let A.b(x?)`. */
static void bind_in_expr(NameWalk *w, AstExpr **slot) {
    AstExpr *e = *slot;
    if (!e || e->kind == EXPR_WILDCARD) return;
    if (e->kind == EXPR_IDENT) {
        bind_name(w, e->as.ident.name);
    } else if (e->kind == EXPR_OPTIONAL_CHAIN) {
        bind_in_expr(w, &e->as.unary.inner);
    } else if (e->kind == EXPR_CAST) {
        bind_in_expr(w, &e->as.cast.expr);
    } else if (e->kind == EXPR_TUPLE) {
        for (uint32_t i = 0; i < e->as.tuple.elem_count; i++) bind_in_expr(w, &e->as.tuple.elems[i].value);
    } else if (e->kind == EXPR_CALL && e->as.call.trailer_count == 0) {
        ds_walk_expr(&w->v, &e->as.call.callee, NULL);
        for (uint32_t i = 0; i < e->as.call.arg_count; i++) bind_in_expr(w, &e->as.call.args[i].value);
    } else {
        ds_walk_expr(&w->v, slot, NULL);
    }
}

static void bind_pattern(NameWalk *w, AstPattern *p, bool binds) {
    if (!p) return;
    switch (p->kind) {
        case PAT_ERROR: bind_unknown(w); return;
        case PAT_WILDCARD: return;
        case PAT_IDENT: bind_name(w, p->as.ident.name); return;
        case PAT_VALUE_BINDING: bind_pattern(w, p->as.binding.inner, true); return;
        case PAT_TUPLE:
            for (uint32_t i = 0; i < p->as.tuple.elem_count; i++) bind_pattern(w, p->as.tuple.elems[i].pat, binds);
            return;
        case PAT_ENUM_CASE: bind_pattern(w, p->as.enum_case.sub_pat, binds); return;
        case PAT_OPTIONAL: bind_pattern(w, p->as.optional.inner, binds); return;
        case PAT_IS:
            if (p->as.is_pat.sub) bind_pattern(w, p->as.is_pat.sub, binds);
            else if (binds) bind_unknown(w);
            return;
        case PAT_EXPR:
            if (binds) bind_in_expr(w, &p->as.expr_pat.expr);
            else ds_walk_expr(&w->v, &p->as.expr_pat.expr, NULL);
            return;
    }
}

/* Functions and types can be used in the whole block that declares them. */
static void bind_hoisted(NameWalk *w, AstStmt *const *body, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        const AstStmt *s = body[i];
        if (s->kind == STMT_IF_CONFIG) {
            bool maybe = w->maybe;
            w->maybe = true;
            for (uint32_t k = 0; k < s->as.if_config.clause_count; k++) {
                bind_hoisted(w, s->as.if_config.clauses[k].stmts, s->as.if_config.clauses[k].stmt_count);
            }
            w->maybe = maybe;
        }
        if (s->kind != STMT_DECL || !s->as.decl) continue;
        const AstDecl *d = s->as.decl;
        if (d->kind == DECL_FUNC) bind_name(w, d->as.func_decl.name.name);
        else if (d->kind >= DECL_STRUCT && d->kind <= DECL_PROTOCOL) bind_name(w, d->as.type_decl.name.name);
        else if (d->kind == DECL_TYPEALIAS) bind_name(w, d->as.alias_decl.name.name);
    }
}

static void walk_block(NameWalk *w, AstStmt **body, uint32_t count) {
    uint32_t mark = w->count;
    bind_hoisted(w, body, count);
    for (uint32_t i = 0; i < count; i++) ds_walk_stmt(&w->v, &body[i], NULL);
    w->count = mark;
}

/* `self` that is unwrapped, or captured as it is, stays the same object. */
static bool rebinds_self(const AstPattern *p, const AstExpr *from) {
    return p && p->kind == PAT_IDENT && sv_eq_cstr(p->as.ident.name, "self") && (!from || from->kind == EXPR_SELF);
}

static void walk_conds(NameWalk *w, AstCondition *conds, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        AstCondition *cond = &conds[i];
        bool shorthand = cond->kind == COND_BINDING && !cond->expr;
        if (shorthand && cond->pattern->kind == PAT_IDENT) {
            bool is_self = sv_eq_cstr(cond->pattern->as.ident.name, "self");
            report_use(w, (DsUse){ .kind = is_self ? DS_USE_SELF : DS_USE_NAME, .name = cond->pattern->as.ident.name,
                                   .loc = cond->pattern->loc, .shorthand = cond });
        }
        ds_walk_expr(&w->v, &cond->expr, NULL);
        if (!rebinds_self(cond->pattern, cond->expr)) bind_pattern(w, cond->pattern, cond->kind == COND_BINDING);
    }
}

static void walk_guard(NameWalk *w, AstStmt *s) {
    uint32_t mark = w->count;
    walk_conds(w, s->as.if_stmt.conds, s->as.if_stmt.cond_count);
    /* The names are for what follows; the `else` block does not see them. */
    uint32_t fresh = w->count - mark;
    BoundName *names = ARENA_ALLOC_N(w->c->arena, BoundName, fresh + 1);
    if (fresh > 0) memcpy(names, w->bound + mark, sizeof(BoundName) * fresh);
    w->count = mark;
    walk_block(w, s->as.if_stmt.else_body, s->as.if_stmt.else_count);
    for (uint32_t i = 0; i < fresh; i++) bind_entry(w, names[i].name, names[i].maybe);
}

static void walk_if(NameWalk *w, AstStmt *s) {
    uint32_t mark = w->count;
    walk_conds(w, s->as.if_stmt.conds, s->as.if_stmt.cond_count);
    walk_block(w, s->as.if_stmt.then_body, s->as.if_stmt.then_count);
    w->count = mark;
    ds_walk_stmt(&w->v, &s->as.if_stmt.else_if, NULL);
    walk_block(w, s->as.if_stmt.else_body, s->as.if_stmt.else_count);
}

static void walk_guarded(NameWalk *w, AstPattern **patterns, AstExpr **wheres, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        bind_pattern(w, patterns[i], false);
        ds_walk_expr(&w->v, &wheres[i], NULL);
    }
}

static void walk_cases(NameWalk *w, AstSwitchCase *cases, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        AstSwitchCase *sc = &cases[i];
        if (sc->directive) continue;
        if (sc->if_config) {
            for (uint32_t k = 0; k < sc->if_config_count; k++) {
                walk_cases(w, sc->if_config[k].cases, sc->if_config[k].case_count);
            }
            continue;
        }
        uint32_t mark = w->count;
        walk_guarded(w, sc->patterns, sc->where_clauses, sc->pattern_count);
        walk_block(w, sc->stmts, sc->stmt_count);
        w->count = mark;
    }
}

static void walk_do(NameWalk *w, AstStmt *s) {
    walk_block(w, s->as.do_stmt.body, s->as.do_stmt.body_count);
    for (uint32_t i = 0; i < s->as.do_stmt.catch_count; i++) {
        AstCatchClause *cc = &s->as.do_stmt.catches[i];
        uint32_t mark = w->count;
        bool implicit = cc->pattern_count == 0;
        for (uint32_t k = 0; k < cc->pattern_count; k++) implicit |= cc->patterns[k] == NULL;
        if (implicit) bind_name(w, sv_from_cstr("error"));
        walk_guarded(w, cc->patterns, cc->where_clauses, cc->pattern_count);
        walk_block(w, cc->body, cc->body_count);
        w->count = mark;
    }
}

static void walk_for(NameWalk *w, AstStmt *s) {
    ds_walk_expr(&w->v, &s->as.for_in.sequence, NULL);
    uint32_t mark = w->count;
    bind_pattern(w, s->as.for_in.pattern, false);
    ds_walk_expr(&w->v, &s->as.for_in.where_expr, NULL);
    walk_block(w, s->as.for_in.body, s->as.for_in.body_count);
    w->count = mark;
}

static DsWalk names_in_stmt(void *ctx, AstStmt **slot, const DsScope *scope) {
    (void)scope;
    NameWalk *w = (NameWalk *)ctx;
    AstStmt *s = *slot;
    uint32_t mark = w->count, where = w->where;
    switch (s->kind) {
        case STMT_IF: walk_if(w, s); return DS_SKIP;
        case STMT_GUARD: walk_guard(w, s); return DS_SKIP;
        case STMT_FOR_IN: walk_for(w, s); return DS_SKIP;
        case STMT_DO: walk_do(w, s); return DS_SKIP;
        case STMT_WHILE:
            walk_conds(w, s->as.while_stmt.conds, s->as.while_stmt.cond_count);
            walk_block(w, s->as.while_stmt.body, s->as.while_stmt.body_count);
            w->count = mark;
            return DS_SKIP;
        case STMT_REPEAT_WHILE:
            walk_block(w, s->as.repeat_while.body, s->as.repeat_while.body_count);
            ds_walk_expr(&w->v, &s->as.repeat_while.cond, NULL);
            return DS_SKIP;
        case STMT_SWITCH:
            ds_walk_expr(&w->v, &s->as.switch_stmt.subject, NULL);
            walk_cases(w, s->as.switch_stmt.cases, s->as.switch_stmt.case_count);
            return DS_SKIP;
        case STMT_DEFER:
            w->where |= DS_IN_DEFER;
            walk_block(w, s->as.block.body, s->as.block.body_count);
            w->where = where;
            return DS_SKIP;
        case STMT_IF_CONFIG: {
            bool maybe = w->maybe; /* the names stay, for what follows the `#endif` */
            w->maybe = true;
            for (uint32_t k = 0; k < s->as.if_config.clause_count; k++) {
                AstIfConfigClause *cl = &s->as.if_config.clauses[k];
                for (uint32_t i = 0; i < cl->stmt_count; i++) ds_walk_stmt(&w->v, &cl->stmts[i], NULL);
            }
            w->maybe = maybe;
            return DS_SKIP;
        }
        default: return DS_GO;
    }
}

static void walk_accessor_names(NameWalk *w, AstAccessor *accessors, uint32_t count) {
    uint32_t mark = w->count, where = w->where;
    w->where |= DS_IN_FUNC;
    for (uint32_t i = 0; i < count; i++) {
        AstAccessor *a = &accessors[i];
        if (a->param_name.name.len > 0) bind_name(w, a->param_name.name);
        else if (sv_eq_cstr(a->kind, "didSet")) bind_name(w, sv_from_cstr("oldValue"));
        else if (sv_eq_cstr(a->kind, "set") || sv_eq_cstr(a->kind, "willSet")) bind_name(w, sv_from_cstr("newValue"));
        else if (sv_eq_cstr(a->kind, "init")) bind_name(w, sv_from_cstr("initialValue"));
        walk_block(w, a->body, a->body_count);
        w->count = mark;
    }
    w->where = where;
}

static void walk_func_names(NameWalk *w, AstDecl *d) {
    uint32_t mark = w->count, where = w->where;
    for (uint32_t i = 0; i < d->as.func_decl.param_count; i++) {
        ds_walk_expr(&w->v, &d->as.func_decl.params[i].default_val, NULL);
    }
    w->where |= DS_IN_FUNC;
    for (uint32_t i = 0; i < d->as.func_decl.param_count; i++) bind_name(w, d->as.func_decl.params[i].name.name);
    walk_block(w, d->as.func_decl.body, d->as.func_decl.body_count);
    walk_accessor_names(w, d->as.func_decl.accessors, d->as.func_decl.accessor_count);
    w->where = where;
    w->count = mark;
}

static void walk_var_names(NameWalk *w, AstDecl *d) {
    for (uint32_t i = 0; i < d->as.var_decl.binding_count; i++) {
        AstPatternBinding *b = &d->as.var_decl.bindings[i];
        ds_walk_expr(&w->v, &b->init, NULL);
        bind_pattern(w, b->pattern, true);
        walk_accessor_names(w, b->accessors, b->accessor_count);
    }
}

static DsWalk names_in_decl(void *ctx, AstDecl **slot, const DsScope *scope) {
    (void)scope;
    NameWalk *w = (NameWalk *)ctx;
    AstDecl *d = *slot;
    uint32_t mark = w->count, where = w->where;
    switch (d->kind) {
        case DECL_VAR: case DECL_LET: walk_var_names(w, d); return DS_SKIP;
        case DECL_FUNC: case DECL_INIT: case DECL_DEINIT: case DECL_SUBSCRIPT: walk_func_names(w, d); return DS_SKIP;
        case DECL_STRUCT: case DECL_CLASS: case DECL_ACTOR: case DECL_ENUM: case DECL_PROTOCOL: case DECL_EXTENSION:
            w->where |= DS_IN_TYPE;
            for (uint32_t i = 0; i < d->as.type_decl.member_count; i++) {
                ds_walk_decl(&w->v, &d->as.type_decl.members[i], NULL);
            }
            w->where = where;
            w->count = mark;
            return DS_SKIP;
        case DECL_IF_CONFIG: {
            bool maybe = w->maybe;
            w->maybe = true;
            for (uint32_t k = 0; k < d->as.if_config.clause_count; k++) {
                AstIfConfigClause *cl = &d->as.if_config.clauses[k];
                for (uint32_t i = 0; i < cl->decl_count; i++) ds_walk_decl(&w->v, &cl->decls[i], NULL);
            }
            w->maybe = maybe;
            return DS_SKIP;
        }
        case DECL_MACRO: return DS_SKIP;
        default: return DS_GO;
    }
}

static void walk_closure_names(NameWalk *w, AstExpr *e) {
    uint32_t mark = w->count, where = w->where;
    for (uint32_t i = 0; i < e->as.closure.capture_count; i++) {
        AstCaptureItem *item = &e->as.closure.captures[i];
        bool is_self = sv_eq_cstr(item->name.name, "self");
        if (item->init) ds_walk_expr(&w->v, &item->init, NULL);
        else report_use(w, (DsUse){ .kind = is_self ? DS_USE_SELF : DS_USE_NAME, .name = item->name.name,
                                    .loc = item->name.loc, .capture = item });
    }
    for (uint32_t i = 0; i < e->as.closure.capture_count; i++) {
        const AstCaptureItem *item = &e->as.closure.captures[i];
        bool same_self = sv_eq_cstr(item->name.name, "self") && (!item->init || item->init->kind == EXPR_SELF);
        if (!same_self) bind_name(w, item->name.name);
    }
    for (uint32_t i = 0; i < e->as.closure.param_count; i++) {
        const AstClosureParam *p = &e->as.closure.params[i];
        bind_name(w, p->second_name.name.len ? p->second_name.name : p->first_name.name);
    }
    w->where |= DS_IN_CLOSURE;
    walk_block(w, e->as.closure.body, e->as.closure.body_count);
    w->where = where;
    w->count = mark;
}

static DsWalk names_in_expr(void *ctx, AstExpr **slot, const DsScope *scope) {
    (void)scope;
    NameWalk *w = (NameWalk *)ctx;
    AstExpr *e = *slot;
    uint32_t where = w->where;
    switch (e->kind) {
        case EXPR_IDENT:
            /* `$0` belongs to the closure around it */
            if (e->as.ident.name.len > 1 && e->as.ident.name.ptr[0] == '$' && e->as.ident.name.ptr[1] >= '0' &&
                e->as.ident.name.ptr[1] <= '9' && (w->where & DS_IN_CLOSURE)) return DS_SKIP;
            report_use(w, (DsUse){ .kind = DS_USE_NAME, .name = e->as.ident.name, .loc = e->loc, .slot = slot,
                                   .where = e == w->callee ? DS_CALLED : 0 });
            return DS_SKIP;
        case EXPR_SELF: case EXPR_SUPER:
            report_use(w, (DsUse){ .kind = e->kind == EXPR_SELF ? DS_USE_SELF : DS_USE_SUPER,
                                   .name = sv_from_cstr("self"), .loc = e->loc, .slot = slot });
            return DS_SKIP;
        case EXPR_MEMBER:
            if (e->as.member.base && e->as.member.base->kind == EXPR_SELF) {
                report_use(w, (DsUse){ .kind = DS_USE_SELF_MEMBER, .name = e->as.member.member.name, .loc = e->loc,
                                       .slot = slot, .where = e == w->callee ? DS_CALLED : 0 });
                return *slot == e ? DS_GO : DS_SKIP;
            }
            return DS_GO;
        case EXPR_CALL: w->callee = e->as.call.callee; return DS_GO;
        case EXPR_CLOSURE: walk_closure_names(w, e); return DS_SKIP;
        case EXPR_POUND_EXPR:
            if (e->as.pound.expansion) {
                ds_walk_expr(&w->v, &e->as.pound.expansion, NULL);
                return DS_SKIP;
            }
            w->where |= DS_IN_MACRO;
            for (uint32_t i = 0; i < e->as.pound.arg_count; i++) ds_walk_expr(&w->v, &e->as.pound.args[i].value, NULL);
            for (uint32_t i = 0; i < e->as.pound.trailer_count; i++) {
                ds_walk_expr(&w->v, &e->as.pound.trailers[i].closure, NULL);
            }
            w->where = where;
            return DS_SKIP;
        case EXPR_IF_CONFIG: /* its conditions are not code */
            ds_walk_expr(&w->v, &e->as.if_config.base, NULL);
            for (uint32_t i = 0; i < e->as.if_config.clause_count; i++) {
                ds_walk_expr(&w->v, &e->as.if_config.clauses[i].chain, NULL);
            }
            return DS_SKIP;
        default: return DS_GO;
    }
}

static DsWalk skip_type(void *ctx, AstType **slot, const DsScope *scope) {
    (void)ctx;
    (void)slot;
    (void)scope;
    return DS_SKIP;
}

static void start_names(NameWalk *w, DsCtx *c, DsUseFn use, void *ctx) {
    *w = (NameWalk){ .c = c, .use = use, .ctx = ctx };
    w->v = (DsVisitor){ .ctx = w, .decl = names_in_decl, .stmt = names_in_stmt, .expr = names_in_expr,
                        .type = skip_type };
}

void ds_free_names(DsCtx *c, AstStmt **body, uint32_t count, const StrView *known, uint32_t known_count, DsUseFn use,
                   void *ctx) {
    NameWalk w;
    start_names(&w, c, use, ctx);
    for (uint32_t i = 0; i < known_count; i++) bind_name(&w, known[i]);
    walk_block(&w, body, count);
}

void ds_free_names_expr(DsCtx *c, AstExpr **slot, DsUseFn use, void *ctx) {
    NameWalk w;
    start_names(&w, c, use, ctx);
    ds_walk_expr(&w.v, slot, NULL);
}

static void add_pattern_names(DsCtx *c, AstPattern *p, DsVec *names) {
    if (!p) return;
    if (p->kind == PAT_IDENT) ds_push(c, names, &p->as.ident.name);
    for (uint32_t i = 0; p->kind == PAT_TUPLE && i < p->as.tuple.elem_count; i++) {
        add_pattern_names(c, p->as.tuple.elems[i].pat, names);
    }
}

typedef struct NameList {
    DsCtx *c;
    DsVec *names;
} NameList;

static DsWalk list_async_let(void *ctx, AstDecl **slot, const DsScope *scope) {
    (void)scope;
    NameList *l = (NameList *)ctx;
    const AstDecl *d = *slot;
    if ((d->kind != DECL_LET && d->kind != DECL_VAR) || !(d->mods & MOD_ASYNC)) return DS_GO;
    for (uint32_t i = 0; i < d->as.var_decl.binding_count; i++) {
        add_pattern_names(l->c, d->as.var_decl.bindings[i].pattern, l->names);
    }
    return DS_GO;
}

void ds_async_let_names(DsCtx *c, SourceFile *sf, DsVec *names) {
    NameList l = { c, names };
    ds_walk_file(&(DsVisitor){ .ctx = &l, .decl = list_async_let }, sf);
}

typedef struct NameSearch {
    const DsVec *names;
    bool found;
} NameSearch;

static void look_up_use(void *ctx, const DsUse *use) {
    NameSearch *s = (NameSearch *)ctx;
    for (uint32_t i = 0; use->kind == DS_USE_NAME && i < s->names->count; i++) {
        s->found |= sv_eq(*(const StrView *)s->names->items[i], use->name);
    }
}

bool ds_uses_name_of(DsCtx *c, const DsVec *names, AstStmt **body, uint32_t count) {
    NameSearch s = { .names = names };
    if (names->count > 0) ds_free_names(c, body, count, NULL, 0, look_up_use, &s);
    return s.found;
}

/* ---- The pass ---- */

/* A property that has been taken apart: uses in initializers go to the storage. */
typedef struct Observed {
    AstDecl *type;
    StrView path;                   /* `Outer.Inner`; empty for a type that no extension can name */
    StrView name, storage;
} Observed;

/* What a type and its extensions say about its coding. */
typedef struct Coding {
    bool encodes, decodes;
    bool has_encode, has_decode;
} Coding;

typedef struct Extension {
    AstDecl *decl;
    StrView path;
} Extension;

typedef struct Pass {
    DsCtx *c;
    bool ok;
    bool only_lazy;                 /* observed properties stay, and members are derived already */
    DsVec observed;                 /* Observed */
    DsVec aliases, protocols;       /* AstDecl: all of the file */
    DsVec extensions;               /* Extension: all of the file */
    const AstDecl *coded;           /* the type that `coding` is about */
    Coding coding;
    SourceFile *sf;
} Pass;

typedef enum Place { PLACE_FILE, PLACE_LOCAL, PLACE_MEMBER } Place;

/* Where a declaration stands. */
typedef struct Site {
    Place place;
    AstDecl *owner;                 /* of a member: the type or extension */
    StrView path;
} Site;

typedef struct Property {
    Pass *p;
    const Site *site;
    AstDecl *decl;
    AstPatternBinding *binding;
    AstIdent name;
    AstType *type;
    AstAccessor *will_set, *did_set;
    bool is_lazy, is_override, is_static;
    bool reads_old;
    StrView storage;
    SrcLoc loc;
} Property;

static bool refuse(Pass *p, SrcLoc loc, const char *why) {
    p->ok = false;
    return ds_refuse(p->c, k_pass, loc, why);
}

static StrView join(DsCtx *c, StrView a, const char *between, StrView b) {
    uint32_t mid = (uint32_t)strlen(between);
    char *s = (char *)arena_alloc(c->arena, (size_t)a.len + mid + b.len + 1, 1);
    if (a.len > 0) memcpy(s, a.ptr, a.len);
    memcpy(s + a.len, between, mid);
    if (b.len > 0) memcpy(s + a.len + mid, b.ptr, b.len);
    s[a.len + mid + b.len] = '\0';
    return sv_make(s, a.len + mid + b.len);
}

/* ---- What a declaration is ---- */

static bool is_observer(const AstAccessor *a) { return sv_eq_cstr(a->kind, "willSet") || sv_eq_cstr(a->kind, "didSet"); }

static bool has_observer(const AstPatternBinding *b) {
    for (uint32_t i = 0; i < b->accessor_count; i++) {
        if (is_observer(&b->accessors[i])) return true;
    }
    return false;
}

static bool needs_work(const AstDecl *d) {
    if (d->kind != DECL_VAR) return false;
    if (d->mods & MOD_LAZY) return true;
    for (uint32_t i = 0; i < d->as.var_decl.binding_count; i++) {
        if (has_observer(&d->as.var_decl.bindings[i])) return true;
    }
    return false;
}

static StrView bare_attr(const AstAttr *a) {
    return a->name.len > 0 && a->name.ptr[0] == '@' ? sv_make(a->name.ptr + 1, a->name.len - 1) : a->name;
}

static bool attr_is(const AstAttr *a, const char *name) { return sv_eq_cstr(bare_attr(a), name); }

/* Among the plain attributes, the ones that are not built in are global actors. */
static bool is_actor_attr(const AstAttr *a) {
    static const char *const k_built_in[] = { "IBOutlet", "IBInspectable", "IBAction", "IBDesignable", "IBSegueAction",
                                              "GKInspectable", "NSCopying", "NSManaged", "NSApplicationMain",
                                              "UIApplicationMain", "Sendable", "LLDBDebuggerFunction" };
    StrView name = bare_attr(a);
    if (name.len == 0 || name.ptr[0] == '_' || (name.ptr[0] >= 'a' && name.ptr[0] <= 'z' && !memchr(name.ptr, '.', name.len))) {
        return false;
    }
    for (size_t i = 0; i < sizeof(k_built_in) / sizeof(k_built_in[0]); i++) {
        if (sv_eq_cstr(name, k_built_in[i])) return false;
    }
    return true;
}

/* Who may name the property, and which of several is meant: nothing about how it is stored. */
static bool is_about_its_name(const AstAttr *a) {
    static const char *const k_names[] = {"_spi", "_disfavoredOverload", "_documentation"};
    for (size_t i = 0; i < sizeof(k_names) / sizeof(k_names[0]); i++) if (attr_is(a, k_names[i])) return true;
    return false;
}

static bool check_attrs(Property *v) {
    const DsFacts *f = v->p->c->facts;
    for (uint32_t i = 0; i < v->decl->attrs.count; i++) {
        const AstAttr *a = &v->decl->attrs.items[i];
        if (f->wrapper && f->wrapper(f->ctx, a)) {
            return refuse(v->p, a->loc, "a property wrapper has to be expanded before the observers of its property");
        }
        if (!f->plain_attr || !f->plain_attr(f->ctx, a)) {
            return refuse(v->p, a->loc, "it is not known what this attribute does to the property");
        }
        if (attr_is(a, "NSCopying") || attr_is(a, "NSManaged") ||
            (sv_starts_with_cstr(bare_attr(a), "_") && !is_about_its_name(a))) {
            return refuse(v->p, a->loc, "this attribute changes how the property is stored");
        }
    }
    return true;
}

static DsWalk stop_at_opaque(void *ctx, AstType **slot, const DsScope *scope) {
    (void)ctx;
    (void)scope;
    return (*slot)->kind == TYPE_OPAQUE || (*slot)->kind == TYPE_ERROR ? DS_STOP : DS_GO;
}

/* A `some P` that is written twice would be two types. */
static bool can_repeat_type(Pass *p, AstType *type) {
    AstExpr *e = ds_type_expr(p->c, type, type->loc);
    return ds_walk_expr(&(DsVisitor){ .type = stop_at_opaque }, &e, NULL);
}

static bool find_type(Property *v) {
    DsCtx *c = v->p->c;
    if (v->is_lazy && v->p->only_lazy && v->site->place == PLACE_MEMBER && c->facts->type_into_value)
        c->facts->type_into_value(c->facts->ctx, v->site->owner, v->binding);
    v->type = v->binding->type;
    if (!v->type && v->binding->init && c->facts->expr_type) {
        v->type = c->facts->expr_type(c->facts->ctx, v->binding->init);
    }
    if (!v->type && v->is_lazy && v->p->only_lazy && v->binding->init) return true;    /* the checker says it later: typed_by_getter */
    if (!v->type) return refuse(v->p, v->loc, "needs the type of the property, which is not written");
    if (!can_repeat_type(v->p, v->type)) return refuse(v->p, v->loc, "the type of the property cannot be written twice");
    return true;
}

typedef struct OldValueUse {
    bool used, unsure;
} OldValueUse;

static void note_old_value(void *ctx, const DsUse *use) {
    OldValueUse *o = (OldValueUse *)ctx;
    if (use->kind != DS_USE_NAME || !sv_eq_cstr(use->name, "oldValue")) return;
    o->used = true;
    o->unsure |= (use->where & (DS_UNSURE | DS_IN_TYPE)) != 0;
}

/* The old value is loaded if didSet gives it a name, used or not, or uses the name it has by itself. */
static bool find_old_value(Property *v) {
    if (!v->did_set) return true;
    if (v->did_set->param_name.name.len > 0) {
        v->reads_old = true;
        return true;
    }
    OldValueUse use = {0};
    ds_free_names(v->p->c, v->did_set->body, v->did_set->body_count, NULL, 0, note_old_value, &use);
    if (use.unsure) return refuse(v->p, v->loc, "cannot tell whether didSet uses the old value");
    v->reads_old = use.used;
    return true;
}

static bool find_accessors(Property *v) {
    for (uint32_t i = 0; i < v->binding->accessor_count; i++) {
        AstAccessor *a = &v->binding->accessors[i];
        if (!is_observer(a)) return refuse(v->p, v->loc, "observers next to another accessor");
        if (a->mods || a->attrs.count > 0 || a->is_async || a->is_throws || !a->has_body) {
            return refuse(v->p, v->loc, "an observer with modifiers, attributes or effects");
        }
        if (sv_eq_cstr(a->kind, "willSet")) v->will_set = a;
        else v->did_set = a;
    }
    return find_old_value(v);
}

/* ---- Conformances that are derived from the names of stored properties ---- */

static StrView last_name(const AstType *t) {
    while (t && t->kind == TYPE_ATTRIBUTED) t = t->as.attributed.inner;
    return t && t->kind == TYPE_NAMED ? t->as.named.name.name : sv_empty();
}

static void note_coding(const Pass *p, Coding *k, const AstType *t, uint32_t depth) {
    while (t && t->kind == TYPE_ATTRIBUTED) t = t->as.attributed.inner; /* `@unchecked Sendable & Codable` */
    if (t && t->kind == TYPE_COMPOSITION) {
        for (uint32_t i = 0; i < t->as.comp.type_count; i++) note_coding(p, k, t->as.comp.types[i], depth);
        return;
    }
    StrView name = last_name(t);
    k->encodes |= sv_eq_cstr(name, "Codable") || sv_eq_cstr(name, "Encodable");
    k->decodes |= sv_eq_cstr(name, "Codable") || sv_eq_cstr(name, "Decodable");
    if (name.len == 0 || depth > 16) return;
    for (uint32_t i = 0; i < p->aliases.count; i++) {
        const AstDecl *d = (const AstDecl *)p->aliases.items[i];
        if (sv_eq(d->as.alias_decl.name.name, name)) note_coding(p, k, d->as.alias_decl.aliased_type, depth + 1);
    }
    for (uint32_t i = 0; i < p->protocols.count; i++) {
        const AstDecl *d = (const AstDecl *)p->protocols.items[i];
        for (uint32_t j = 0; sv_eq(d->as.type_decl.name.name, name) && j < d->as.type_decl.inherit_count; j++) {
            note_coding(p, k, d->as.type_decl.inherits[j], depth + 1);
        }
    }
}

static void note_coding_members(const Pass *p, Coding *k, const AstDecl *type) {
    for (uint32_t i = 0; i < type->as.type_decl.inherit_count; i++) note_coding(p, k, type->as.type_decl.inherits[i], 0);
    for (uint32_t i = 0; i < type->as.type_decl.member_count; i++) {
        const AstDecl *m = type->as.type_decl.members[i];
        if (m->kind != DECL_INIT && m->kind != DECL_FUNC) continue;
        if (m->as.func_decl.param_count != 1) continue;
        const AstParam *a = &m->as.func_decl.params[0];
        StrView label = a->label.len ? a->label : a->name.name;
        k->has_decode |= m->kind == DECL_INIT && sv_eq_cstr(label, "from");
        k->has_encode |= m->kind == DECL_FUNC && sv_eq_cstr(m->as.func_decl.name.name, "encode") && sv_eq_cstr(label, "to");
    }
}

/* ---- Paths of types ---- */

static StrView type_path(DsCtx *c, const AstType *t) {
    if (!t || t->kind != TYPE_NAMED) return sv_empty();
    if (!t->as.named.base) return t->as.named.name.name;
    StrView base = type_path(c, t->as.named.base);
    return base.len ? join(c, base, ".", t->as.named.name.name) : base;
}

static bool is_type_kind(AstDeclKind k) { return k >= DECL_STRUCT && k <= DECL_EXTENSION; }

/* The path of `d`, declared in `scope`; empty inside functions. */
static StrView decl_path(DsCtx *c, const AstDecl *d, const DsScope *scope) {
    if (d->kind == DECL_EXTENSION) return type_path(c, d->as.type_decl.ext_type);
    for (; scope && !scope->decl; scope = scope->parent) {
        if (scope->closure) return sv_empty();
    }
    if (!scope) return d->as.type_decl.name.name;
    if (!is_type_kind(scope->decl->kind)) return sv_empty();
    StrView outer = decl_path(c, scope->decl, scope->parent);
    return outer.len ? join(c, outer, ".", d->as.type_decl.name.name) : outer;
}

static Coding coding_of(Pass *p, const Site *site) {
    if (p->coded == site->owner) return p->coding;
    Coding k = {0};
    note_coding_members(p, &k, site->owner);
    for (uint32_t i = 0; site->path.len > 0 && i < p->extensions.count; i++) {
        const Extension *e = (const Extension *)p->extensions.items[i];
        if (sv_eq(e->path, site->path)) note_coding_members(p, &k, e->decl);
    }
    p->coded = site->owner;
    return p->coding = k;
}

/* The keys that a derived coding uses are the names of the stored properties. */
static bool check_coding(Property *v) {
    if (v->p->only_lazy || v->site->place != PLACE_MEMBER || v->is_static || v->is_override) return true;
    const Coding k = coding_of(v->p, v->site);
    if ((k.encodes && !k.has_encode) || (k.decodes && !k.has_decode)) {
        return refuse(v->p, v->loc, "the type derives its coding from the names of its stored properties");
    }
    /* What this file does not show: a protocol or an extension in another one. */
    const DsFacts *f = v->p->c->facts;
    if (!f->is_codable || k.encodes || k.decodes || (k.has_encode && k.has_decode)) return true;
    bool known = false, codable = f->is_codable(f->ctx, v->site->owner, &known);
    if (!known) return refuse(v->p, v->loc, "it is not known whether the type derives a coding from its stored properties");
    if (codable) return refuse(v->p, v->loc, "the type derives its coding from the names of its stored properties");
    return true;
}

/* ---- Building the parts ---- */

static AstExpr *storage_ref(const Property *v) {
    DsCtx *c = v->p->c;
    if (v->is_override) return ds_member_sv(c, ds_expr(c, EXPR_SUPER, v->loc), v->name.name, v->loc);
    if (v->site->place != PLACE_MEMBER) return ds_ident(c, v->storage, v->loc);
    return ds_member_sv(c, ds_self(c, v->loc), v->storage, v->loc);
}

/* `.some(e)`, so that an optional value is not taken for the optional around it. The checker that finds a type nobody has
 * written knows the difference. */
static AstExpr *some(const Property *v, AstExpr *e, SrcLoc loc) {
    DsCtx *c = v->p->c;
    if (!v->type) return e;
    AstExpr *callee = ds_expr(c, EXPR_IMPLICIT_MEMBER, loc);
    callee->as.ident = ds_id(sv_from_cstr("some"), loc);
    return ds_call1(c, callee, NULL, e, loc);
}

static AstStmt *let_stmt(const Property *v, StrView name, AstType *type, AstExpr *init) {
    DsCtx *c = v->p->c;
    return ds_decl_stmt(c, ds_var(c, false, name, type ? ds_clone_type(c, type) : NULL, init, v->loc));
}

static AstStmt *do_block(DsCtx *c, AstStmt **body, uint32_t count, SrcLoc loc) {
    AstStmt *s = ds_stmt(c, STMT_DO, loc);
    s->as.do_stmt.body = body;
    s->as.do_stmt.body_count = count;
    return s;
}

static AstAccessor accessor(const char *kind, const DsVec *body) {
    return (AstAccessor){ .kind = sv_from_cstr(kind), .has_body = true, .body = (AstStmt **)body->items,
                          .body_count = body->count };
}

typedef struct ReturnRewrite {
    DsCtx *c;
    StrView label;
    uint32_t count;
} ReturnRewrite;

static DsWalk skip_functions(void *ctx, AstDecl **slot, const DsScope *scope) {
    (void)ctx;
    (void)scope;
    AstDeclKind k = (*slot)->kind;
    if (k != DECL_VAR && k != DECL_LET) return k == DECL_IF_CONFIG || k == DECL_STMT || k == DECL_POUND_EXPR ? DS_GO : DS_SKIP;
    return DS_GO;
}

static DsWalk skip_closures(void *ctx, AstExpr **slot, const DsScope *scope) {
    (void)ctx;
    (void)scope;
    return (*slot)->kind == EXPR_CLOSURE ? DS_SKIP : DS_GO;
}

static DsWalk return_to_break(void *ctx, AstStmt **slot, const DsScope *scope) {
    ReturnRewrite *r = (ReturnRewrite *)ctx;
    if ((*slot)->kind != STMT_RETURN || (scope && scope->accessor)) return DS_GO;
    AstStmt *leave = ds_stmt(r->c, STMT_BREAK, (*slot)->loc);
    leave->as.label = ds_id(r->label, (*slot)->loc);
    r->count++;
    AstExpr *value = (*slot)->as.expr;
    if (!value) {
        *slot = leave;
        return DS_SKIP;
    }
    DsVec body = {0}; /* `return f()` with a Void result */
    ds_push(r->c, &body, ds_expr_stmt(r->c, value));
    ds_push(r->c, &body, leave);
    *slot = do_block(r->c, (AstStmt **)body.items, body.count, (*slot)->loc);
    return DS_SKIP;
}

/* The body of an observer as one statement. Its nodes are used once: facts may be known by node. */
static AstStmt *observer_body(const Property *v, AstStmt **stmts, uint32_t count, bool copy) {
    DsCtx *c = v->p->c;
    AstStmt **body = ARENA_ALLOC_N(c->arena, AstStmt *, count + 1);
    for (uint32_t i = 0; i < count; i++) body[i] = copy ? ds_clone_stmt(c, stmts[i]) : stmts[i];
    ReturnRewrite r = { .c = c, .label = ds_fresh(c, "observer") };
    DsVisitor find = { .ctx = &r, .decl = skip_functions, .stmt = return_to_break, .expr = skip_closures };
    for (uint32_t i = 0; i < count; i++) ds_walk_stmt(&find, &body[i], NULL);
    AstStmt *block = do_block(c, body, count, v->loc);
    if (r.count == 0) return block;
    AstStmt *labeled = ds_stmt(c, STMT_LABELED, v->loc);
    labeled->as.labeled.label = ds_id(r.label, v->loc);
    labeled->as.labeled.stmt = block;
    return labeled;
}

/* The parameter gets a scope of its own: the body may declare that name again. */
static AstStmt *call_observer(const Property *v, const AstAccessor *a, const char *implicit, StrView value) {
    DsCtx *c = v->p->c;
    AstStmt *body = observer_body(v, a->body, a->body_count, false);
    if (value.len == 0) return body;
    StrView name = a->param_name.name.len ? a->param_name.name : sv_from_cstr(implicit);
    DsVec outer = {0};
    AstStmt *let = let_stmt(v, name, v->type, ds_ident(c, value, v->loc));
    let->as.decl->as.var_decl.bindings[0].pattern->as.ident.backticked = a->param_name.backticked;
    ds_push(c, &outer, let);
    ds_push(c, &outer, body);
    return do_block(c, (AstStmt **)outer.items, outer.count, v->loc);
}

static AstAccessor make_setter(const Property *v) {
    DsCtx *c = v->p->c;
    StrView value = ds_fresh(c, "new"), old = sv_empty();
    DsVec body = {0};
    if (v->reads_old) {
        old = ds_fresh(c, "old");
        /* a lazy property is asked for its value, which may compute it */
        AstExpr *from = !v->is_lazy ? storage_ref(v)
                        : v->site->place == PLACE_MEMBER ? ds_member_sv(c, ds_self(c, v->loc), v->name.name, v->loc)
                                                         : ds_ident(c, v->name.name, v->loc);
        ds_push(c, &body, let_stmt(v, old, v->type, from));
    }
    if (v->will_set) ds_push(c, &body, call_observer(v, v->will_set, "newValue", value));
    AstExpr *stored = ds_ident(c, value, v->loc);
    if (v->is_lazy) stored = some(v, stored, v->loc);
    ds_push(c, &body, ds_expr_stmt(c, ds_assign(c, storage_ref(v), stored, v->loc)));
    if (v->did_set) ds_push(c, &body, call_observer(v, v->did_set, "oldValue", old));
    AstAccessor a = accessor("set", &body);
    a.param_name = ds_id(value, v->loc);
    return a;
}

static AstAccessor make_getter(const Property *v) {
    DsCtx *c = v->p->c;
    DsVec body = {0};
    ds_push(c, &body, ds_return(c, storage_ref(v), v->loc));
    return accessor("get", &body);
}

static AstType *optional_of(const Property *v) {
    DsCtx *c = v->p->c;
    AstType *t = ds_clone_type(c, v->type);
    if (t->kind == TYPE_IUO) t->kind = TYPE_OPTIONAL;
    return ds_unary_type(c, TYPE_OPTIONAL, t, v->loc);
}

static AstAccessor make_lazy_getter(const Property *v) {
    DsCtx *c = v->p->c;
    StrView known = ds_fresh(c, "value"), fresh = ds_fresh(c, "value");
    DsVec body = {0}, found = {0};
    AstStmt *test = ds_stmt(c, STMT_IF, v->loc);
    AstCondition *cond = ARENA_ALLOC(c->arena, AstCondition);
    *cond = (AstCondition){ .kind = COND_BINDING, .pattern = ds_name_pattern(c, known, v->loc), .expr = storage_ref(v),
                            .loc = v->loc };
    ds_push(c, &found, ds_return(c, ds_ident(c, known, v->loc), v->loc));
    test->as.if_stmt.conds = cond;
    test->as.if_stmt.cond_count = 1;
    test->as.if_stmt.then_body = (AstStmt **)found.items;
    test->as.if_stmt.then_count = found.count;
    ds_push(c, &body, test);
    ds_push(c, &body, let_stmt(v, fresh, v->type, v->binding->init));
    AstExpr *stored = some(v, ds_ident(c, fresh, v->loc), v->loc);
    ds_push(c, &body, ds_expr_stmt(c, ds_assign(c, storage_ref(v), stored, v->loc)));
    ds_push(c, &body, ds_return(c, ds_ident(c, fresh, v->loc), v->loc));
    AstAccessor a = accessor("get", &body);
    if (v->site->place == PLACE_MEMBER && v->site->owner->kind == DECL_STRUCT) a.mods = MOD_MUTATING;
    return a;
}

/* A change in place: nobody asks for the value before or after it. */
static AstAccessor make_modify(const Property *v) {
    DsCtx *c = v->p->c;
    DsVec body = {0};
    AstExpr *place = ds_expr(c, EXPR_INOUT, v->loc);
    place->as.unary.inner = storage_ref(v);
    AstExpr *yield = ds_call1(c, ds_ident(c, sv_from_cstr("yield"), v->loc), NULL, place, v->loc);
    /* The place of the operand is what tells `yield x` from a call of a function with that name. */
    yield->as.call.args[0].loc.offset = v->loc.offset + 1;
    ds_push(c, &body, ds_expr_stmt(c, yield));
    ds_push(c, &body, observer_body(v, v->did_set->body, v->did_set->body_count, true));
    return accessor("_modify", &body);
}

static bool in_memberwise_init(const Property *v) {
    if (v->site->place != PLACE_MEMBER || v->is_static || v->is_lazy || v->site->owner->kind != DECL_STRUCT) return false;
    if (v->decl->mods & MOD_PRIVATE && v->binding->init) return false; /* left out of it */
    const AstDecl *type = v->site->owner;
    for (uint32_t i = 0; i < type->as.type_decl.member_count; i++) {
        if (type->as.type_decl.members[i]->kind == DECL_INIT) return false;
    }
    return true;
}

static void add_attr(DsCtx *c, AstAttrList *list, AstAttr a) {
    AstAttr *items = ARENA_ALLOC_N(c->arena, AstAttr, list->count + 1);
    if (list->count > 0) memcpy(items, list->items, sizeof(AstAttr) * list->count);
    items[list->count] = a;
    list->items = items;
    list->count++;
}

static AstAccessor make_init_accessor(const Property *v) {
    DsCtx *c = v->p->c;
    StrView value = ds_fresh(c, "initial");
    DsVec body = {0};
    ds_push(c, &body, ds_expr_stmt(c, ds_assign(c, storage_ref(v), ds_ident(c, value, v->loc), v->loc)));
    return ds_init_accessor(c, v->storage, value, (AstStmt **)body.items, body.count, v->loc);
}

/* ---- Own uses go to the storage ---- */

typedef struct Redirect {
    Pass *p;
    const Property *own;            /* in its own observers ... */
    DsVec *props;                   /* ... or in an initializer: Observed */
    bool instance;                  /* `self.x` counts */
    bool check_only;
    bool unsure;
} Redirect;

static StrView redirect_target(const Redirect *r, StrView name) {
    if (r->own) return sv_eq(r->own->name.name, name) ? r->own->storage : sv_empty();
    for (uint32_t i = 0; i < r->props->count; i++) {
        const Observed *o = (const Observed *)r->props->items[i];
        if (sv_eq(o->name, name)) return o->storage;
    }
    return sv_empty();
}

static void redirect_use(void *ctx, const DsUse *use) {
    Redirect *r = (Redirect *)ctx;
    DsCtx *c = r->p->c;
    if (use->kind != DS_USE_NAME && !(use->kind == DS_USE_SELF_MEMBER && r->instance)) return;
    StrView storage = redirect_target(r, use->name);
    if (storage.len == 0) return;
    if (use->where & (DS_IN_CLOSURE | DS_IN_FUNC | DS_IN_TYPE)) return;
    if ((use->where & DS_IN_DEFER) && c->swift_major < 6) return;
    if (use->where & (DS_UNSURE | DS_IN_MACRO)) {
        r->unsure = true;
        if (!r->check_only) refuse(r->p, use->loc, "cannot tell whether this is the observed property");
        return;
    }
    if (r->check_only || use->capture) return;
    AstExpr *to = r->instance ? ds_member_sv(c, ds_self(c, use->loc), storage, use->loc) : ds_ident(c, storage, use->loc);
    if (use->shorthand) use->shorthand->expr = to;
    else *use->slot = to;
}

static bool redirect_observers(Property *v, bool check_only) {
    if (v->is_lazy || v->is_override) return true;
    AstAccessor *both[] = { v->will_set, v->did_set };
    Redirect r = { .p = v->p, .own = v, .instance = v->site->place == PLACE_MEMBER, .check_only = check_only };
    for (int i = 0; i < 2; i++) {
        if (!both[i]) continue;
        StrView param = both[i]->param_name.name.len ? both[i]->param_name.name
                                                     : sv_from_cstr(i == 0 ? "newValue" : "oldValue");
        ds_free_names(v->p->c, both[i]->body, both[i]->body_count, &param, 1, redirect_use, &r);
    }
    if (r.unsure) return refuse(v->p, v->loc, "cannot tell where the observers use their own property");
    return true;
}

/* ---- One declaration ---- */

static AstDecl *make_storage(const Property *v) {
    DsCtx *c = v->p->c;
    uint64_t mods = v->decl->mods;
    AstType *type = !v->type ? NULL : v->is_lazy ? optional_of(v) : ds_clone_type(c, v->type);
    AstDecl *d = ds_var(c, true, v->storage, type, v->is_lazy ? ds_nil(c, v->loc) : v->binding->init, v->loc);
    if (v->site->place != PLACE_LOCAL) d->mods |= MOD_PRIVATE;
    d->mods |= mods & (MOD_WEAK | MOD_UNOWNED | MOD_UNOWNED_SAFE | MOD_UNOWNED_UNSAFE | MOD_NONISOLATED | MOD_UNSAFE);
    if (v->is_static) d->mods |= MOD_STATIC;
    else if (v->site->place == PLACE_MEMBER && (v->site->owner->kind == DECL_CLASS || v->site->owner->kind == DECL_ACTOR)) d->mods |= MOD_FINAL;
    bool shared = v->is_static || v->site->place == PLACE_FILE;
    for (uint32_t i = 0; i < v->decl->attrs.count; i++) {
        const AstAttr *a = &v->decl->attrs.items[i];
        if (is_actor_attr(a) || (shared && attr_is(a, "available"))) add_attr(c, &d->attrs, *a);
    }
    return d;
}

static AstDecl *make_computed(const Property *v) {
    DsCtx *c = v->p->c;
    AstDecl *d = ds_var(c, true, v->name.name, v->type, NULL, v->loc);
    d->loc = v->decl->loc;
    d->attrs = v->decl->attrs;
    d->mods = v->decl->mods & ~(MOD_LAZY | MOD_WEAK | MOD_UNOWNED | MOD_UNOWNED_SAFE | MOD_UNOWNED_UNSAFE | MOD_UNSAFE);
    AstPatternBinding *b = &d->as.var_decl.bindings[0];
    b->pattern->as.ident = v->name;
    AstAccessor *list = ARENA_ALLOC_N(c->arena, AstAccessor, 4);
    uint32_t n = 0;
    if (in_memberwise_init(v)) list[n++] = make_init_accessor(v);
    list[n++] = v->is_lazy ? make_lazy_getter(v) : make_getter(v);
    bool in_place = v->did_set && !v->will_set && !v->reads_old && !v->is_lazy && !v->is_override;
    if (in_place) list[n + 1] = make_modify(v); /* first: the setter changes the body that is copied here */
    list[n++] = make_setter(v);
    n += in_place;
    b->accessors = list;
    b->accessor_count = n;
    b->has_accessor_block = true;
    b->typed_by_getter = !v->type;
    b->is_lazy = v->is_lazy;
    return d;
}

static void add_parts(Property *v, DsVec *out) {
    DsCtx *c = v->p->c;
    redirect_observers(v, false);
    AstDecl *computed = make_computed(v);
    if (!v->is_override) {
        AstDecl *storage = make_storage(v);
        if (!v->type) storage->as.var_decl.bindings[0].storage_of = computed;
        if (in_memberwise_init(v)) {
            /* The initial value is the default of the parameter, so it stays with the property. */
            AstPatternBinding *to = &computed->as.var_decl.bindings[0], *from = &storage->as.var_decl.bindings[0];
            to->init = from->init;
            from->init = NULL;
            if (v->type->kind == TYPE_OPTIONAL || v->type->kind == TYPE_IUO) {
                if (!to->init) to->init = ds_nil(c, v->loc);
                /* `T?` would start as nil by itself, and then there is nothing to initialize */
                AstType **args = ARENA_ALLOC_N(c->arena, AstType *, 1);
                args[0] = from->type->as.unary.inner;
                from->type = ds_named_type(c, sv_from_cstr("Optional"), args, 1, v->loc);
            }
        }
        ds_push(c, out, storage);
    }
    ds_push(c, out, computed);
    bool direct = v->site->place == PLACE_MEMBER && !v->is_static && !v->is_lazy && !v->is_override;
    if (direct) {
        Observed *o = ARENA_ALLOC(c->arena, Observed);
        *o = (Observed){ v->site->owner, v->site->path, v->name.name, v->storage };
        ds_push(c, &v->p->observed, o);
    }
    c->rewrites++;
}

static bool check_kind(Property *v) {
    const AstPatternBinding *b = v->binding;
    uint64_t mods = v->decl->mods;
    bool references = mods & (MOD_WEAK | MOD_UNOWNED | MOD_UNOWNED_SAFE | MOD_UNOWNED_UNSAFE);
    if (v->is_lazy && !b->init) return refuse(v->p, v->loc, "a lazy property without an initial value");
    if (v->is_lazy && (references || v->is_static)) return refuse(v->p, v->loc, "a lazy property that is weak or static");
    if (v->is_override && !v->is_lazy && b->init) return refuse(v->p, v->loc, "an override with an initial value");
    bool starts_nil = !v->type || v->type->kind == TYPE_OPTIONAL || v->type->kind == TYPE_IUO;
    if (v->site->place != PLACE_MEMBER && !b->init && !starts_nil) {
        return refuse(v->p, v->loc, "an observed variable without an initial value");
    }
    if (v->site->place == PLACE_MEMBER && !v->is_static && v->site->owner->kind == DECL_EXTENSION && !v->is_override) {
        return refuse(v->p, v->loc, "a stored property in an extension");
    }
    if (v->site->place == PLACE_MEMBER && v->site->owner->kind == DECL_PROTOCOL) {
        return refuse(v->p, v->loc, "a stored property in a protocol");
    }
    return true;
}

static bool describe(Property *v) {
    if (!v->binding->pattern || v->binding->pattern->kind != PAT_IDENT) {
        return refuse(v->p, v->loc, "a lazy or observed declaration of more than one name");
    }
    v->name = v->binding->pattern->as.ident;
    v->loc = v->name.loc;
    uint64_t mods = v->decl->mods;
    v->is_lazy = (mods & MOD_LAZY) != 0;
    v->is_static = (mods & (MOD_STATIC | MOD_CLASS)) != 0;
    v->is_override = (mods & MOD_OVERRIDE) && !v->is_lazy;
    v->storage = join(v->p->c, sv_from_cstr(v->is_lazy ? DS_LAZY_STORAGE : DS_OBSERVED_STORAGE), "", v->name.name);
    return check_attrs(v) && find_type(v) && check_kind(v) && find_accessors(v) && check_coding(v) &&
           redirect_observers(v, true);
}

/* Adds what `d` becomes to `out`: all of its bindings, or `d` itself. */
static void take_apart(Pass *p, AstDecl *d, const Site *site, DsVec *out) {
    uint32_t n = d->as.var_decl.binding_count;
    Property *parts = ARENA_ALLOC_N(p->c->arena, Property, n + 1);
    bool ok = true;
    for (uint32_t i = 0; i < n && ok; i++) {
        parts[i] = (Property){ .p = p, .site = site, .decl = d, .binding = &d->as.var_decl.bindings[i], .loc = d->loc };
        ok = describe(&parts[i]);
    }
    if (!ok) {
        ds_push(p->c, out, d);
        return;
    }
    for (uint32_t i = 0; i < n; i++) add_parts(&parts[i], out);
}

/* ---- Lists of declarations and statements ---- */

static bool is_chosen(const Pass *p, const AstDecl *d) {
    return needs_work(d) && (!p->only_lazy || (d->mods & MOD_LAZY));
}

static void do_decls(Pass *p, AstDecl ***decls, uint32_t *count, const Site *site);

static void do_branches(Pass *p, AstDecl *d, const Site *site) {
    for (uint32_t i = 0; i < d->as.if_config.clause_count; i++) {
        AstIfConfigClause *cl = &d->as.if_config.clauses[i];
        do_decls(p, &cl->decls, &cl->decl_count, site);
    }
}

static void do_decls(Pass *p, AstDecl ***decls, uint32_t *count, const Site *site) {
    DsVec out = {0};
    bool changed = false;
    for (uint32_t i = 0; i < *count; i++) {
        AstDecl *d = (*decls)[i];
        if (d->kind == DECL_IF_CONFIG) do_branches(p, d, site);
        if (is_chosen(p, d)) take_apart(p, d, site, &out);
        else ds_push(p->c, &out, d);
        changed |= out.items[out.count - 1] != d; /* an override becomes one declaration as well */
    }
    if (!changed) return;
    *decls = (AstDecl **)out.items;
    *count = out.count;
}

static void do_stmts(Pass *p, AstStmt ***body, uint32_t *count) {
    static const Site k_local = { .place = PLACE_LOCAL };
    DsVec out = {0};
    bool changed = false;
    for (uint32_t i = 0; i < *count; i++) {
        AstStmt *s = (*body)[i];
        if (s->kind == STMT_DECL && s->as.decl && s->as.decl->kind == DECL_IF_CONFIG) do_branches(p, s->as.decl, &k_local);
        if (s->kind != STMT_DECL || !s->as.decl || !is_chosen(p, s->as.decl)) {
            ds_push(p->c, &out, s);
            continue;
        }
        DsVec parts = {0};
        take_apart(p, s->as.decl, &k_local, &parts);
        for (uint32_t k = 0; k < parts.count; k++) {
            if (parts.items[k] == s->as.decl) ds_push(p->c, &out, s);
            else ds_push(p->c, &out, ds_decl_stmt(p->c, (AstDecl *)parts.items[k]));
            changed |= parts.items[k] != s->as.decl;
        }
    }
    if (!changed) return;
    *body = (AstStmt **)out.items;
    *count = out.count;
}

static void do_clauses(Pass *p, AstIfConfigClause *clauses, uint32_t count);

static void do_cases(Pass *p, AstSwitchCase *cases, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        if (cases[i].directive) continue;
        if (cases[i].if_config) do_clauses(p, cases[i].if_config, cases[i].if_config_count);
        else do_stmts(p, &cases[i].stmts, &cases[i].stmt_count);
    }
}

static void do_clauses(Pass *p, AstIfConfigClause *clauses, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        if (clauses[i].cases) do_cases(p, clauses[i].cases, clauses[i].case_count);
        else do_stmts(p, &clauses[i].stmts, &clauses[i].stmt_count);
    }
}

static void leave_stmt(void *ctx, AstStmt **slot, const DsScope *scope) {
    (void)scope;
    Pass *p = (Pass *)ctx;
    AstStmt *s = *slot;
    switch (s->kind) {
        case STMT_DEFER: do_stmts(p, &s->as.block.body, &s->as.block.body_count); break;
        case STMT_IF: case STMT_GUARD:
            do_stmts(p, &s->as.if_stmt.then_body, &s->as.if_stmt.then_count);
            do_stmts(p, &s->as.if_stmt.else_body, &s->as.if_stmt.else_count);
            break;
        case STMT_SWITCH: do_cases(p, s->as.switch_stmt.cases, s->as.switch_stmt.case_count); break;
        case STMT_FOR_IN: do_stmts(p, &s->as.for_in.body, &s->as.for_in.body_count); break;
        case STMT_WHILE: do_stmts(p, &s->as.while_stmt.body, &s->as.while_stmt.body_count); break;
        case STMT_REPEAT_WHILE: do_stmts(p, &s->as.repeat_while.body, &s->as.repeat_while.body_count); break;
        case STMT_DO:
            do_stmts(p, &s->as.do_stmt.body, &s->as.do_stmt.body_count);
            for (uint32_t i = 0; i < s->as.do_stmt.catch_count; i++) {
                do_stmts(p, &s->as.do_stmt.catches[i].body, &s->as.do_stmt.catches[i].body_count);
            }
            break;
        case STMT_IF_CONFIG: do_clauses(p, s->as.if_config.clauses, s->as.if_config.clause_count); break;
        default: break;
    }
}

static void leave_expr(void *ctx, AstExpr **slot, const DsScope *scope) {
    (void)scope;
    if ((*slot)->kind == EXPR_CLOSURE) {
        do_stmts((Pass *)ctx, &(*slot)->as.closure.body, &(*slot)->as.closure.body_count);
    }
}

/* `subscript(i: Int) -> T { e }` */
static void add_getter(Pass *p, AstDecl *d) {
    if (d->kind != DECL_SUBSCRIPT || !d->as.func_decl.has_body || d->as.func_decl.accessor_count > 0 ||
        d->as.func_decl.body_count == 0) return;
    AstAccessor *get = ARENA_ALLOC(p->c->arena, AstAccessor);
    *get = (AstAccessor){ .kind = sv_from_cstr("get"), .has_body = true, .body = d->as.func_decl.body,
                          .body_count = d->as.func_decl.body_count, .body_end = d->as.func_decl.body_end };
    d->as.func_decl.accessors = get;
    d->as.func_decl.accessor_count = 1;
    d->as.func_decl.body = NULL;
    d->as.func_decl.body_count = 0;
    p->c->rewrites++;
}

static void do_accessor_bodies(Pass *p, AstAccessor *accessors, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) do_stmts(p, &accessors[i].body, &accessors[i].body_count);
}

static void leave_decl(void *ctx, AstDecl **slot, const DsScope *scope) {
    Pass *p = (Pass *)ctx;
    AstDecl *d = *slot;
    if (is_type_kind(d->kind)) {
        Site site = { .place = PLACE_MEMBER, .owner = d, .path = decl_path(p->c, d, scope) };
        do_decls(p, &d->as.type_decl.members, &d->as.type_decl.member_count, &site);
    } else if (d->kind >= DECL_FUNC && d->kind <= DECL_SUBSCRIPT) {
        if (!p->only_lazy) add_getter(p, d);
        do_stmts(p, &d->as.func_decl.body, &d->as.func_decl.body_count);
        do_accessor_bodies(p, d->as.func_decl.accessors, d->as.func_decl.accessor_count);
    } else if (d->kind == DECL_VAR) {
        for (uint32_t i = 0; i < d->as.var_decl.binding_count; i++) {
            do_accessor_bodies(p, d->as.var_decl.bindings[i].accessors, d->as.var_decl.bindings[i].accessor_count);
        }
    }
}

/* ---- Initializers ---- */

static bool is_alias(const Pass *p, StrView name) {
    for (uint32_t i = 0; i < p->aliases.count; i++) {
        if (sv_eq(((const AstDecl *)p->aliases.items[i])->as.alias_decl.name.name, name)) return true;
    }
    return false;
}

/* `extension Module.S`: the same type, perhaps, under another path. */
static bool may_be_observed(const Pass *p, StrView name) {
    for (uint32_t i = 0; i < p->observed.count; i++) {
        const Observed *o = (const Observed *)p->observed.items[i];
        if (o->path.len > 0 && sv_eq(o->type->as.type_decl.name.name, name)) return true;
    }
    return is_alias(p, name);
}

static void redirect_init(Pass *p, AstDecl *d, DsVec *props) {
    AstParam *params = d->as.func_decl.params;
    uint32_t n = d->as.func_decl.param_count;
    StrView *names = ARENA_ALLOC_N(p->c->arena, StrView, n + 1);
    for (uint32_t i = 0; i < n; i++) names[i] = params[i].name.name;
    Redirect r = { .p = p, .props = props, .instance = true };
    ds_free_names(p->c, d->as.func_decl.body, d->as.func_decl.body_count, names, n, redirect_use, &r);
}

static void redirect_inits(Pass *p, AstDecl **members, uint32_t count, DsVec *props) {
    for (uint32_t i = 0; i < count; i++) {
        AstDecl *d = members[i];
        if (d->kind == DECL_INIT || d->kind == DECL_DEINIT) redirect_init(p, d, props);
        if (d->kind != DECL_IF_CONFIG) continue;
        for (uint32_t k = 0; k < d->as.if_config.clause_count; k++) {
            redirect_inits(p, d->as.if_config.clauses[k].decls, d->as.if_config.clauses[k].decl_count, props);
        }
    }
}

static bool has_init(AstDecl *const *members, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        if (members[i]->kind == DECL_INIT) return true;
        for (uint32_t k = 0; members[i]->kind == DECL_IF_CONFIG && k < members[i]->as.if_config.clause_count; k++) {
            const AstIfConfigClause *cl = &members[i]->as.if_config.clauses[k];
            if (has_init(cl->decls, cl->decl_count)) return true;
        }
    }
    return false;
}

static void leave_type(void *ctx, AstDecl **slot, const DsScope *scope) {
    Pass *p = (Pass *)ctx;
    AstDecl *d = *slot;
    if (!is_type_kind(d->kind)) return;
    StrView path = d->kind == DECL_EXTENSION ? decl_path(p->c, d, scope) : sv_empty();
    DsVec props = {0};
    for (uint32_t i = 0; i < p->observed.count; i++) {
        Observed *o = (Observed *)p->observed.items[i];
        if (o->type == d || (path.len > 0 && sv_eq(o->path, path))) ds_push(p->c, &props, o);
    }
    if (props.count > 0) redirect_inits(p, d->as.type_decl.members, d->as.type_decl.member_count, &props);
    else if (d->kind == DECL_EXTENSION && p->observed.count > 0 && may_be_observed(p, last_name(d->as.type_decl.ext_type)) &&
             has_init(d->as.type_decl.members, d->as.type_decl.member_count)) {
        refuse(p, d->loc, "an initializer in this extension may set an observed property of the type");
    }
}

/* What is asked about the file for every property, found in one walk. */
static DsWalk note_decl(void *ctx, AstDecl **slot, const DsScope *scope) {
    (void)scope;
    Pass *p = (Pass *)ctx;
    AstDecl *d = *slot;
    if (d->kind == DECL_TYPEALIAS) ds_push(p->c, &p->aliases, d);
    if (d->kind == DECL_PROTOCOL) ds_push(p->c, &p->protocols, d);
    if (d->kind == DECL_EXTENSION) {
        Extension *e = ARENA_ALLOC(p->c->arena, Extension);
        *e = (Extension){ d, type_path(p->c, d->as.type_decl.ext_type) };
        if (e->path.len > 0) ds_push(p->c, &p->extensions, e);
    }
    return DS_GO;
}

static bool run(DsCtx *c, SourceFile *sf, bool only_lazy) {
    static const Site k_file = { .place = PLACE_FILE };
    Pass p = { .c = c, .ok = true, .sf = sf, .only_lazy = only_lazy };
    ds_walk_file(&(DsVisitor){ .ctx = &p, .decl = note_decl }, sf);
    DsVisitor v = { .ctx = &p, .leave_decl = leave_decl, .leave_stmt = leave_stmt, .leave_expr = leave_expr };
    ds_walk_file(&v, sf);
    do_decls(&p, &sf->decls, &sf->decl_count, &k_file);
    if (p.observed.count > 0) ds_walk_file(&(DsVisitor){ .ctx = &p, .leave_decl = leave_type }, sf);
    return p.ok;
}

bool ds_observers_and_lazy(DsCtx *c, SourceFile *sf) { return run(c, sf, false); }

bool ds_lazy(DsCtx *c, SourceFile *sf) { return run(c, sf, true); }
