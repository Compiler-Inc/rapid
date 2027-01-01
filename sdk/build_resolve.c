/* build_resolve.c: resolves the names in every tree of the SDK. See build_resolve.h. */
#include "build_resolve.h"

#include <stdlib.h>

/* ---- The walk ---- */

typedef struct Walk { Resolver *r; Ctx c; } Walk;

static void walk_type(const Walk *w, const AstType *t);
static void walk_expr(const Walk *w, const AstExpr *e);
static void walk_stmts(const Walk *w, AstStmt *const *stmts, uint32_t count);
static void walk_local(const Walk *w, const AstDecl *d);
static void walk_pattern(const Walk *w, const AstPattern *p);

static Walk inside(const Walk *w, Scope *s) {
    s->up = w->c.scope;
    Walk n = *w;
    n.c.scope = s;
    return n;
}

static void append(char **buf, size_t *len, size_t *cap, StrView s) {
    if (*len + s.len + 1 > *cap) {
        *cap = (*len + s.len + 1) * 2;
        *buf = realloc(*buf, *cap);
        if (!*buf) { fprintf(stderr, "sdk build: out of memory\n"); exit(2); }
    }
    memcpy(*buf + *len, s.ptr, s.len);
    *len += s.len;
    (*buf)[*len] = 0;
}

static void spell(const AstType *t, char **buf, size_t *len, size_t *cap) {
    if (t->kind != TYPE_NAMED) {
        append(buf, len, cap, t->kind == TYPE_SELF ? sv_from_cstr("Self") : sv_from_cstr("(...)"));
        return;
    }
    if (t->as.named.base) {
        spell(t->as.named.base, buf, len, cap);
        append(buf, len, cap, sv_from_cstr("."));
    }
    append(buf, len, cap, t->as.named.name.name);
}

/* Names in declarations of headers are counted apart: other tools give those. */
static bool from_header(const Walk *w, const AstType *t) {
    if (t->kind != TYPE_NAMED) return false;
    StrView text = w->r->b->modules[w->c.module].text;
    uintptr_t p = (uintptr_t)t->as.named.name.name.ptr, a = (uintptr_t)text.ptr;
    return !text.len || p < a || p >= a + text.len;
}

static void report_name(const Walk *w, const AstType *t, const char *why) {
    char *name = NULL;
    size_t len = 0, cap = 0;
    spell(t, &name, &len, &cap);
    sdk_build_report(w->r->b, w->c.module, from_header(w, t) ? "header type" : "type", name, why);
    free(name);
}

static void walk_named(const Walk *w, const AstType *t) {
    Resolver *r = w->r;
    Ref ref = resolve_type(r, &w->c, t, true);
    switch (ref.kind) {
        case REF_ERROR: r->unresolved++; report_name(w, t, ref.why); break;
        case REF_DECL: r->resolved++; break;
        case REF_BUILTIN: r->builtin++; break;
        default: r->dependent++; break;
    }
    for (const AstType *b = t; b; b = b->kind == TYPE_NAMED ? b->as.named.base : NULL) {
        if (b->kind != TYPE_NAMED) { walk_type(w, b); break; }
        for (uint32_t i = 0; i < b->as.named.generic_arg_count; i++) walk_type(w, b->as.named.generic_args[i]);
    }
}

static void walk_type(const Walk *w, const AstType *t) {
    if (!t) return;
    switch (t->kind) {
        case TYPE_NAMED: walk_named(w, t); break;
        case TYPE_OPTIONAL: case TYPE_IUO: case TYPE_ARRAY: case TYPE_OPAQUE: case TYPE_EXISTENTIAL:
        case TYPE_SUPPRESSED: case TYPE_PACK_EXPANSION: case TYPE_PACK_ELEMENT:
            walk_type(w, t->as.unary.inner); break;
        case TYPE_DICT: walk_type(w, t->as.dict.key); walk_type(w, t->as.dict.value); break;
        case TYPE_INLINE_ARRAY:
            walk_expr(w, t->as.inline_array.count_expr);
            walk_type(w, t->as.inline_array.elem_type);
            break;
        case TYPE_TUPLE:
            for (uint32_t i = 0; i < t->as.tuple.elem_count; i++) walk_type(w, t->as.tuple.elems[i].type);
            break;
        case TYPE_FUNC:
            for (uint32_t i = 0; i < t->as.func.param_count; i++) walk_type(w, t->as.func.params[i]);
            walk_type(w, t->as.func.throws_type);
            walk_type(w, t->as.func.ret_type);
            break;
        case TYPE_COMPOSITION:
            for (uint32_t i = 0; i < t->as.comp.type_count; i++) walk_type(w, t->as.comp.types[i]);
            break;
        case TYPE_ATTRIBUTED: walk_type(w, t->as.attributed.inner); break;
        case TYPE_METATYPE: walk_type(w, t->as.metatype.base); break;
        case TYPE_SELF: case TYPE_ANY: break;
        case TYPE_ERROR:
            w->r->unresolved++;
            sdk_build_report(w->r->b, w->c.module, "type", "", "the type did not parse");
            break;
    }
}

static void walk_types(const Walk *w, AstType *const *t, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) walk_type(w, t[i]);
}

static void walk_params(const Walk *w, const AstParam *p, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        walk_type(w, p[i].type);
        walk_expr(w, p[i].default_val);
    }
}

static void walk_generics(const Walk *w, const AstGenericClause *g) {
    for (uint32_t i = 0; i < g->param_count; i++) walk_type(w, g->params[i].constraint);
}

static void walk_where(const Walk *w, const AstWhereClause *c) {
    for (uint32_t i = 0; i < c->req_count; i++) {
        walk_type(w, c->reqs[i].lhs);
        walk_type(w, c->reqs[i].rhs);
    }
}

static void walk_accessors(const Walk *w, const AstAccessor *a, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        walk_type(w, a[i].throws_type);
        walk_stmts(w, a[i].body, a[i].body_count);
    }
}

static void walk_binding(const Walk *w, const AstPatternBinding *b) {
    walk_pattern(w, b->pattern);
    walk_type(w, b->type);
    walk_expr(w, b->init);
    walk_accessors(w, b->accessors, b->accessor_count);
}

static void walk_func(const Walk *w, const AstDecl *d) {
    Scope s = { .generics = &d->as.func_decl.generics };
    Walk n = inside(w, &s);
    walk_generics(&n, &d->as.func_decl.generics);
    walk_params(&n, d->as.func_decl.params, d->as.func_decl.param_count);
    walk_type(&n, d->as.func_decl.throws_type);
    walk_type(&n, d->as.func_decl.ret_type);
    walk_where(&n, &d->as.func_decl.where_clause);
    walk_stmts(&n, d->as.func_decl.body, d->as.func_decl.body_count);
    walk_accessors(&n, d->as.func_decl.accessors, d->as.func_decl.accessor_count);
}

static void walk_alias(const Walk *w, const AstDecl *d) {
    Scope s = { .generics = &d->as.alias_decl.generics };
    Walk n = inside(w, &s);
    walk_generics(&n, &d->as.alias_decl.generics);
    walk_types(&n, d->as.alias_decl.inherits, d->as.alias_decl.inherit_count);
    walk_where(&n, &d->as.alias_decl.where_clause);
    walk_type(&n, d->as.alias_decl.aliased_type);
}

/* Everything of a declaration that is not a type or extension. */
static void walk_plain(const Walk *w, const AstDecl *d) {
    switch (d->kind) {
        case DECL_FUNC: case DECL_INIT: case DECL_DEINIT: case DECL_SUBSCRIPT: walk_func(w, d); break;
        case DECL_VAR: case DECL_LET:
            for (uint32_t i = 0; i < d->as.var_decl.binding_count; i++) walk_binding(w, &d->as.var_decl.bindings[i]);
            break;
        case DECL_TYPEALIAS: case DECL_ASSOCIATEDTYPE: walk_alias(w, d); break;
        case DECL_ENUM_CASE:
            for (uint32_t i = 0; i < d->as.enum_case.elem_count; i++) {
                walk_params(w, d->as.enum_case.elems[i].assoc_params, d->as.enum_case.elems[i].assoc_count);
                walk_expr(w, d->as.enum_case.elems[i].raw_value);
            }
            break;
        case DECL_MACRO: {
            Scope s = { .generics = &d->as.macro_decl.generics };
            Walk n = inside(w, &s);
            walk_generics(&n, &d->as.macro_decl.generics);
            walk_params(&n, d->as.macro_decl.params, d->as.macro_decl.param_count);
            walk_type(&n, d->as.macro_decl.ret_type);
            walk_where(&n, &d->as.macro_decl.where_clause);
            walk_expr(&n, d->as.macro_decl.init);
            break;
        }
        case DECL_IMPORT: case DECL_OPERATOR: case DECL_PRECEDENCEGROUP: break;
        case DECL_STMT: walk_stmts(w, &d->as.stmt_decl.stmt, 1); break;
        case DECL_POUND_EXPR: walk_expr(w, d->as.pound_decl.expr); break;
        default:
            sdk_build_report(w->r->b, w->c.module, "declaration", ast_decl_kind_name(d->kind), "not looked into");
            break;
    }
}

/* A declaration in a body. */
static void walk_local(const Walk *w, const AstDecl *d) {
    if (!decl_is_nominal(d->kind)) { walk_plain(w, d); return; }
    Scope s = { .generics = &d->as.type_decl.generics, .local = d };
    Walk n = inside(w, &s);
    walk_generics(&n, &d->as.type_decl.generics);
    walk_types(&n, d->as.type_decl.inherits, d->as.type_decl.inherit_count);
    walk_where(&n, &d->as.type_decl.where_clause);
    for (uint32_t i = 0; i < d->as.type_decl.member_count; i++) walk_local(&n, d->as.type_decl.members[i]);
}

/* ---- Bodies ---- */

static void walk_pattern(const Walk *w, const AstPattern *p) {
    if (!p) return;
    switch (p->kind) {
        case PAT_VALUE_BINDING: walk_pattern(w, p->as.binding.inner); break;
        case PAT_TUPLE:
            for (uint32_t i = 0; i < p->as.tuple.elem_count; i++) walk_pattern(w, p->as.tuple.elems[i].pat);
            break;
        case PAT_ENUM_CASE: walk_type(w, p->as.enum_case.type); walk_pattern(w, p->as.enum_case.sub_pat); break;
        case PAT_OPTIONAL: walk_pattern(w, p->as.optional.inner); break;
        case PAT_IS: walk_pattern(w, p->as.is_pat.sub); walk_type(w, p->as.is_pat.type); break;
        case PAT_EXPR: walk_expr(w, p->as.expr_pat.expr); break;
        case PAT_ERROR: case PAT_WILDCARD: case PAT_IDENT: break;
    }
}

static void walk_conds(const Walk *w, const AstCondition *c, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        walk_pattern(w, c[i].pattern);
        walk_type(w, c[i].type);
        walk_expr(w, c[i].expr);
    }
}

static void walk_cases(const Walk *w, const AstSwitchCase *c, uint32_t n);

static void walk_config(const Walk *w, const AstIfConfigClause *c, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        for (uint32_t k = 0; k < c[i].decl_count; k++) walk_local(w, c[i].decls[k]);
        if (c[i].case_count) walk_cases(w, c[i].cases, c[i].case_count);
        else walk_stmts(w, c[i].stmts, c[i].stmt_count);
        walk_expr(w, c[i].chain);
    }
}

static void walk_cases(const Walk *w, const AstSwitchCase *c, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        if (c[i].if_config) { walk_config(w, c[i].if_config, c[i].if_config_count); continue; }
        if (c[i].directive) continue;
        for (uint32_t k = 0; k < c[i].pattern_count; k++) {
            walk_pattern(w, c[i].patterns[k]);
            if (c[i].where_clauses) walk_expr(w, c[i].where_clauses[k]);
        }
        walk_stmts(w, c[i].stmts, c[i].stmt_count);
    }
}

static void walk_catches(const Walk *w, const AstCatchClause *c, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        for (uint32_t k = 0; k < c[i].pattern_count; k++) {
            walk_pattern(w, c[i].patterns[k]);
            if (c[i].where_clauses) walk_expr(w, c[i].where_clauses[k]);
        }
        walk_stmts(w, c[i].body, c[i].body_count);
    }
}

static void walk_stmt(const Walk *w, const AstStmt *s) {
    if (!s) return;
    switch (s->kind) {
        case STMT_DECL: walk_local(w, s->as.decl); break;
        case STMT_EXPR: case STMT_RETURN: case STMT_THROW: walk_expr(w, s->as.expr); break;
        case STMT_DEFER: walk_stmts(w, s->as.block.body, s->as.block.body_count); break;
        case STMT_IF: case STMT_GUARD:
            walk_conds(w, s->as.if_stmt.conds, s->as.if_stmt.cond_count);
            walk_stmts(w, s->as.if_stmt.then_body, s->as.if_stmt.then_count);
            walk_stmt(w, s->as.if_stmt.else_if);
            walk_stmts(w, s->as.if_stmt.else_body, s->as.if_stmt.else_count);
            break;
        case STMT_SWITCH:
            walk_expr(w, s->as.switch_stmt.subject);
            walk_cases(w, s->as.switch_stmt.cases, s->as.switch_stmt.case_count);
            break;
        case STMT_FOR_IN:
            walk_pattern(w, s->as.for_in.pattern);
            walk_type(w, s->as.for_in.type);
            walk_expr(w, s->as.for_in.sequence);
            walk_expr(w, s->as.for_in.where_expr);
            walk_stmts(w, s->as.for_in.body, s->as.for_in.body_count);
            break;
        case STMT_WHILE:
            walk_conds(w, s->as.while_stmt.conds, s->as.while_stmt.cond_count);
            walk_stmts(w, s->as.while_stmt.body, s->as.while_stmt.body_count);
            break;
        case STMT_REPEAT_WHILE:
            walk_stmts(w, s->as.repeat_while.body, s->as.repeat_while.body_count);
            walk_expr(w, s->as.repeat_while.cond);
            break;
        case STMT_DO:
            walk_type(w, s->as.do_stmt.throws_type);
            walk_stmts(w, s->as.do_stmt.body, s->as.do_stmt.body_count);
            walk_catches(w, s->as.do_stmt.catches, s->as.do_stmt.catch_count);
            break;
        case STMT_LABELED: walk_stmt(w, s->as.labeled.stmt); break;
        case STMT_IF_CONFIG: walk_config(w, s->as.if_config.clauses, s->as.if_config.clause_count); break;
        case STMT_ERROR: case STMT_BREAK: case STMT_CONTINUE: case STMT_FALLTHROUGH: break;
    }
}

static void walk_stmts(const Walk *w, AstStmt *const *stmts, uint32_t count) {
    if (!count) return;
    Scope s = { .stmts = stmts, .stmt_count = count };
    Walk n = inside(w, &s);
    for (uint32_t i = 0; i < count; i++) walk_stmt(&n, stmts[i]);
}

static void walk_args(const Walk *w, const AstCallArg *a, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) walk_expr(w, a[i].value);
}

static void walk_trailers(const Walk *w, const AstTrailingClosure *t, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) walk_expr(w, t[i].closure);
}

static void walk_closure(const Walk *w, const AstExpr *e) {
    for (uint32_t i = 0; i < e->as.closure.capture_count; i++) walk_expr(w, e->as.closure.captures[i].init);
    for (uint32_t i = 0; i < e->as.closure.param_count; i++) walk_type(w, e->as.closure.params[i].type);
    walk_type(w, e->as.closure.throws_type);
    walk_type(w, e->as.closure.ret_type);
    walk_stmts(w, e->as.closure.body, e->as.closure.body_count);
}

static void walk_keypath(const Walk *w, const AstExpr *e) {
    walk_type(w, e->as.keypath.root_type);
    for (uint32_t i = 0; i < e->as.keypath.comp_count; i++) {
        walk_args(w, e->as.keypath.comps[i].args, e->as.keypath.comps[i].arg_count);
        walk_types(w, e->as.keypath.comps[i].type_args, e->as.keypath.comps[i].type_arg_count);
    }
}

static void walk_expr(const Walk *w, const AstExpr *e) {
    if (!e) return;
    switch (e->kind) {
        case EXPR_ERROR: case EXPR_INT: case EXPR_FLOAT: case EXPR_STRING: case EXPR_REGEX: case EXPR_BOOL:
        case EXPR_NIL: case EXPR_IDENT: case EXPR_IMPLICIT_MEMBER: case EXPR_SELF: case EXPR_SUPER:
        case EXPR_WILDCARD: break;
        case EXPR_STRING_INTERP:
            for (uint32_t i = 0; i < e->as.interp.part_count; i++) walk_expr(w, e->as.interp.parts[i]);
            break;
        case EXPR_MEMBER: walk_expr(w, e->as.member.base); break;
        case EXPR_OPTIONAL_CHAIN: case EXPR_FORCE_UNWRAP: case EXPR_AWAIT: case EXPR_UNSAFE: case EXPR_CONSUME:
        case EXPR_COPY: case EXPR_EACH: case EXPR_REPEAT: case EXPR_INOUT:
            walk_expr(w, e->as.unary.inner); break;
        case EXPR_CALL: case EXPR_SUBSCRIPT:
            walk_expr(w, e->as.call.callee);
            walk_args(w, e->as.call.args, e->as.call.arg_count);
            walk_trailers(w, e->as.call.trailers, e->as.call.trailer_count);
            break;
        case EXPR_SPECIALIZE:
            walk_expr(w, e->as.specialize.base);
            walk_types(w, e->as.specialize.type_args, e->as.specialize.type_arg_count);
            break;
        case EXPR_PREFIX: case EXPR_POSTFIX: case EXPR_BINARY: case EXPR_ASSIGN:
            walk_expr(w, e->as.op_expr.lhs);
            walk_expr(w, e->as.op_expr.rhs);
            break;
        case EXPR_TERNARY:
            walk_expr(w, e->as.ternary.cond);
            walk_expr(w, e->as.ternary.then_expr);
            walk_expr(w, e->as.ternary.else_expr);
            break;
        case EXPR_CAST: walk_expr(w, e->as.cast.expr); walk_type(w, e->as.cast.type); break;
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
        case EXPR_KEYPATH: walk_keypath(w, e); break;
        case EXPR_POUND_EXPR:
            walk_args(w, e->as.pound.args, e->as.pound.arg_count);
            walk_trailers(w, e->as.pound.trailers, e->as.pound.trailer_count);
            break;
        case EXPR_IF: case EXPR_SWITCH: case EXPR_DO: walk_stmt(w, e->as.stmt_expr.stmt); break;
        case EXPR_IF_CONFIG:
            walk_expr(w, e->as.if_config.base);
            walk_config(w, e->as.if_config.clauses, e->as.if_config.clause_count);
            break;
        case EXPR_TYPE: walk_type(w, e->as.type_expr.type); break;
    }
}

/* ---- Every declaration ---- */

static void walk_header(Resolver *r, SdkDeclId id) {
    const SdkBuildDecl *d = &r->b->decls[id];
    Scope s;
    Walk w = { .r = r };
    inherit_ctx(r, id, &s, &w.c);
    walk_generics(&w, &d->ast->as.type_decl.generics);
    walk_types(&w, d->ast->as.type_decl.inherits, d->ast->as.type_decl.inherit_count);
    if (d->kind == DECL_PROTOCOL) w.c.parent = id;
    walk_where(&w, &d->ast->as.type_decl.where_clause);
    if (d->kind != DECL_EXTENSION || !d->nominal) return;
    Walk top = { r, { d->module, SDK_NONE, NULL } };
    walk_type(&top, d->ast->as.type_decl.ext_type);
}

static void walk_all(Resolver *r) {
    for (uint32_t i = 1; i < r->b->decl_count; i++) {
        const SdkBuildDecl *d = &r->b->decls[i];
        if (!d->ast || d->element) continue;            /* its first element did the shared tree */
        if (decl_is_nominal(d->kind) || d->kind == DECL_EXTENSION) { walk_header(r, i); continue; }
        Walk w = { r, decl_ctx(r, i) };
        walk_plain(&w, d->ast);
    }
}

/* `class NSButton : NSControl` is on the main actor because `NSView` is, and no text says so. */
static bool says_isolation(const SdkBuildDecl *d) {
    if (d->mods & MOD_NONISOLATED || !d->ast) return true;
    for (uint32_t i = 0; i < d->ast->attrs.count; i++) {
        StrView name = d->ast->attrs.items[i].name;
        if (name.len > 5 && !memcmp(name.ptr + name.len - 5, "Actor", 5)) return true;
        if (sv_eq_cstr(attr_name(&d->ast->attrs.items[i]), "IBAction")) return true;
    }
    return false;
}

static void isolate_members(SdkBuild *b, const SdkBuildDecl *class) {
    for (uint32_t i = 0; i < class->member_count; i++) {
        SdkBuildDecl *m = &b->decls[class->members[i]];
        if (m->from_clang_text && !decl_is_type(m->kind) && !(m->mods & MOD_NONISOLATED)) m->flags |= SDK_DECL_MAIN_ACTOR;
    }
}

/* Enumerators, macros, `static const` whose value the importer knows (a `var` then), and names of notifications can be
 * used from everywhere, also as members of a class on the main actor. Other constants of such a class cannot. */
static bool is_free_constant(const SdkBuildDecl *d) {
    if (!d->foreign) return false;
    if (d->foreign->kind == SDK_FOREIGN_CONSTANT) return true;
    if (d->foreign->kind != SDK_FOREIGN_GLOBAL || !d->ast) return false;
    if (d->kind != DECL_LET) return d->foreign->value_kind != 0;
    const AstType *t = d->ast->as.var_decl.bindings[d->element].type;
    return t && t->kind == TYPE_NAMED && t->as.named.base && t->as.named.base->kind == TYPE_NAMED &&
           sv_eq_cstr(t->as.named.name.name, "Name") && sv_eq_cstr(t->as.named.base->as.named.name.name, "NSNotification");
}

static bool sees_module(const SdkBuild *b, SdkModuleId from, SdkModuleId to) {
    const SdkBuildModule *m = &b->modules[from];
    for (uint32_t i = 0; i < m->import_count; i++) if (m->imports[i] == to) return true;
    return from == to;
}

/* "c:objc(cs)NSDocument(py)objectSpecifier" is a property of NSObject again, and has the isolation of that one. */
static bool overrides_free(const SdkBuild *b, const SdkMap *usrs, const SdkBuildDecl *d) {
    static const char start[] = "c:objc(cs)";
    if (!d->nominal || !d->usr || strncmp(d->usr, start, sizeof(start) - 1) != 0) return false;
    const char *rest = strchr(d->usr + sizeof(start) - 1, '(');
    SdkDeclId up = b->decls[d->nominal].superclass;
    for (uint32_t n = 0, id; rest && up && n < 256; n++, up = b->decls[up].superclass) {
        const char *class = b->decls[up].usr;
        const size_t a = class ? strlen(class) : 0, z = strlen(rest);
        char *usr = malloc(a + z + 1);
        if (!usr) { fprintf(stderr, "sdk build: out of memory\n"); exit(2); }
        if (a) memcpy(usr, class, a);
        memcpy(usr + a, rest, z + 1);
        const bool found = a && sdk_map_get(usrs, sv_make(usr, (uint32_t)(a + z)), &id);
        free(usr);
        if (found && sees_module(b, d->module, b->decls[id].module)) return !(b->decls[id].flags & SDK_DECL_MAIN_ACTOR);
    }
    return false;
}

static void free_members(SdkBuild *b) {
    SdkMap usrs = { 0 };
    for (uint32_t i = 1; i < b->decl_count; i++) {
        const SdkBuildDecl *d = &b->decls[i];
        if (d->foreign && d->nominal && d->usr && b->decls[d->nominal].kind == DECL_CLASS) sdk_map_put(&usrs, sv_from_cstr(d->usr), i);
    }
    for (uint32_t i = 1; i < b->decl_count; i++) {
        SdkBuildDecl *d = &b->decls[i];
        if (!(d->flags & SDK_DECL_MAIN_ACTOR) || !d->nominal || !d->foreign || decl_is_type(d->kind) || says_isolation(d)) continue;
        if (is_free_constant(d) || (d->kind != DECL_INIT && overrides_free(b, &usrs, d))) d->flags &= ~(uint32_t)SDK_DECL_MAIN_ACTOR;
    }
    sdk_map_free(&usrs);
}

static void isolate_class(SdkBuild *b, SdkDeclId id) {
    SdkDeclId top = id;
    for (uint32_t n = 0; n < 256 && b->decls[top].superclass && !says_isolation(&b->decls[top]); n++)
        top = b->decls[top].superclass;
    if (top == id || !(b->decls[top].flags & SDK_DECL_MAIN_ACTOR)) return;
    b->decls[id].flags |= SDK_DECL_MAIN_ACTOR;
    isolate_members(b, &b->decls[id]);
}

/* The loaders see one module at a time: an extension of a main actor type of another module gets
 * its isolation here. Types inside it do not. */
static void inherit_isolation(const SdkBuild *b, SdkBuildDecl *member, const SdkBuildDecl *ext) {
    bool actor = ext->nominal && b->decls[ext->nominal].flags & SDK_DECL_MAIN_ACTOR;
    if (!actor || decl_is_type(member->kind) || (member->mods | ext->mods) & MOD_NONISOLATED) return;
    member->flags |= SDK_DECL_MAIN_ACTOR;
}

static void set_flags(Resolver *r) {
    SdkBuild *b = r->b;
    for (uint32_t i = 1; i < b->decl_count; i++) {
        SdkBuildDecl *d = &b->decls[i];
        const SdkBuildDecl *e = d->kind == DECL_EXTENSION ? d : d->parent ? &b->decls[d->parent] : NULL;
        if (!e) continue;
        if (e != d && e->kind == DECL_PROTOCOL) d->flags |= SDK_DECL_PROTOCOL_MEMBER;
        if (e->kind != DECL_EXTENSION) continue;
        if (e != d) d->flags |= SDK_DECL_EXTENSION_MEMBER;
        if (!e->ast) continue;
        const AstType *t = e->ast->as.type_decl.ext_type;
        bool bound = t && t->kind == TYPE_NAMED && t->as.named.generic_arg_count;
        if (bound || e->ast->as.type_decl.where_clause.req_count) d->flags |= SDK_DECL_CONSTRAINED;
    }
}

/* After conformances_build, which finds the superclasses. */
static void set_isolation(SdkBuild *b) {
    for (uint32_t i = 1; i < b->decl_count; i++)
        if (b->decls[i].kind == DECL_CLASS && !(b->decls[i].flags & SDK_DECL_MAIN_ACTOR)) isolate_class(b, i);
    for (uint32_t i = 1; i < b->decl_count; i++) {
        const SdkBuildDecl *e = b->decls[i].parent ? &b->decls[b->decls[i].parent] : NULL;
        if (e && e->kind == DECL_EXTENSION) inherit_isolation(b, &b->decls[i], e);
    }
    free_members(b);
}

/* ---- Default implementations ---- */

typedef struct Defaults { Resolver *r; NumMap first; uint32_t *next; uint32_t *names; } Defaults;

static int member_class(const SdkBuildDecl *d) {
    switch (d->kind) {
        case DECL_FUNC: return 1;
        case DECL_VAR: case DECL_LET: return 2;
        case DECL_INIT: return 3;
        case DECL_SUBSCRIPT: return 4;
        case DECL_ASSOCIATEDTYPE: case DECL_TYPEALIAS: return 5;
        default: return 0;
    }
}

static const AstType *binding_type(const SdkBuildDecl *d) {
    return d->element < d->ast->as.var_decl.binding_count ? d->ast->as.var_decl.bindings[d->element].type : NULL;
}

/* False only when the two cannot be the same type, whatever Self and the parameters are. */
static bool may_match(Resolver *r, const Ctx *a, const AstType *x, const Ctx *b, const AstType *y) {
    if (!x || !y) return true;
    while (x->kind == TYPE_ATTRIBUTED) x = x->as.attributed.inner;
    while (y->kind == TYPE_ATTRIBUTED) y = y->as.attributed.inner;
    Ref p = resolve_type(r, a, x, false), q = resolve_type(r, b, y, false);
    SdkDeclId m = ref_nominal(r, p), n = ref_nominal(r, q);
    if (m && n && m != n) return x->kind == TYPE_SELF || y->kind == TYPE_SELF;
    if (m && n && x->kind == y->kind) {
        if (x->kind == TYPE_ARRAY || x->kind == TYPE_OPTIONAL) return may_match(r, a, x->as.unary.inner, b, y->as.unary.inner);
        if (x->kind != TYPE_NAMED || p.id != q.id || x->as.named.generic_arg_count != y->as.named.generic_arg_count) return true;
        for (uint32_t i = 0; i < x->as.named.generic_arg_count; i++)
            if (!may_match(r, a, x->as.named.generic_args[i], b, y->as.named.generic_args[i])) return false;
        return true;
    }
    if (x->kind != TYPE_FUNC || y->kind != TYPE_FUNC) return !((m && y->kind == TYPE_FUNC) || (n && x->kind == TYPE_FUNC));
    if (x->as.func.param_count != y->as.func.param_count) return false;
    for (uint32_t i = 0; i < x->as.func.param_count; i++)
        if (!may_match(r, a, x->as.func.params[i], b, y->as.func.params[i])) return false;
    return may_match(r, a, x->as.func.ret_type, b, y->as.func.ret_type);
}

static bool provides(Resolver *r, SdkDeclId req, SdkDeclId impl) {
    const SdkBuildDecl *a = &r->b->decls[req], *b = &r->b->decls[impl];
    int k = member_class(a);
    if (k != member_class(b) || ((a->flags ^ b->flags) & SDK_DECL_STATIC)) return false;
    if (b->flags & SDK_DECL_UNAVAILABLE) return false;
    if (k == 5 || !a->ast || !b->ast) return true;
    Ctx ca = decl_ctx(r, req), cb = decl_ctx(r, impl);
    if (k == 2) return may_match(r, &ca, binding_type(a), &cb, binding_type(b));
    Scope sa = { .generics = &a->ast->as.func_decl.generics }, sb = { .generics = &b->ast->as.func_decl.generics };
    ca.scope = &sa;
    cb.scope = &sb;
    if (a->ast->as.func_decl.param_count != b->ast->as.func_decl.param_count) return false;
    for (uint32_t i = 0; i < a->ast->as.func_decl.param_count; i++)
        if (!may_match(r, &ca, a->ast->as.func_decl.params[i].type, &cb, b->ast->as.func_decl.params[i].type)) return false;
    return may_match(r, &ca, a->ast->as.func_decl.ret_type, &cb, b->ast->as.func_decl.ret_type);
}

static uint64_t default_key(SdkDeclId protocol, uint32_t name) { return (uint64_t)protocol << 32 | name; }

static bool provided_in(const Defaults *f, SdkDeclId req, SdkDeclId protocol) {
    uint32_t i = 0;
    if (!num_get(&f->first, default_key(protocol, f->names[req]), &i)) return false;
    for (; i; i = f->next[i]) if (provides(f->r, req, i)) return true;
    return false;
}

static bool provided(const Defaults *f, SdkDeclId req, SdkDeclId protocol) {
    if (provided_in(f, req, protocol)) return true;
    const IdList *up = protocol_closure(f->r, protocol);
    for (uint32_t i = 0; i < up->count; i++) if (provided_in(f, req, up->items[i])) return true;
    return false;
}

static void set_defaults(Resolver *r) {
    SdkBuild *b = r->b;
    Defaults f = { .r = r };
    f.next = calloc(b->decl_count, sizeof(uint32_t));
    f.names = calloc(b->decl_count, sizeof(uint32_t));
    if (!f.next || !f.names) { fprintf(stderr, "sdk build: out of memory\n"); exit(2); }
    for (uint32_t i = b->decl_count - 1; i; i--) {
        const SdkBuildDecl *d = &b->decls[i];
        if (!d->nominal || !member_class(d) || b->decls[d->nominal].kind != DECL_PROTOCOL) continue;
        f.names[i] = names_intern(r, sv_from_cstr(d->full_name ? d->full_name : d->name));
        if (d->flags & SDK_DECL_PROTOCOL_MEMBER) continue;
        uint64_t key = default_key(d->nominal, f.names[i]);
        num_get(&f.first, key, &f.next[i]);
        num_put(&f.first, key, i);
    }
    for (uint32_t i = 1; i < b->decl_count; i++) {
        SdkBuildDecl *d = &b->decls[i];
        if (f.names[i] && (d->flags & SDK_DECL_PROTOCOL_MEMBER) && provided(&f, i, d->nominal))
            d->flags |= SDK_DECL_HAS_DEFAULT_IMPL;
    }
    num_free(&f.first);
    free(f.next);
    free(f.names);
}

bool sdk_resolve(SdkBuild *b) {
    Resolver r;
    names_open(&r, b);
    names_bind_extensions(&r);
    set_flags(&r);
    walk_all(&r);
    conformances_build(&r);
    set_isolation(b);
    set_defaults(&r);
    signatures_build(&r);
    printf("resolve: %u names, %u without a single declaration, %u of the compiler, %u unresolved; "
           "%u declarations with unknown requirements\n", r.resolved, r.dependent, r.builtin, r.unresolved, r.generics_unknown);
    names_close(&r);
    return true;
}
