/* build_bodies.c: see build_bodies.h. */
#include "build_bodies.h"

#include <stdlib.h>

typedef struct Check {
    SdkBuild *b;
    SdkMap names;                /* name to its first declaration */
    uint32_t *next;              /* per declaration: the next one with the same name, or 0 */
    SdkMap locals;               /* of the body in hand; the value is the body's number */
    uint32_t body;
    SdkMap builtins;
    FILE *builtin_list;
    const SdkBuildDecl *decl;
    uint32_t problems;
    SdkMap labels;               /* of the tuples in all declared types */
    bool collect;                /* types are only read for these labels */
    SdkBodyCounts n;
} Check;

static void expr(Check *c, const AstExpr *e);
static void stmts(Check *c, AstStmt *const *s, uint32_t n);
static void local_decl(Check *c, const AstDecl *d);

/* ---- Local names ---- */

static void local(Check *c, StrView name) {
    if (name.len) sdk_map_put(&c->locals, name, c->body);
}

static bool is_local(const Check *c, StrView name) {
    uint32_t body;
    return sdk_map_get(&c->locals, name, &body) && body == c->body;
}

static void generics(Check *c, const AstGenericClause *g) {
    for (uint32_t i = 0; i < g->param_count; i++) local(c, g->params[i].name.name);
}

static void params(Check *c, const AstParam *p, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) { local(c, p[i].name.name); local(c, p[i].label); }
}

/* In `let (a, b)` the parser leaves the names as expressions: there they are new, elsewhere used. */
static void new_names(Check *c, const AstExpr *e) {
    if (!e) return;
    if (e->kind == EXPR_IDENT) local(c, e->as.ident.name);
    else if (e->kind == EXPR_OPTIONAL_CHAIN) new_names(c, e->as.unary.inner);
    else if (e->kind == EXPR_TUPLE)
        for (uint32_t i = 0; i < e->as.tuple.elem_count; i++) new_names(c, e->as.tuple.elems[i].value);
    else expr(c, e);
}

static void pattern_in(Check *c, const AstPattern *p, bool in_let) {
    if (!p) return;
    switch (p->kind) {
    case PAT_IDENT: local(c, p->as.ident.name); break;
    case PAT_VALUE_BINDING: pattern_in(c, p->as.binding.inner, true); break;
    case PAT_TUPLE:
        for (uint32_t i = 0; i < p->as.tuple.elem_count; i++) pattern_in(c, p->as.tuple.elems[i].pat, in_let);
        break;
    case PAT_ENUM_CASE: pattern_in(c, p->as.enum_case.sub_pat, in_let); break;
    case PAT_OPTIONAL: pattern_in(c, p->as.optional.inner, in_let); break;
    case PAT_EXPR: if (in_let) new_names(c, p->as.expr_pat.expr); else expr(c, p->as.expr_pat.expr); break;
    case PAT_IS: pattern_in(c, p->as.is_pat.sub, in_let); break;
    case PAT_ERROR: case PAT_WILDCARD: break;
    }
}

static void pattern(Check *c, const AstPattern *p) { pattern_in(c, p, false); }

/* ---- Global names ---- */

static void problem(Check *c, StrView name, const char *why) {
    SdkBuild *b = c->b;
    const char *in = c->decl->full_name ? c->decl->full_name : c->decl->name;
    const char *type = c->decl->nominal ? b->decls[c->decl->nominal].name : "";
    size_t n = strlen(in) + strlen(type) + name.len + sizeof(". uses ");
    char *text = arena_alloc(&b->arena, n, 1);
    snprintf(text, n, "%s.%s uses %.*s", type, in, (int)name.len, name.ptr);
    sdk_build_report(b, c->decl->module, "body", text, why);
    c->problems++;
}

static bool exists(Check *c, StrView name) {
    return sdk_map_get(&c->names, name, NULL);
}

static bool built_in(StrView s) {
    static const char *const words[] = { "self", "Self", "super", "init", "Type", "Protocol", "Builtin",
        "newValue", "oldValue", "error", "_", "Any", "AnyObject" };
    if (!s.len || s.ptr[0] == '$' || s.ptr[0] == '#' || (s.ptr[0] >= '0' && s.ptr[0] <= '9')) return true;
    for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); i++) if (sv_eq_cstr(s, words[i])) return true;
    return false;
}

static bool global(Check *c, StrView name) {
    if (c->collect || built_in(name)) return true;
    c->n.names++;
    if (exists(c, name) || sdk_build_find_module(c->b, name)) return true;
    c->n.missing++;
    problem(c, name, "no declaration has this name");
    return false;
}

static void ident(Check *c, StrView name) { if (!is_local(c, name)) global(c, name); }

static void builtin(Check *c, StrView name) {
    if (c->collect) return;
    c->n.builtins++;
    if (sdk_map_get(&c->builtins, name, NULL)) return;
    sdk_map_put(&c->builtins, name, 1);
    if (c->builtin_list) fprintf(c->builtin_list, "%.*s\n", (int)name.len, name.ptr);
}

/* ---- Argument labels ---- */

/* Do the labels of a call fit "name(a:_:b:)"? Parameters may be skipped (defaults, trailing
 * closures) and repeated ones may follow a variadic parameter with "_". */
static bool fits(const char *full, const AstCallArg *args, uint32_t n) {
    const char *p = strchr(full, '(');
    if (!p) return true;
    p++;
    for (uint32_t i = 0; i < n; i++) {
        StrView want = args[i].label.len ? args[i].label : sv_from_cstr("_");
        bool found = false;
        while (*p && *p != ')') {
            size_t k = strcspn(p, ":)");
            found = k == want.len && memcmp(p, want.ptr, k) == 0;
            p += k + (p[k] == ':');
            if (found) break;
        }
        if (!found && !(i && !args[i].label.len)) return false;
    }
    return true;
}

static void call(Check *c, StrView name, const AstCallArg *args, uint32_t n) {
    uint32_t id;
    if (!n || built_in(name) || !sdk_map_get(&c->names, name, &id)) return;
    for (; id; id = c->next[id]) {
        const SdkBuildDecl *d = &c->b->decls[id];
        if (d->kind != DECL_FUNC && d->kind != DECL_ENUM_CASE) return;    /* a type or a value that is called */
        if (fits(d->full_name ? d->full_name : "", args, n)) return;
    }
    c->n.mismatched++;
    problem(c, name, "no declaration of this name takes these labels");
}

/* ---- Trees ---- */

static void args(Check *c, const AstCallArg *a, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) expr(c, a[i].value);
}

static void type(Check *c, const AstType *t);

static void types(Check *c, AstType *const *t, uint32_t n) { for (uint32_t i = 0; i < n; i++) type(c, t[i]); }

static void type(Check *c, const AstType *t) {
    if (!t) return;
    switch (t->kind) {
    case TYPE_NAMED:
        if (t->as.named.base) type(c, t->as.named.base);
        if (t->as.named.base && t->as.named.base->kind == TYPE_NAMED &&
            sv_eq_cstr(t->as.named.base->as.named.name.name, "Builtin")) builtin(c, t->as.named.name.name);
        else ident(c, t->as.named.name.name);
        types(c, t->as.named.generic_args, t->as.named.generic_arg_count);
        break;
    case TYPE_DICT: type(c, t->as.dict.key); type(c, t->as.dict.value); break;
    case TYPE_INLINE_ARRAY: expr(c, t->as.inline_array.count_expr); type(c, t->as.inline_array.elem_type); break;
    case TYPE_TUPLE:
        for (uint32_t i = 0; i < t->as.tuple.elem_count; i++) {
            if (t->as.tuple.elems[i].label.len) sdk_map_put(&c->labels, t->as.tuple.elems[i].label, 1);
            type(c, t->as.tuple.elems[i].type);
        }
        break;
    case TYPE_FUNC:
        types(c, t->as.func.params, t->as.func.param_count);
        type(c, t->as.func.throws_type);
        type(c, t->as.func.ret_type);
        break;
    case TYPE_COMPOSITION: types(c, t->as.comp.types, t->as.comp.type_count); break;
    case TYPE_ATTRIBUTED: type(c, t->as.attributed.inner); break;
    case TYPE_METATYPE: type(c, t->as.metatype.base); break;
    case TYPE_OPTIONAL: case TYPE_IUO: case TYPE_ARRAY: case TYPE_OPAQUE: case TYPE_EXISTENTIAL:
    case TYPE_SUPPRESSED: case TYPE_PACK_EXPANSION: case TYPE_PACK_ELEMENT: type(c, t->as.unary.inner); break;
    case TYPE_SELF: case TYPE_ANY: case TYPE_ERROR: break;
    }
}

static void closure(Check *c, const AstExpr *e) {
    for (uint32_t i = 0; i < e->as.closure.capture_count; i++) {
        expr(c, e->as.closure.captures[i].init);
        local(c, e->as.closure.captures[i].name.name);
    }
    for (uint32_t i = 0; i < e->as.closure.param_count; i++) {
        const AstClosureParam *p = &e->as.closure.params[i];
        local(c, p->first_name.name);
        local(c, p->second_name.name);
        type(c, p->type);
    }
    type(c, e->as.closure.ret_type);
    stmts(c, e->as.closure.body, e->as.closure.body_count);
}

static bool is_builtin_base(const AstExpr *e) {
    return e && e->kind == EXPR_IDENT && sv_eq_cstr(e->as.ident.name, "Builtin");
}

static void member(Check *c, const AstExpr *e) {
    if (is_builtin_base(e->as.member.base)) { builtin(c, e->as.member.member.name); return; }
    expr(c, e->as.member.base);
    if (!sdk_map_get(&c->labels, e->as.member.member.name, NULL)) global(c, e->as.member.member.name);
}

static void call_expr(Check *c, const AstExpr *e) {
    const AstExpr *f = e->as.call.callee;
    expr(c, f);
    if (e->kind == EXPR_CALL && f && f->kind == EXPR_IDENT && !is_local(c, f->as.ident.name))
        call(c, f->as.ident.name, e->as.call.args, e->as.call.arg_count);
    if (e->kind == EXPR_CALL && f && f->kind == EXPR_IMPLICIT_MEMBER)
        call(c, f->as.ident.name, e->as.call.args, e->as.call.arg_count);
    if (e->kind == EXPR_CALL && f && f->kind == EXPR_MEMBER && !is_builtin_base(f->as.member.base))
        call(c, f->as.member.member.name, e->as.call.args, e->as.call.arg_count);
    args(c, e->as.call.args, e->as.call.arg_count);
    for (uint32_t i = 0; i < e->as.call.trailer_count; i++) expr(c, e->as.call.trailers[i].closure);
}

static void key_path(Check *c, const AstExpr *e) {
    type(c, e->as.keypath.root_type);
    for (uint32_t i = 0; i < e->as.keypath.comp_count; i++) {
        const AstKeyPathComp *k = &e->as.keypath.comps[i];
        if (k->kind == KEYPATH_MEMBER) global(c, k->name.name);
        if (k->kind != KEYPATH_CALL) args(c, k->args, k->arg_count);
    }
}

static void expr(Check *c, const AstExpr *e) {
    if (!e) return;
    switch (e->kind) {
    case EXPR_IDENT: ident(c, e->as.ident.name); break;
    case EXPR_IMPLICIT_MEMBER: global(c, e->as.ident.name); break;
    case EXPR_MEMBER: member(c, e); break;
    case EXPR_CALL: case EXPR_SUBSCRIPT: call_expr(c, e); break;
    case EXPR_SPECIALIZE:
        expr(c, e->as.specialize.base);
        types(c, e->as.specialize.type_args, e->as.specialize.type_arg_count);
        break;
    case EXPR_PREFIX: case EXPR_POSTFIX: case EXPR_BINARY: case EXPR_ASSIGN:
        if (e->kind != EXPR_ASSIGN && !sv_eq_cstr(e->as.op_expr.op, "&")) global(c, e->as.op_expr.op);
        expr(c, e->as.op_expr.lhs);
        expr(c, e->as.op_expr.rhs);
        break;
    case EXPR_TERNARY:
        expr(c, e->as.ternary.cond);
        expr(c, e->as.ternary.then_expr);
        expr(c, e->as.ternary.else_expr);
        break;
    case EXPR_CAST: expr(c, e->as.cast.expr); type(c, e->as.cast.type); break;
    case EXPR_TRY: expr(c, e->as.try_expr.expr); break;
    case EXPR_AWAIT: case EXPR_UNSAFE: case EXPR_CONSUME: case EXPR_COPY: case EXPR_EACH: case EXPR_REPEAT:
    case EXPR_INOUT: case EXPR_OPTIONAL_CHAIN: case EXPR_FORCE_UNWRAP: expr(c, e->as.unary.inner); break;
    case EXPR_CLOSURE: closure(c, e); break;
    case EXPR_TUPLE: args(c, e->as.tuple.elems, e->as.tuple.elem_count); break;
    case EXPR_ARRAY: for (uint32_t i = 0; i < e->as.array.elem_count; i++) expr(c, e->as.array.elems[i]); break;
    case EXPR_DICT:
        for (uint32_t i = 0; i < e->as.dict.elem_count; i++) {
            expr(c, e->as.dict.elems[i].key);
            expr(c, e->as.dict.elems[i].value);
        }
        break;
    case EXPR_STRING_INTERP: for (uint32_t i = 0; i < e->as.interp.part_count; i++) expr(c, e->as.interp.parts[i]); break;
    case EXPR_KEYPATH: key_path(c, e); break;
    case EXPR_POUND_EXPR: args(c, e->as.pound.args, e->as.pound.arg_count); break;
    case EXPR_IF: case EXPR_SWITCH: case EXPR_DO: stmts(c, &e->as.stmt_expr.stmt, 1); break;
    case EXPR_IF_CONFIG:
        expr(c, e->as.if_config.base);
        for (uint32_t i = 0; i < e->as.if_config.clause_count; i++) expr(c, e->as.if_config.clauses[i].chain);
        break;
    case EXPR_TYPE: type(c, e->as.type_expr.type); break;
    case EXPR_ERROR: problem(c, sv_from_cstr("?"), "an expression did not parse"); break;
    case EXPR_INT: case EXPR_FLOAT: case EXPR_STRING: case EXPR_REGEX: case EXPR_BOOL: case EXPR_NIL:
    case EXPR_SELF: case EXPR_SUPER: case EXPR_WILDCARD: break;
    }
}

static void conditions(Check *c, const AstCondition *k, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        /* `if let x`: x is looked up outside, then bound */
        if (!k[i].expr && k[i].kind == COND_BINDING && k[i].pattern && k[i].pattern->kind == PAT_IDENT)
            ident(c, k[i].pattern->as.ident.name);
        expr(c, k[i].expr);
        pattern(c, k[i].pattern);
        type(c, k[i].type);
    }
}

static void clauses(Check *c, const AstIfConfigClause *k, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) stmts(c, k[i].stmts, k[i].stmt_count);
}

static void switch_stmt(Check *c, const AstStmt *s) {
    expr(c, s->as.switch_stmt.subject);
    for (uint32_t i = 0; i < s->as.switch_stmt.case_count; i++) {
        const AstSwitchCase *k = &s->as.switch_stmt.cases[i];
        for (uint32_t p = 0; p < k->pattern_count; p++) {
            pattern(c, k->patterns[p]);
            if (k->where_clauses) expr(c, k->where_clauses[p]);
        }
        stmts(c, k->stmts, k->stmt_count);
    }
}

static void do_stmt(Check *c, const AstStmt *s) {
    stmts(c, s->as.do_stmt.body, s->as.do_stmt.body_count);
    for (uint32_t i = 0; i < s->as.do_stmt.catch_count; i++) {
        const AstCatchClause *k = &s->as.do_stmt.catches[i];
        for (uint32_t p = 0; p < k->pattern_count; p++) {
            pattern(c, k->patterns[p]);
            if (k->where_clauses) expr(c, k->where_clauses[p]);
        }
        stmts(c, k->body, k->body_count);
    }
}

static void stmt(Check *c, const AstStmt *s) {
    switch (s->kind) {
    case STMT_DECL: local_decl(c, s->as.decl); break;
    case STMT_EXPR: case STMT_RETURN: case STMT_THROW: expr(c, s->as.expr); break;
    case STMT_DEFER: stmts(c, s->as.block.body, s->as.block.body_count); break;
    case STMT_IF: case STMT_GUARD:
        conditions(c, s->as.if_stmt.conds, s->as.if_stmt.cond_count);
        stmts(c, s->as.if_stmt.then_body, s->as.if_stmt.then_count);
        if (s->as.if_stmt.else_if) stmt(c, s->as.if_stmt.else_if);
        stmts(c, s->as.if_stmt.else_body, s->as.if_stmt.else_count);
        break;
    case STMT_SWITCH: switch_stmt(c, s); break;
    case STMT_FOR_IN:
        expr(c, s->as.for_in.sequence);
        pattern(c, s->as.for_in.pattern);
        expr(c, s->as.for_in.where_expr);
        stmts(c, s->as.for_in.body, s->as.for_in.body_count);
        break;
    case STMT_WHILE:
        conditions(c, s->as.while_stmt.conds, s->as.while_stmt.cond_count);
        stmts(c, s->as.while_stmt.body, s->as.while_stmt.body_count);
        break;
    case STMT_REPEAT_WHILE:
        stmts(c, s->as.repeat_while.body, s->as.repeat_while.body_count);
        expr(c, s->as.repeat_while.cond);
        break;
    case STMT_DO: do_stmt(c, s); break;
    case STMT_LABELED: if (s->as.labeled.stmt) stmt(c, s->as.labeled.stmt); break;
    case STMT_IF_CONFIG: clauses(c, s->as.if_config.clauses, s->as.if_config.clause_count); break;
    case STMT_ERROR: problem(c, sv_from_cstr("?"), "a statement did not parse"); break;
    case STMT_BREAK: case STMT_CONTINUE: case STMT_FALLTHROUGH: break;
    }
}

static void stmts(Check *c, AstStmt *const *s, uint32_t n) { for (uint32_t i = 0; i < n; i++) if (s[i]) stmt(c, s[i]); }

static void accessors(Check *c, const AstAccessor *a, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        local(c, a[i].param_name.name);
        stmts(c, a[i].body, a[i].body_count);
    }
}

static void function(Check *c, const AstDecl *d) {
    generics(c, &d->as.func_decl.generics);
    params(c, d->as.func_decl.params, d->as.func_decl.param_count);
    stmts(c, d->as.func_decl.body, d->as.func_decl.body_count);
    accessors(c, d->as.func_decl.accessors, d->as.func_decl.accessor_count);
}

static void local_decl(Check *c, const AstDecl *d) {
    if (!d) return;
    switch (d->kind) {
    case DECL_FUNC: local(c, d->as.func_decl.name.name); function(c, d); break;
    case DECL_INIT: case DECL_DEINIT: case DECL_SUBSCRIPT: function(c, d); break;
    case DECL_VAR: case DECL_LET:
        for (uint32_t i = 0; i < d->as.var_decl.binding_count; i++) {
            const AstPatternBinding *v = &d->as.var_decl.bindings[i];
            expr(c, v->init);
            pattern(c, v->pattern);
            type(c, v->type);
            accessors(c, v->accessors, v->accessor_count);
        }
        break;
    case DECL_TYPEALIAS: local(c, d->as.alias_decl.name.name); type(c, d->as.alias_decl.aliased_type); break;
    case DECL_STRUCT: case DECL_CLASS: case DECL_ENUM: case DECL_ACTOR:
        local(c, d->as.type_decl.name.name);
        for (uint32_t i = 0; i < d->as.type_decl.member_count; i++) local_decl(c, d->as.type_decl.members[i]);
        break;
    default: problem(c, sv_from_cstr(ast_decl_kind_name(d->kind)), "a local declaration of this kind"); break;
    }
}

/* ---- */

static void index_names(Check *c) {
    SdkBuild *b = c->b;
    c->next = calloc(b->decl_count, sizeof(*c->next));
    if (!c->next) { fprintf(stderr, "sdk build: out of memory\n"); exit(2); }
    for (uint32_t i = b->decl_count; i-- > 1;) {
        if (!b->decls[i].name || !b->decls[i].name[0]) continue;
        StrView name = sv_from_cstr(b->decls[i].name);
        uint32_t first = 0;
        sdk_map_get(&c->names, name, &first);
        c->next[i] = first;
        sdk_map_put(&c->names, name, i);
    }
}

static void collect_labels(Check *c) {
    c->collect = true;
    for (uint32_t i = 1; i < c->b->decl_count; i++) {
        const SdkBuildDecl *d = &c->b->decls[i];
        if (!d->ast || d->foreign) continue;
        if (d->kind == DECL_FUNC || d->kind == DECL_SUBSCRIPT || d->kind == DECL_INIT) {
            type(c, d->ast->as.func_decl.ret_type);
            for (uint32_t p = 0; p < d->ast->as.func_decl.param_count; p++) type(c, d->ast->as.func_decl.params[p].type);
        }
        else if (d->kind == DECL_TYPEALIAS) type(c, d->ast->as.alias_decl.aliased_type);
        else if (d->kind == DECL_VAR || d->kind == DECL_LET) type(c, d->ast->as.var_decl.bindings[d->element].type);
    }
    c->collect = false;
}

/* Generic parameters of the types and extensions around a declaration. */
static void outer_generics(Check *c, SdkDeclId id) {
    for (; id; id = c->b->decls[id].parent) {
        const SdkBuildDecl *d = &c->b->decls[id];
        if (d->kind == DECL_EXTENSION) { if (d->nominal) outer_generics(c, d->nominal); continue; }
        if (d->ast && !d->foreign && d->kind >= DECL_STRUCT && d->kind <= DECL_PROTOCOL)
            generics(c, &d->ast->as.type_decl.generics);
    }
}

static void check_body(Check *c, const SdkBuildDecl *d) {
    c->decl = d;
    c->body++;
    c->problems = 0;
    c->n.bodies++;
    outer_generics(c, d->parent);
    if (d->kind == DECL_VAR || d->kind == DECL_LET) {
        const AstPatternBinding *v = &d->ast->as.var_decl.bindings[d->element];
        accessors(c, v->accessors, v->accessor_count);
    } else function(c, d->ast);
    c->n.bodies_with_problem += c->problems != 0;
}

void sdk_check_bodies(SdkBuild *b, SdkBodyCounts *counts, FILE *builtins) {
    Check c = { .b = b, .builtin_list = builtins };
    index_names(&c);
    collect_labels(&c);
    for (uint32_t i = 1; i < b->decl_count; i++) {
        const SdkBuildDecl *d = &b->decls[i];
        if (d->has_body && d->ast && !d->foreign) check_body(&c, d);
    }
    if (counts) *counts = c.n;
    sdk_map_free(&c.names);
    sdk_map_free(&c.locals);
    sdk_map_free(&c.labels);
    sdk_map_free(&c.builtins);
    free(c.next);
}
