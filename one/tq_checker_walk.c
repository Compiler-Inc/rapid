/*
 * tq_checker_walk.c: one pass over a file. For every expression it notes the parent, the body, and the local variable a
 * name means there. The checker gives variables of bodies no declaration, so the names are looked up here once more.
 */
#include "tq_checker.h"

typedef ONE_VEC(struct TqName) TqUndo;
typedef struct PendingSpan { uint32_t from, to; bool in_local_type; } PendingSpan;

typedef struct Walk {
    TqFile *f;
    Arena *arena;
    TqNames names;                  /* variables in scope; the value is NULL again where a scope has ended */
    TqUndo undo;
    ONE_VEC(PendingSpan) pending;   /* local functions (defaults + body) still open to later block bindings */
    uint32_t block_id, next_block_id;
    bool in_local_type;
    const TqPlace *place;
    TqBodyRec *rec;
    TqNode *parent;
    TqSites *sites;                 /* of what catches an error here; NULL: the function hands it on */
    bool awaited, tried, guarded;
    bool named;                     /* inside `#selector` */
} Walk;

static void walk_expr(Walk *w, const AstExpr *e, TqRole role, uint32_t index);
static void walk_stmt(Walk *w, const AstStmt *s);
static void walk_decl(Walk *w, const AstDecl *d, bool local);
static void walk_block(Walk *w, AstStmt *const *stmts, uint32_t count);
static void walk_tail(Walk *w, AstStmt *const *stmts, uint32_t count, TqRole role);
static void walk_stmt_tails(Walk *w, const AstStmt *s, TqRole role);

/* ---- Names ---- */

static void declare(Walk *w, TqVar *v) {
    struct TqName *slot = tq_name(w->arena, &w->names, v->name);
    *ONE_PUSH(w->arena, &w->undo) = *slot;
    v->hides = slot->value;
    slot->value = v;
}

static void leave(Walk *w, uint32_t mark) {
    while (w->undo.count > mark) {
        struct TqName old = w->undo.items[--w->undo.count];
        tq_name(w->arena, &w->names, old.name)->value = old.value;
    }
}

static TqVar *new_var(Walk *w, TqVarKind kind, StrView name, SrcLoc loc, bool is_let) {
    TqVar *v = ONE_NEW(w->arena, TqVar);
    v->kind = kind;
    v->name = name;
    v->loc = loc;
    v->is_let = is_let;
    v->place = w->place;
    v->block_id = w->block_id;
    return v;
}

uint32_t tq_pattern_names(const AstPattern *p) {
    if (!p) return 0;
    uint32_t n = 0;
    switch (p->kind) {
        case PAT_IDENT: return 1;
        case PAT_VALUE_BINDING: return tq_pattern_names(p->as.binding.inner);
        case PAT_TUPLE:
            for (uint32_t i = 0; i < p->as.tuple.elem_count; ++i) n += tq_pattern_names(p->as.tuple.elems[i].pat);
            return n;
        case PAT_ENUM_CASE: return tq_pattern_names(p->as.enum_case.sub_pat);
        case PAT_OPTIONAL: return tq_pattern_names(p->as.optional.inner);
        case PAT_IS: return tq_pattern_names(p->as.is_pat.sub);
        default: return 0;
    }
}

/* ---- Places ---- */

static TqPlace *new_place(Walk *w, const AstDecl *owner, uint32_t sub) {
    TqPlace *p = ONE_NEW(w->arena, TqPlace);
    p->outer = w->place;
    p->in_repeat = w->place ? w->place->in_repeat : 0;
    p->owner_ast = owner;
    p->sub = sub;
    p->in_local_type = w->in_local_type;
    p->body = p;
    return p;
}

static const TqPlace *with_handler(Walk *w, const AstStmt *handler) {
    TqPlace *p = ONE_NEW(w->arena, TqPlace);
    *p = *w->place;
    p->handler = handler;
    return p;
}

static const TqPlace *with_element(Walk *w) {
    TqPlace *p = ONE_NEW(w->arena, TqPlace);
    *p = *w->place;
    p->in_repeat = ++w->f->cx->hole_count + 1;      /* as tt_new_hole */
    return p;
}

/* The value of an `async let` runs in a task of its own, which belongs to no actor. */
static const TqPlace *with_child(Walk *w) {
    TqPlace *p = ONE_NEW(w->arena, TqPlace);
    *p = *w->place;
    p->in_child = true;
    return p;
}

typedef struct Saved {
    const TqPlace *place;
    TqBodyRec *rec;
    TqNode *parent;
    TqSites *sites;
    bool awaited, tried, guarded;
    uint32_t mark;
} Saved;

static Saved enter(Walk *w, TqPlace *place) {
    Saved s = {w->place, w->rec, w->parent, w->sites, w->awaited, w->tried, w->guarded, w->undo.count};
    w->place = place;
    w->parent = NULL;
    w->sites = NULL;
    w->awaited = w->tried = w->guarded = false;
    return s;
}

static void leave_place(Walk *w, Saved s) {
    leave(w, s.mark);
    w->place = s.place;
    w->rec = s.rec;
    w->parent = s.parent;
    w->sites = s.sites;
    w->awaited = s.awaited;
    w->tried = s.tried;
    w->guarded = s.guarded;
}

static Saved enter_body(Walk *w, TqPlace *place) {
    Saved s = enter(w, place);
    TqBodyRec *rec = ONE_NEW(w->arena, TqBodyRec);
    *ONE_PUSH(w->arena, &w->f->bodies) = rec;
    rec->place = place;
    place->rec = rec;
    rec->first = w->f->nodes.count;
    rec->first_pattern = w->f->patterns.count;
    rec->first_loop = w->f->loops.count;
    rec->line_from = UINT32_MAX;
    w->rec = rec;
    return s;
}

static void leave_body(Walk *w, Saved s) {
    TqBodyRec *rec = w->rec;
    rec->last = w->f->nodes.count;
    rec->last_pattern = w->f->patterns.count;
    rec->last_loop = w->f->loops.count;
    if (s.rec) {
        if (rec->line_from < s.rec->line_from) s.rec->line_from = rec->line_from;
        if (rec->line_to > s.rec->line_to) s.rec->line_to = rec->line_to;
    }
    leave_place(w, s);
}

static void note_line(Walk *w, SrcLoc loc) {
    if (!w->rec || !loc.line) return;
    if (loc.line < w->rec->line_from) w->rec->line_from = loc.line;
    if (loc.line > w->rec->line_to) w->rec->line_to = loc.line;
}

/* ---- Errors: who catches them ---- */

static TqSites *new_sites(Walk *w, const void *key) {
    TqSites *s = ONE_NEW(w->arena, TqSites);
    tq_map_put(w->arena, &w->f->sites, key, s);
    return s;
}

bool tq_may_throw(const AstExpr *e) {
    switch (e->kind) {
        case EXPR_CALL: case EXPR_SUBSCRIPT: case EXPR_BINARY: case EXPR_PREFIX: case EXPR_POSTFIX: case EXPR_ASSIGN:
        case EXPR_MEMBER: case EXPR_IDENT: return true;
        default: return false;
    }
}

/* Uses that can throw. Inside an `async let` they need no `try`. */
static void note_site(Walk *w, TqNode *n) {
    if (!w->sites || w->guarded || w->named || !(w->tried || w->sites->without_try)) return;
    if (tq_may_throw(n->expr)) *ONE_PUSH(w->arena, &w->sites->uses) = n;
}

/* ---- Types: only where they stand matters ---- */

static void note_type(Walk *w, const AstType *t) {
    if (t && w->place) tq_map_put(w->arena, &w->f->by_type, t, (void *)(uintptr_t)w->place);
}

static void note_types(Walk *w, AstType *const *types, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) note_type(w, types[i]);
}

/* ---- Patterns ---- */

/* Behind `let` the parser reads many patterns as expressions: names, `x as T`, `x?`, tuples and `E.failed(x)`. Declares
 * their names; false if there is something to compare with. */
static bool declare_names(Walk *w, const AstExpr *e, const TqVar *like, uint32_t *number) {
    switch (e->kind) {
        case EXPR_WILDCARD: return true;
        case EXPR_IDENT: {
            TqVar *v = new_var(w, like->kind, e->as.ident.name, e->loc, like->is_let);
            v->written = e;
            v->sub = (*number)++;
            declare(w, v);
            return true;
        }
        case EXPR_CAST: return sv_eq_cstr(e->as.cast.op, "as") && declare_names(w, e->as.cast.expr, like, number);
        case EXPR_OPTIONAL_CHAIN: return declare_names(w, e->as.unary.inner, like, number);
        case EXPR_TUPLE: {
            bool all = true;
            for (uint32_t i = 0; i < e->as.tuple.elem_count; ++i)
                all &= declare_names(w, e->as.tuple.elems[i].value, like, number);
            return all;
        }
        case EXPR_CALL:
            for (uint32_t i = 0; i < e->as.call.arg_count; ++i)
                declare_names(w, e->as.call.args[i].value, like, number);
            return false;           /* the case it names is not asked for here */
        default: return false;
    }
}

/* The comparison that the checker made of an expression pattern. False if the expression has to be looked at itself. */
static bool walk_match(Walk *w, TqPatternRec *rec, const AstExpr *e) {
    const TcContext *tc = w->f->mod->tc;
    const AstExpr *value = e ? tq_strip(e) : NULL, *match = value ? tc_pattern_match(tc, value) : NULL;
    if (!value) return true;
    if (!match) {
        /* These are shapes, which nobody asks for an expression. */
        const TcDeclRef *d = tc_expr_decl(tc, value);
        if (value->kind == EXPR_NIL || value->kind == EXPR_BOOL) return true;
        if (d && d->kind == TC_REF_CASE) walk_expr(w, e, TQ_ROLE_PLAIN, 0);
        return d && d->kind == TC_REF_CASE;
    }
    const AstExpr *matched = match->as.op_expr.rhs;
    const uint32_t mark = w->undo.count, at = w->f->nodes.count;
    TqVar *v = new_var(w, TQ_VAR_MATCHED, matched->as.ident.name, matched->loc, true);
    v->written = matched;
    declare(w, v);
    walk_expr(w, match, TQ_ROLE_PLAIN, 0);
    leave(w, mark);
    rec->match = w->f->nodes.items[at];
    return true;
}

/* `like` has what all names of the pattern share. `binding`: it stands behind `let`, so bare names are new ones. */
static void walk_pattern(Walk *w, const AstPattern *p, TqVar *like, bool binding, uint32_t *number) {
    if (!p) return;
    TqPatternRec *rec = ONE_NEW(w->arena, TqPatternRec);
    rec->pattern = p;
    rec->place = w->place;
    *ONE_PUSH(w->arena, &w->f->patterns) = rec;
    tq_map_put(w->arena, &w->f->by_pattern, p, rec);
    note_line(w, p->loc);
    switch (p->kind) {
        case PAT_IDENT: {
            TqVar *v = new_var(w, like->kind, p->as.ident.name, p->loc, like->is_let);
            v->decl = like->decl;
            v->binding = like->binding;
            v->binding_index = like->binding_index;
            v->pattern = p;
            v->unwraps = like->unwraps;
            v->whole = like->whole;
            v->outer = like->outer;
            v->is_element = like->is_element;
            v->loop = like->loop;
            v->sub = (*number)++;
            rec->var = v;
            declare(w, v);
            break;
        }
        case PAT_VALUE_BINDING: {
            TqVar inner = *like;
            inner.is_let = !p->as.binding.is_var;
            walk_pattern(w, p->as.binding.inner, &inner, true, number);
            break;
        }
        case PAT_TUPLE:
            for (uint32_t i = 0; i < p->as.tuple.elem_count; ++i)
                walk_pattern(w, p->as.tuple.elems[i].pat, like, binding, number);
            break;
        case PAT_ENUM_CASE:
            note_type(w, p->as.enum_case.type);
            (void)walk_match(w, rec, tc_pattern_value(w->f->mod->tc, p));
            if (rec->match) break;                      /* its parts are arguments of the value */
            walk_pattern(w, p->as.enum_case.sub_pat, like, binding, number);
            break;
        case PAT_OPTIONAL: walk_pattern(w, p->as.optional.inner, like, binding, number); break;
        case PAT_IS:
            note_type(w, p->as.is_pat.type);
            walk_pattern(w, p->as.is_pat.sub, like, binding, number);
            break;
        case PAT_EXPR: {
            const AstExpr *e = p->as.expr_pat.expr;
            rec->binds = binding && e && declare_names(w, e, like, number);
            if (rec->binds && e->kind == EXPR_IDENT) rec->var = tq_name_get(&w->names, e->as.ident.name);
            if (rec->binds || !walk_match(w, rec, e)) walk_expr(w, e, rec->binds ? TQ_ROLE_PLAIN : TQ_ROLE_UNKNOWN, 0);
            break;
        }
        default: break;
    }
}

static void walk_names(Walk *w, const AstPattern *p, bool is_let) {
    TqVar like = {.kind = TQ_VAR_PATTERN, .is_let = is_let};
    uint32_t number = 0;
    walk_pattern(w, p, &like, false, &number);
}

/* What a result builder made of a body stands for it. */
static void made_body(const Walk *w, AstStmt *const **body, uint32_t *count, const void *owner) {
    (void)tc_built_body(w->f->mod->tc, tc_body_key(*body, *count, owner), body, count, NULL);
}

/* ---- Expressions ---- */

static void walk_args(Walk *w, const AstCallArg *args, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) walk_expr(w, args[i].value, TQ_ROLE_ARG, i);
}

static void walk_closure(Walk *w, const AstExpr *e) {
    TqVars *vars = ONE_NEW(w->arena, TqVars);
    tq_map_put(w->arena, &w->f->closure_vars, e, vars);
    TqVar **captured = ONE_NEW_N(w->arena, TqVar *, e->as.closure.capture_count);
    for (uint32_t i = 0; i < e->as.closure.capture_count; ++i) {
        const AstCaptureItem *item = &e->as.closure.captures[i];
        walk_expr(w, item->init, TQ_ROLE_PLAIN, 0);
        captured[i] = new_var(w, TQ_VAR_CAPTURE, item->name.name, item->name.loc, !(item->mods & MOD_WEAK));
        captured[i]->closure = e;
        captured[i]->capture = item;
        captured[i]->sub = i;
        captured[i]->outer = tq_name_get(&w->names, item->name.name);
        *ONE_PUSH(w->arena, &vars->captures) = captured[i];
    }
    TqPlace *place = new_place(w, NULL, 0);
    place->closure = e;
    vars->place = place;
    Saved saved = enter(w, place);
    w->sites = new_sites(w, e);
    note_type(w, e->as.closure.ret_type);
    note_type(w, e->as.closure.throws_type);
    for (uint32_t i = 0; i < e->as.closure.capture_count; ++i) {
        captured[i]->place = place;
        declare(w, captured[i]);
    }
    for (uint32_t i = 0; i < e->as.closure.param_count; ++i) {
        const AstClosureParam *p = &e->as.closure.params[i];
        const AstIdent *name = p->second_name.name.len ? &p->second_name : &p->first_name;
        note_type(w, p->type);
        TqVar *v = new_var(w, TQ_VAR_CLOSURE_PARAM, name->name, name->loc, true);
        v->closure = e;
        v->sub = i;
        *ONE_PUSH(w->arena, &vars->params) = v;
        declare(w, v);
    }
    AstStmt *const *body = e->as.closure.body;
    uint32_t count = e->as.closure.body_count;
    made_body(w, &body, &count, e);
    if (count == 1) walk_stmt_tails(w, body[0], TQ_ROLE_RESULT);
    else walk_block(w, body, count);
    leave_place(w, saved);
}

/* `$0` belongs to the closure right around it, which has no written parameters. */
static TqVar *numbered_param(Walk *w, const AstExpr *e) {
    StrView name = e->as.ident.name;
    if (name.len < 2 || name.ptr[0] != '$') return NULL;
    uint64_t number = 0;
    for (uint32_t i = 1; i < name.len; ++i) {
        if (name.ptr[i] < '0' || name.ptr[i] > '9' || number > UINT16_MAX) return NULL;
        number = number * 10 + (uint64_t)(name.ptr[i] - '0');
    }
    const AstExpr *closure = w->place->closure;
    TqVars *vars = closure ? tq_map_get(&w->f->closure_vars, closure) : NULL;
    if (!vars || closure->as.closure.param_count) return NULL;
    while (vars->params.count <= number) {
        TqVar *v = new_var(w, TQ_VAR_CLOSURE_PARAM, name, e->loc, true);
        v->place = w->place->body;
        v->closure = closure;
        v->sub = vars->params.count;
        if (v->sub != number) v->name = sv_from_cstr(one_printf(w->arena, "$%u", v->sub));
        *ONE_PUSH(w->arena, &vars->params) = v;
    }
    return vars->params.items[number];
}

static TqNode *make_node(Walk *w, const AstExpr *e, TqRole role, uint32_t index) {
    TqNode *n = ONE_NEW(w->arena, TqNode);
    n->expr = e;
    n->parent = w->parent;
    n->place = w->place;
    n->role = role;
    n->index = index;
    n->awaited = w->awaited;
    n->tried = w->tried || (w->sites && w->sites->without_try);
    n->guarded_try = w->guarded;
    n->only_named = w->named;
    n->number = w->f->nodes.count;
    *ONE_PUSH(w->arena, &w->f->nodes) = n;
    tq_map_put(w->arena, &w->f->by_expr, e, n);
    note_line(w, e->loc);
    return n;
}

static TqNode *add_node(Walk *w, const AstExpr *e, TqRole role, uint32_t index) {
    TqNode *n = make_node(w, e, role, index);
    note_site(w, n);
    return n;
}

static void walk_binding_init(Walk *w, const AstExpr *init, const AstDecl *decl, const AstType *type) {
    if (!init) return;
    uint32_t at = w->f->nodes.count;
    walk_expr(w, init, TQ_ROLE_BINDING, 0);
    TqNode *n = w->f->nodes.items[at];
    n->binding_decl = decl;
    n->annotation = type;
}

/* A subscript that has no base of its own in the source: in a key path, or found by dynamicMember. */
static TqNode *walk_made(Walk *w, const AstExpr *use, uint32_t index, TqNode *stands_for) {
    TqNode *n = make_node(w, use, TQ_ROLE_UNKNOWN, index), *around = w->parent;
    n->stands_for = stands_for;
    w->parent = n;
    walk_args(w, use->as.call.args, use->as.call.arg_count);
    w->parent = around;
    n->end = w->f->nodes.count;
    return n;
}

static void walk_key_path(Walk *w, const AstExpr *e) {
    note_type(w, e->as.keypath.root_type);
    for (uint32_t i = 0; i < e->as.keypath.comp_count; ++i) {
        const AstKeyPathComp *c = &e->as.keypath.comps[i];
        note_types(w, c->type_args, c->type_arg_count);
        const TcKeyPathComponent *found = tc_keypath_component_decl(w->f->mod->tc, e, i);
        const AstExpr *use = found ? found->made : NULL;
        if (!use && c->kind != KEYPATH_SUBSCRIPT) continue;
        if (!use) {
            AstExpr *plain = ONE_NEW(w->arena, AstExpr);
            *plain = (AstExpr){.kind = EXPR_SUBSCRIPT, .loc = c->loc};
            plain->as.call.args = c->args;
            plain->as.call.arg_count = c->arg_count;
            use = plain;
        }
        tq_map_put(w->arena, &w->f->by_expr, c, walk_made(w, use, i, NULL));
    }
}

static void walk_children(Walk *w, const AstExpr *e) {
    switch (e->kind) {
        case EXPR_STRING_INTERP:
            if (tc_replaced(w->f->mod->tc, e, NULL)) {
                walk_expr(w, tc_replaced(w->f->mod->tc, e, NULL), TQ_ROLE_BRANCH, 0);
                break;
            }
            for (uint32_t i = 0; i < e->as.interp.part_count; ++i)
                walk_expr(w, e->as.interp.parts[i], TQ_ROLE_UNKNOWN, i);
            break;
        case EXPR_MEMBER: {
            const AstExpr *made = tc_replaced(w->f->mod->tc, e, NULL);
            walk_expr(w, e->as.member.base, TQ_ROLE_PLAIN, 0);
            if (made) walk_made(w, made, 0, w->parent);
            break;
        }
        case EXPR_OPTIONAL_CHAIN: case EXPR_FORCE_UNWRAP: case EXPR_UNSAFE: case EXPR_CONSUME: case EXPR_COPY:
        case EXPR_EACH: case EXPR_INOUT:
            walk_expr(w, e->as.unary.inner, TQ_ROLE_PLAIN, 0);
            break;
        case EXPR_REPEAT: {
            const TqPlace *place = w->place;
            if (place) w->place = with_element(w);
            walk_expr(w, e->as.unary.inner, TQ_ROLE_PLAIN, 0);
            w->place = place;
            break;
        }
        case EXPR_AWAIT: {
            bool was = w->awaited;
            w->awaited = true;
            walk_expr(w, e->as.unary.inner, TQ_ROLE_PLAIN, 0);
            w->awaited = was;
            break;
        }
        case EXPR_TRY: {
            bool tried = w->tried, guarded = w->guarded;
            /* `try?` and `try!` keep every error inside, also that of a plain `try` in them. */
            w->tried = !e->as.try_expr.qualifier.len;
            w->guarded = guarded || !w->tried;
            walk_expr(w, e->as.try_expr.expr, TQ_ROLE_PLAIN, 0);
            w->tried = tried;
            w->guarded = guarded;
            break;
        }
        case EXPR_CALL: case EXPR_SUBSCRIPT:
            walk_expr(w, e->as.call.callee, TQ_ROLE_PLAIN, 0);
            if (e->kind == EXPR_SUBSCRIPT && tc_replaced(w->f->mod->tc, e, NULL)) {
                walk_made(w, tc_replaced(w->f->mod->tc, e, NULL), 0, w->parent);       /* the arguments stand in its key path */
                break;
            }
            walk_args(w, e->as.call.args, e->as.call.arg_count);
            for (uint32_t i = 0; i < e->as.call.trailer_count; ++i)
                walk_expr(w, e->as.call.trailers[i].closure, TQ_ROLE_ARG, e->as.call.arg_count + i);
            break;
        case EXPR_SPECIALIZE:
            walk_expr(w, e->as.specialize.base, TQ_ROLE_PLAIN, 0);
            note_types(w, e->as.specialize.type_args, e->as.specialize.type_arg_count);
            break;
        case EXPR_PREFIX: case EXPR_POSTFIX: {
            const AstExpr *operand = e->as.op_expr.lhs ? e->as.op_expr.lhs : e->as.op_expr.rhs;
            walk_expr(w, operand, TQ_ROLE_ARG, 0);
            break;
        }
        case EXPR_ASSIGN:
            if (sv_eq_cstr(e->as.op_expr.op, "=")) {
                walk_expr(w, e->as.op_expr.lhs, TQ_ROLE_PLAIN, 0);
                walk_expr(w, e->as.op_expr.rhs, TQ_ROLE_ASSIGNED, 0);
                break;
            }
            walk_expr(w, e->as.op_expr.lhs, TQ_ROLE_ARG, 0);
            walk_expr(w, e->as.op_expr.rhs, TQ_ROLE_ARG, 1);
            break;
        case EXPR_BINARY:
            walk_expr(w, e->as.op_expr.lhs, TQ_ROLE_ARG, 0);
            walk_expr(w, e->as.op_expr.rhs, TQ_ROLE_ARG, 1);
            break;
        case EXPR_TERNARY:
            walk_expr(w, e->as.ternary.cond, TQ_ROLE_BOOL, 0);
            walk_expr(w, e->as.ternary.then_expr, TQ_ROLE_BRANCH, 0);
            walk_expr(w, e->as.ternary.else_expr, TQ_ROLE_BRANCH, 1);
            break;
        case EXPR_CAST:
            note_type(w, e->as.cast.type);
            walk_expr(w, e->as.cast.expr, TQ_ROLE_CAST, 0);
            break;
        case EXPR_CLOSURE: walk_closure(w, e); break;
        case EXPR_TUPLE:
            for (uint32_t i = 0; i < e->as.tuple.elem_count; ++i)
                walk_expr(w, e->as.tuple.elems[i].value, TQ_ROLE_TUPLE, i);
            break;
        case EXPR_ARRAY:
            for (uint32_t i = 0; i < e->as.array.elem_count; ++i)
                walk_expr(w, e->as.array.elems[i], TQ_ROLE_ELEMENT, i);
            break;
        case EXPR_DICT:
            for (uint32_t i = 0; i < e->as.dict.elem_count; ++i) {
                walk_expr(w, e->as.dict.elems[i].key, TQ_ROLE_KEY, i);
                walk_expr(w, e->as.dict.elems[i].value, TQ_ROLE_VALUE, i);
            }
            break;
        case EXPR_KEYPATH: walk_key_path(w, e); break;
        case EXPR_POUND_EXPR:
            if (ast_is_expanded(e) || (ast_is_object_literal(e) && tc_replaced(w->f->mod->tc, e, NULL))) {
                if (tc_replaced(w->f->mod->tc, e, NULL)) walk_expr(w, tc_replaced(w->f->mod->tc, e, NULL), TQ_ROLE_BRANCH, 0);
                break;
            }
            w->named = tq_is_selector(e);
            for (uint32_t i = 0; i < e->as.pound.arg_count; ++i)
                walk_expr(w, e->as.pound.args[i].value, TQ_ROLE_UNKNOWN, i);
            w->named = false;
            for (uint32_t i = 0; i < e->as.pound.trailer_count; ++i)
                walk_expr(w, e->as.pound.trailers[i].closure, TQ_ROLE_UNKNOWN, i);
            break;
        case EXPR_IF: case EXPR_SWITCH: case EXPR_DO: walk_stmt_tails(w, e->as.stmt_expr.stmt, TQ_ROLE_BRANCH); break;
        case EXPR_IF_CONFIG: walk_expr(w, e->as.if_config.base, TQ_ROLE_UNKNOWN, 0); break;
        case EXPR_TYPE: note_type(w, e->as.type_expr.type); break;
        default: break;
    }
}

/* Is that local the `self` around it once more? `[self]` and `[weak self]` are, and what unwraps one of those. */
static bool is_self_again(const Walk *w, const TqVar *v) {
    while (v) {
        const AstExpr *from = v->kind == TQ_VAR_CAPTURE ? v->capture->init : v->kind == TQ_VAR_PATTERN ? v->unwraps : NULL;
        if (from && tq_strip(from)->kind != EXPR_SELF) return false;
        if (!from && v->kind != TQ_VAR_CAPTURE && !v->outer) return false;
        v = from ? tq_node(w->f, tq_strip(from))->self_var : v->outer;
    }
    return true;
}

/* Language mode 5: in a closure inside the one that unwraps its weak `self`, stock wants the base also behind `[self]`. */
static bool is_unwrapped_outside(const TqVar *v, const TqPlace *place) {
    for (; v; v = v->outer)
        if (v->kind == TQ_VAR_PATTERN && v->place && v->place->closure && v->place->closure != place->closure) return true;
    return false;
}

/* A member without a written base belongs to the `self` of the member around it, also where a local has that name: only
 * a closure that captures `self` has one of its own. Behind a capture, an `if let` or a `for` of something else stock wants the
 * base to be written (measured in both language modes). */
static void note_implicit_self(const Walk *w, TqNode *n) {
    TqVar *v = tq_name_get(&w->names, sv_from_cstr("self"));
    const TqPlace *place = w->place;
    while (place && !place->closure && place->outer) place = place->outer;
    if (!v || !place || !place->closure) return;
    if (is_self_again(w, v)) {
        n->other_self = w->f->cx->options->language_mode < 6 && is_unwrapped_outside(v, place);
        n->self_var = v;
        return;
    }
    for (; v; v = v->hides)
        n->other_self |= v->kind == TQ_VAR_CAPTURE || v->is_element || (v->kind == TQ_VAR_PATTERN && (v->unwraps || v->outer));
}

static void walk_expr(Walk *w, const AstExpr *e, TqRole role, uint32_t index) {
    if (!e) return;
    if (tq_is_labelled_name(e)) {                       /* `f(a:)` is the same as the f that it names */
        const uint32_t at = w->f->nodes.count;
        walk_expr(w, e->as.call.callee, role, index);
        tq_map_put(w->arena, &w->f->by_expr, e, w->f->nodes.items[at]);
        return;
    }
    TqNode *n = add_node(w, e, role, index);
    if (e->kind == EXPR_IDENT) note_implicit_self(w, n);
    else if (e->kind == EXPR_SELF || e->kind == EXPR_SUPER) n->self_var = tq_name_get(&w->names, sv_from_cstr("self"));
    if (e->kind == EXPR_IDENT) {
        n->var = numbered_param(w, e);
        if (!n->var) n->var = tq_name_get(&w->names, e->as.ident.name);
    } else if (e->kind == EXPR_SELF) {
        n->var = n->self_var;
    }
    TqNode *parent = w->parent;
    w->parent = n;
    walk_children(w, e);
    w->parent = parent;
    n->end = w->f->nodes.count;
}

/* ---- Statements ---- */

static void walk_conditions(Walk *w, const AstCondition *conds, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) {
        const AstCondition *c = &conds[i];
        note_type(w, c->type);
        if (c->kind == COND_EXPR) {
            walk_expr(w, c->expr, TQ_ROLE_BOOL, 0);
            continue;
        }
        if (c->kind == COND_AVAILABILITY) continue;
        const uint32_t at = w->f->nodes.count;
        const bool typed = c->kind == COND_BINDING && c->type;
        walk_expr(w, c->expr, typed ? TQ_ROLE_UNWRAPPED : TQ_ROLE_PLAIN, 0);
        if (typed && c->expr) w->f->nodes.items[at]->annotation = c->type;
        TqVar like = {.kind = TQ_VAR_PATTERN, .is_let = !c->is_var};
        if (c->kind == COND_BINDING && !c->type) {
            const AstPattern *p = c->pattern;
            while (p && p->kind == PAT_VALUE_BINDING) p = p->as.binding.inner;
            like.unwraps = c->expr;
            like.whole = p;
            TqNode *value = c->expr && p && p->kind != PAT_IDENT ? tq_node(w->f, c->expr) : NULL;
            if (value) value->taken_apart = true;
            if (!c->expr && p && p->kind == PAT_IDENT) like.outer = tq_name_get(&w->names, p->as.ident.name);
        }
        uint32_t number = 0;
        walk_pattern(w, c->pattern, &like, c->kind == COND_BINDING, &number);
    }
}

/* As in the checker, names free in a local function (body or defaults) can refer to later ordinary
 * `let`/`var` bindings of enclosing blocks, innermost block first. Never replace a binding already visible
 * where the name stood, and never bind to later `guard` pattern variables (`TQ_VAR_PATTERN`). */
static void finish_locals(Walk *w, uint32_t undo_mark, uint32_t pending_from, uint32_t block_id) {
    if (w->pending.count <= pending_from || w->undo.count <= undo_mark) return;
    bool has_binding = false;
    for (uint32_t u = undo_mark; u < w->undo.count; ++u) {
        TqVar *v = tq_name_get(&w->names, w->undo.items[u].name);
        if (v && v->kind == TQ_VAR_BINDING && v->block_id == block_id) { has_binding = true; break; }
    }
    if (!has_binding) return;
    for (uint32_t s = pending_from; s < w->pending.count; ++s) {
        const PendingSpan span = w->pending.items[s];
        for (uint32_t i = span.from; i < span.to; ++i) {
            TqNode *n = w->f->nodes.items[i];
            if (n->expr->kind != EXPR_IDENT || n->var) continue;
            if (n->place && n->place->in_local_type != span.in_local_type) continue;
            TqVar *v = tq_name_get(&w->names, n->expr->as.ident.name);
            if (v && v->kind == TQ_VAR_BINDING && v->block_id == block_id) n->var = v;
        }
    }
}

static void walk_block(Walk *w, AstStmt *const *stmts, uint32_t count) {
    uint32_t mark = w->undo.count, pending = w->pending.count, prev_block = w->block_id;
    w->block_id = ++w->next_block_id;
    for (uint32_t i = 0; i < count; ++i) walk_stmt(w, stmts[i]);
    finish_locals(w, mark, pending, w->block_id);
    leave(w, mark);
    w->block_id = prev_block;
}

/* A block whose last expression is a value of the `if` or `switch` around it, or of the function. */
static void walk_tail(Walk *w, AstStmt *const *stmts, uint32_t count, TqRole role) {
    uint32_t mark = w->undo.count, pending = w->pending.count, prev_block = w->block_id;
    w->block_id = ++w->next_block_id;
    for (uint32_t i = 0; i + 1 < count; ++i) walk_stmt(w, stmts[i]);
    if (count) walk_stmt_tails(w, stmts[count - 1], role);
    finish_locals(w, mark, pending, w->block_id);
    leave(w, mark);
    w->block_id = prev_block;
}

/* PLAIN: the values are not used. */
static void walk_if(Walk *w, const AstStmt *s, TqRole role) {
    uint32_t mark = w->undo.count;
    walk_conditions(w, s->as.if_stmt.conds, s->as.if_stmt.cond_count);
    walk_tail(w, s->as.if_stmt.then_body, s->as.if_stmt.then_count, role);
    leave(w, mark);
    if (s->as.if_stmt.else_if) walk_stmt_tails(w, s->as.if_stmt.else_if, role);
    walk_tail(w, s->as.if_stmt.else_body, s->as.if_stmt.else_count, role);
}

/* A function payload gets its isolation and sendability from the expression being matched, as in an optional binding. */
static void switch_binding(TqFile *f, const AstPattern *p, const AstExpr *subject) {
    while (p && p->kind == PAT_VALUE_BINDING) p = p->as.binding.inner;
    if (!p || !subject) return;
    if (p->kind == PAT_TUPLE && subject->kind == EXPR_TUPLE &&
        p->as.tuple.elem_count == subject->as.tuple.elem_count) {
        for (uint32_t i = 0; i < p->as.tuple.elem_count; ++i)
            switch_binding(f, p->as.tuple.elems[i].pat, subject->as.tuple.elems[i].value);
        return;
    }
    if (p->kind != PAT_OPTIONAL && !(p->kind == PAT_ENUM_CASE && sv_eq_cstr(p->as.enum_case.case_name.name, "some"))) return;
    const TcType *type = tc_pattern_type(f->mod->tc, p);
    if (!type || type->kind != TC_TY_OPTIONAL || !tq_has_function(f, type)) return;
    p = p->kind == PAT_OPTIONAL ? p->as.optional.inner : p->as.enum_case.sub_pat;
    while (p && (p->kind == PAT_VALUE_BINDING || (p->kind == PAT_TUPLE && p->as.tuple.elem_count == 1)))
        p = p->kind == PAT_VALUE_BINDING ? p->as.binding.inner : p->as.tuple.elems[0].pat;
    TqPatternRec *rec = p ? tq_map_get(&f->by_pattern, p) : NULL;
    if (rec && rec->var) rec->var->unwraps = subject;
}

static void walk_switch(Walk *w, const AstStmt *s, TqRole role) {
    walk_expr(w, s->as.switch_stmt.subject, TQ_ROLE_PLAIN, 0);
    for (uint32_t i = 0; i < s->as.switch_stmt.case_count; ++i) {
        const AstSwitchCase *c = &s->as.switch_stmt.cases[i];
        if (c->if_config || c->directive) continue;
        uint32_t mark = w->undo.count;
        for (uint32_t k = 0; k < c->pattern_count; ++k) {
            walk_names(w, c->patterns[k], true);
            switch_binding(w->f, c->patterns[k], s->as.switch_stmt.subject);
            if (c->where_clauses) walk_expr(w, c->where_clauses[k], TQ_ROLE_BOOL, 0);
        }
        walk_tail(w, c->stmts, c->stmt_count, role);
        leave(w, mark);
    }
}

static bool catches_all(const AstCatchClause *c) {
    if (!c->pattern_count) return true;
    for (uint32_t i = 0; i < c->pattern_count; ++i) {
        if (c->where_clauses && c->where_clauses[i]) continue;
        const AstPattern *p = c->patterns[i];
        while (p && (p->kind == PAT_VALUE_BINDING ||
                     (p->kind == PAT_TUPLE && p->as.tuple.elem_count == 1 && !p->as.tuple.elems[0].label.len)))
            p = p->kind == PAT_TUPLE ? p->as.tuple.elems[0].pat : p->as.binding.inner;
        if (!p || p->kind == PAT_IDENT || p->kind == PAT_WILDCARD) return true;
    }
    return false;
}

static void walk_do(Walk *w, const AstStmt *s, TqRole role) {
    const TqPlace *place = w->place;
    TqSites *outer = w->sites;
    note_type(w, s->as.do_stmt.throws_type);
    if (s->as.do_stmt.catch_count) w->place = with_handler(w, s);
    if (s->as.do_stmt.catch_count || s->as.do_stmt.throws_type) {
        bool all = false;
        for (uint32_t i = 0; i < s->as.do_stmt.catch_count; ++i) all |= catches_all(&s->as.do_stmt.catches[i]);
        if (!all && outer) *ONE_PUSH(w->arena, &outer->inner) = s;
        w->sites = new_sites(w, s);
    }
    walk_tail(w, s->as.do_stmt.body, s->as.do_stmt.body_count, role);
    w->place = place;
    w->sites = outer;
    for (uint32_t i = 0; i < s->as.do_stmt.catch_count; ++i) {
        const AstCatchClause *c = &s->as.do_stmt.catches[i];
        uint32_t mark = w->undo.count;
        TqVar *error = new_var(w, TQ_VAR_IMPLICIT, sv_from_cstr("error"), c->loc, true);
        error->caught = s;
        if (!c->pattern_count || !c->patterns[0]) declare(w, error);     /* `catch where ...` has no pattern */
        for (uint32_t k = 0; k < c->pattern_count; ++k) {
            walk_names(w, c->patterns[k], true);
            if (c->where_clauses) walk_expr(w, c->where_clauses[k], TQ_ROLE_BOOL, 0);
        }
        walk_tail(w, c->body, c->body_count, role);
        leave(w, mark);
    }
}

/* The calls that a loop makes: makeIterator and next. */
static void note_loop(Walk *w, const AstStmt *s) {
    TqLoopRec *rec = ONE_NEW(w->arena, TqLoopRec);
    rec->stmt = s;
    rec->place = w->place;
    *ONE_PUSH(w->arena, &w->f->loops) = rec;
    tq_map_put(w->arena, &w->f->by_loop, s, rec);
    if (s->as.for_in.is_try && w->sites) *ONE_PUSH(w->arena, &w->sites->inner) = s;
}

static void walk_for(Walk *w, const AstStmt *s) {
    const TqPlace *around = w->place;
    const AstExpr *sequence = s->as.for_in.sequence;
    const bool pack = sequence->kind == EXPR_REPEAT;
    if (!pack) note_loop(w, s);
    note_type(w, s->as.for_in.type);
    walk_expr(w, sequence, s->as.for_in.type && sequence->kind == EXPR_ARRAY ? TQ_ROLE_UNKNOWN : TQ_ROLE_PLAIN, 0);
    uint32_t mark = w->undo.count;
    if (pack) {                          /* each round has the element that the pattern of the expansion has */
        const TqNode *each = tq_node(w->f, sequence->as.unary.inner);
        if (each && each->place) w->place = each->place;
    }
    uint32_t number = 0;
    walk_pattern(w, s->as.for_in.pattern, &(TqVar){.kind = TQ_VAR_PATTERN, .is_let = true, .is_element = true, .loop = s}, false, &number);
    walk_expr(w, s->as.for_in.where_expr, TQ_ROLE_BOOL, 0);
    walk_block(w, s->as.for_in.body, s->as.for_in.body_count);
    w->place = around;
    leave(w, mark);
}

static void walk_stmt_tails(Walk *w, const AstStmt *s, TqRole role) {
    if (!s) return;
    if (s->kind != STMT_EXPR && s->kind != STMT_IF && s->kind != STMT_SWITCH && s->kind != STMT_DO) {
        walk_stmt(w, s);
        return;
    }
    note_line(w, s->loc);
    tq_map_put(w->arena, &w->f->by_stmt, s, (void *)(uintptr_t)w->place);
    switch (s->kind) {
        case STMT_EXPR: walk_expr(w, s->as.expr, role, 0); break;
        case STMT_IF: walk_if(w, s, role); break;
        case STMT_SWITCH: walk_switch(w, s, role); break;
        default: walk_do(w, s, role); break;
    }
}

static void walk_stmt(Walk *w, const AstStmt *s) {
    if (!s) return;
    note_line(w, s->loc);
    TqNode *parent = w->parent;
    w->parent = NULL;
    tq_map_put(w->arena, &w->f->by_stmt, s, (void *)(uintptr_t)w->place);
    switch (s->kind) {
        case STMT_DECL: walk_decl(w, s->as.decl, true); break;
        case STMT_RETURN: walk_expr(w, s->as.expr, TQ_ROLE_RESULT, 1); break;
        case STMT_THROW:
            if (w->sites) w->sites->throws = true;
            walk_expr(w, s->as.expr, TQ_ROLE_THROWN, 0);
            break;
        case STMT_DEFER: walk_block(w, s->as.block.body, s->as.block.body_count); break;
        case STMT_GUARD:
            /* The names are visible after the statement, not in its `else`. */
            walk_block(w, s->as.if_stmt.else_body, s->as.if_stmt.else_count);
            walk_block(w, s->as.if_stmt.then_body, s->as.if_stmt.then_count);
            walk_conditions(w, s->as.if_stmt.conds, s->as.if_stmt.cond_count);
            break;
        case STMT_FOR_IN: walk_for(w, s); break;
        case STMT_WHILE: {
            uint32_t mark = w->undo.count;
            walk_conditions(w, s->as.while_stmt.conds, s->as.while_stmt.cond_count);
            walk_block(w, s->as.while_stmt.body, s->as.while_stmt.body_count);
            leave(w, mark);
            break;
        }
        case STMT_REPEAT_WHILE:
            walk_block(w, s->as.repeat_while.body, s->as.repeat_while.body_count);
            walk_expr(w, s->as.repeat_while.cond, TQ_ROLE_BOOL, 0);
            break;
        case STMT_LABELED: walk_stmt(w, s->as.labeled.stmt); break;
        case STMT_EXPR: case STMT_IF: case STMT_SWITCH: case STMT_DO: walk_stmt_tails(w, s, TQ_ROLE_PLAIN); break;
        default: break;
    }
    w->parent = parent;
}

/* ---- Declarations ---- */

static void declare_params(Walk *w, const AstDecl *d, const AstParam *params, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) {
        TqVar *v = new_var(w, TQ_VAR_PARAM, params[i].name.name, params[i].name.loc, true);
        v->decl = d;
        v->sub = i;
        declare(w, v);
    }
}

static void walk_defaults(Walk *w, const AstDecl *d, uint32_t sub, const AstParam *params, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) {
        if (!params[i].default_val) continue;
        TqPlace *place = new_place(w, d, sub);
        place->is_default = true;
        place->param = i;
        Saved s = enter_body(w, place);
        walk_binding_init(w, params[i].default_val, NULL, params[i].type);
        leave_body(w, s);
    }
}

static void walk_accessors(Walk *w, const AstDecl *d, uint32_t sub, const AstAccessor *accessors, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) {
        const AstAccessor *a = &accessors[i];
        if (!a->has_body) continue;
        TqPlace *place = new_place(w, d, sub);
        place->accessor = a;
        Saved s = enter_body(w, place);
        note_type(w, a->throws_type);
        if (d->kind == DECL_SUBSCRIPT) declare_params(w, d, d->as.func_decl.params, d->as.func_decl.param_count);
        bool old = sv_eq_cstr(a->kind, "didSet");
        if (old || sv_eq_cstr(a->kind, "set") || sv_eq_cstr(a->kind, "willSet") || sv_eq_cstr(a->kind, "init")) {
            StrView name = a->param_name.name.len ? a->param_name.name : sv_from_cstr(old ? "oldValue" : "newValue");
            TqVar *v = new_var(w, TQ_VAR_IMPLICIT, name, a->param_name.loc, true);
            v->decl = d;
            v->sub = sub;
            declare(w, v);
        }
        AstStmt *const *body = a->body;
        uint32_t count = a->body_count;
        made_body(w, &body, &count, tc_body_owner(d, a));
        walk_tail(w, body, count, count == 1 ? TQ_ROLE_RESULT : TQ_ROLE_PLAIN);
        leave_body(w, s);
    }
}

/* `subscript(i: Int) -> T { ... }` is one with a getter. */
static void walk_short_getter(Walk *w, const AstDecl *d) {
    AstAccessor *get = ONE_NEW(w->arena, AstAccessor);
    get->kind = sv_from_cstr("get");
    get->has_body = true;
    get->body = d->as.func_decl.body;
    get->body_count = d->as.func_decl.body_count;
    walk_accessors(w, d, 0, get, 1);
}

static void walk_function(Walk *w, const AstDecl *d) {
    const bool is_local = d->kind == DECL_FUNC && tq_map_get(&w->f->locals, d) != NULL;
    const uint32_t saved_pending = w->pending.count, first = w->f->nodes.count;
    walk_defaults(w, d, 0, d->as.func_decl.params, d->as.func_decl.param_count);
    walk_accessors(w, d, 0, d->as.func_decl.accessors, d->as.func_decl.accessor_count);
    if (d->kind == DECL_SUBSCRIPT) {
        if (d->as.func_decl.has_body && !d->as.func_decl.accessor_count) walk_short_getter(w, d);
        w->pending.count = saved_pending;
        return;
    }
    if (d->as.func_decl.has_body) {
        Saved s = enter_body(w, new_place(w, d, 0));
        note_line(w, d->loc);
        declare_params(w, d, d->as.func_decl.params, d->as.func_decl.param_count);
        AstStmt *const *body = d->as.func_decl.body;
        uint32_t count = d->as.func_decl.body_count;
        made_body(w, &body, &count, d);
        walk_tail(w, body, count, count == 1 ? TQ_ROLE_RESULT : TQ_ROLE_PLAIN);
        leave_body(w, s);
    }
    if (is_local) {
        if (w->f->nodes.count > first)
            *ONE_PUSH(w->arena, &w->pending) = (PendingSpan){first, w->f->nodes.count, w->in_local_type};
    } else {
        w->pending.count = saved_pending;
    }
}

/* Variables of a body belong to it; all others have an initial value that is compiled for itself. */
static void walk_variable(Walk *w, const AstDecl *d, bool local) {
    uint32_t number = 0;
    for (uint32_t i = 0; i < d->as.var_decl.binding_count; ++i) {
        const AstPatternBinding *b = &d->as.var_decl.bindings[i];
        if (b->init && !local) {
            TqPlace *place = new_place(w, d, number);
            place->is_initial = true;
            Saved s = enter_body(w, place);
            note_type(w, b->type);
            walk_binding_init(w, b->init, d, b->type);
            if (b->pattern->kind != PAT_IDENT) {
                /* `let (a, b) = f()`: the names are those of the module or the type. */
                TqVar like = {.kind = TQ_VAR_BINDING, .is_let = d->kind == DECL_LET, .decl = d, .binding = b, .binding_index = i};
                uint32_t first = number;
                walk_pattern(w, b->pattern, &like, true, &first);
            }
            leave_body(w, s);
        } else {
            TqSites *outer = w->sites;
            const TqPlace *around = w->place;
            const bool awaited = w->awaited;
            note_type(w, b->type);
            if (d->mods & MOD_ASYNC) {
                w->sites = new_sites(w, b);
                w->sites->without_try = w->awaited = true;
                w->place = with_child(w);
            }
            walk_binding_init(w, b->init, d, b->type);
            w->sites = outer;
            w->place = around;
            w->awaited = awaited;
        }
        if (local) {
            bool has_observer = false, has_get_or_set = false;
            for (uint32_t a = 0; a < b->accessor_count; ++a) {
                StrView ak = b->accessors[a].kind;
                if (sv_eq_cstr(ak, "willSet") || sv_eq_cstr(ak, "didSet")) has_observer = true;
                else if (sv_eq_cstr(ak, "get") || sv_eq_cstr(ak, "set") || sv_eq_cstr(ak, "_read") ||
                         sv_eq_cstr(ak, "_modify") || sv_eq_cstr(ak, "read") || sv_eq_cstr(ak, "modify") ||
                         sv_eq_cstr(ak, "borrow") || sv_eq_cstr(ak, "mutate"))
                    has_get_or_set = true;
            }
            if (has_observer && !has_get_or_set) {
                const uint32_t first = number;
                TqVar like = {.kind = TQ_VAR_BINDING, .is_let = d->kind == DECL_LET, .decl = d, .binding = b,
                              .binding_index = i};
                walk_pattern(w, b->pattern, &like, true, &number);
                walk_accessors(w, d, first, b->accessors, b->accessor_count);
                continue;
            }
        }
        walk_accessors(w, d, number, b->accessors, b->accessor_count);
        if (!local) {
            number += tq_pattern_names(b->pattern);
            continue;
        }
        TqVar like = {.kind = TQ_VAR_BINDING, .is_let = d->kind == DECL_LET, .decl = d, .binding = b,
                      .binding_index = i};
        walk_pattern(w, b->pattern, &like, true, &number);
    }
}

/* Members of a type in a body see neither the variables around it nor another `self`. */
static void walk_type_members(Walk *w, const AstDecl *d) {
    const TqNames around = w->names;
    const uint32_t saved_pending = w->pending.count;
    const bool prev_local_type = w->in_local_type;
    w->names = (TqNames){0};
    if (w->place) w->in_local_type = true;
    for (uint32_t i = 0; i < d->as.type_decl.member_count; ++i) {
        if (w->place) tq_map_put(w->arena, &w->f->enclosing, d->as.type_decl.members[i], (void *)(uintptr_t)d);
        walk_decl(w, d->as.type_decl.members[i], false);
    }
    w->in_local_type = prev_local_type;
    w->pending.count = saved_pending;
    w->names = around;
}

static void walk_decl(Walk *w, const AstDecl *d, bool local) {
    if (!d) return;
    if (local) tq_map_put(w->arena, &w->f->locals, d, (void *)(uintptr_t)w->place);
    TqNode *parent = w->parent;
    w->parent = NULL;
    switch (d->kind) {
        case DECL_STRUCT: case DECL_CLASS: case DECL_ACTOR: case DECL_ENUM: case DECL_PROTOCOL: case DECL_EXTENSION:
            walk_type_members(w, d);
            break;
        case DECL_ENUM_CASE:
            for (uint32_t i = 0; i < d->as.enum_case.elem_count; ++i)
                walk_defaults(w, d, i, d->as.enum_case.elems[i].assoc_params, d->as.enum_case.elems[i].assoc_count);
            break;
        case DECL_FUNC: case DECL_INIT: case DECL_DEINIT: case DECL_SUBSCRIPT: walk_function(w, d); break;
        case DECL_VAR: case DECL_LET: walk_variable(w, d, local); break;
        case DECL_STMT: {
            /* Code at top level: its variables are globals, which have records of their own. */
            Saved s = enter_body(w, new_place(w, NULL, 0));
            walk_stmt(w, d->as.stmt_decl.stmt);
            leave_body(w, s);
            break;
        }
        default: break;
    }
    w->parent = parent;
}

void tq_walk_decl(TqFile *f, const AstDecl *decl) {
    Walk w = {.f = f, .arena = f->cx->arena};
    walk_decl(&w, decl, false);
}

bool tq_walk_file(TqFile *f, const SourceFile *source) {
    Walk w = {.f = f, .arena = f->cx->arena};
    TqNames script_names = {0};
    for (uint32_t i = 0; i < source->decl_count; ++i) {
        const AstDecl *d = source->decls[i];
        if (d && d->kind == DECL_STMT) {
            /* Top-level `guard let` bindings persist across subsequent top-level statements. */
            TqNames prev_names = w.names;
            w.names = script_names;
            Saved s = enter_body(&w, new_place(&w, NULL, 0));
            walk_stmt(&w, d->as.stmt_decl.stmt);
            script_names = w.names;
            w.rec->last = w.f->nodes.count;
            w.rec->last_pattern = w.f->patterns.count;
            w.rec->last_loop = w.f->loops.count;
            w.undo.count = s.mark;
            w.place = s.place;
            w.rec = s.rec;
            w.parent = s.parent;
            w.sites = s.sites;
            w.awaited = s.awaited;
            w.tried = s.tried;
            w.guarded = s.guarded;
            w.names = prev_names;
        } else if (d && (d->kind == DECL_VAR || d->kind == DECL_LET)) {
            TqNames prev_names = w.names;
            w.names = script_names;
            walk_decl(&w, d, false);
            w.names = prev_names;
        } else {
            walk_decl(&w, d, false);
        }
    }
    return true;
}
