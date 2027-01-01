/* The source printer.
 *
 * 1. Behaviour: programs that use every construct are printed (a pass that changes nothing) and must still do the same.
 * 2. Shape: parse, print, parse must give an equal tree, and printing that must give the same text.
 * 3. Tokens: apart from parentheses and separators, the printed text must have the tokens of the source. This also
 *    shows what the parser drops, which no comparison of trees can.
 * 4. Built trees: operators, names and separators that no source leads to.
 * 5. Refusals: what cannot be printed exactly.
 *
 * With a file `corpus` in the current directory (records of a name and a source, each ended by a NUL) all its sources
 * go through 2 and 3 as well. */
#include "desugar_harness.h"
#include "lexer.h"

/* ---- The shape of a tree as text, without places and without parentheses around single values ---- */

typedef struct Shape {
    char *text;
    size_t len, cap;
    uint32_t parens;    /* tuples with one unlabeled element that were left out */
} Shape;

static void add_n(Shape *s, const char *text, size_t n) {
    if (s->len + n + 1 > s->cap) {
        s->cap = (s->len + n + 1) * 2;
        s->text = realloc(s->text, s->cap);
        if (!s->text) abort();
    }
    if (n > 0) memcpy(s->text + s->len, text, n);
    s->len += n;
    s->text[s->len] = '\0';
}

static void add(Shape *s, const char *text) { add_n(s, text, strlen(text)); }

static void add_word(Shape *s, StrView w) {
    if (w.len > 1 && w.ptr[0] == '`') w = sv_make(w.ptr + 1, w.len - 2);
    add(s, " '");
    add_n(s, w.ptr, w.len);
    add(s, "'");
}

static void add_number(Shape *s, const char *what, uint64_t n) {
    char text[64];
    if (n == 0) return;
    snprintf(text, sizeof(text), " %s=%llu", what, (unsigned long long)n);
    add(s, text);
}

static void add_type(Shape *s, const AstType *t);
static void add_expr(Shape *s, const AstExpr *e);
static void add_stmt(Shape *s, const AstStmt *st);
static void add_decl(Shape *s, const AstDecl *d);
static void add_pattern(Shape *s, const AstPattern *p);

static void add_stmts(Shape *s, AstStmt *const *body, uint32_t count) {
    add(s, " {");
    for (uint32_t i = 0; i < count; i++) add_stmt(s, body[i]);
    add(s, "}");
}

static void add_types(Shape *s, const char *what, AstType *const *types, uint32_t count) {
    if (count == 0) return;
    add(s, " ");
    add(s, what);
    add(s, "[");
    for (uint32_t i = 0; i < count; i++) add_type(s, types[i]);
    add(s, "]");
}

static void add_attrs(Shape *s, AstAttrList attrs) {
    for (uint32_t i = 0; i < attrs.count; i++) {
        add(s, " attr");
        add_word(s, attrs.items[i].name);
        if (attrs.items[i].has_args) add_word(s, attrs.items[i].raw_args);
    }
}

static void add_args(Shape *s, const AstCallArg *args, uint32_t count) {
    add(s, " (");
    for (uint32_t i = 0; i < count; i++) {
        add_word(s, args[i].label);
        if (args[i].value) add_expr(s, args[i].value);
    }
    add(s, ")");
}

static void add_trailers(Shape *s, const AstTrailingClosure *trailers, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        add(s, " trailing");
        add_word(s, trailers[i].label);
        add_expr(s, trailers[i].closure);
    }
}

static void add_type(Shape *s, const AstType *t) {
    if (!t) return;
    add(s, " <");
    add(s, ast_type_kind_name(t->kind));
    switch (t->kind) {
        case TYPE_NAMED:
            add_type(s, t->as.named.base);
            add_word(s, t->as.named.name.name);
            add_types(s, "args", t->as.named.generic_args, t->as.named.generic_arg_count);
            break;
        case TYPE_DICT: add_type(s, t->as.dict.key); add_type(s, t->as.dict.value); break;
        case TYPE_INLINE_ARRAY: add_expr(s, t->as.inline_array.count_expr); add_type(s, t->as.inline_array.elem_type); break;
        case TYPE_TUPLE:
            for (uint32_t i = 0; i < t->as.tuple.elem_count; i++) {
                add_word(s, t->as.tuple.elems[i].label);
                add_type(s, t->as.tuple.elems[i].type);
            }
            break;
        case TYPE_FUNC:
            add_types(s, "params", t->as.func.params, t->as.func.param_count);
            add_number(s, "async", t->as.func.is_async);
            add_number(s, "throws", t->as.func.is_throws);
            add_type(s, t->as.func.throws_type);
            add(s, " ->");
            add_type(s, t->as.func.ret_type);
            break;
        case TYPE_COMPOSITION: add_types(s, "of", t->as.comp.types, t->as.comp.type_count); break;
        case TYPE_ATTRIBUTED:
            add_attrs(s, t->as.attributed.attrs);
            add_word(s, t->as.attributed.specifier);
            add_type(s, t->as.attributed.inner);
            break;
        case TYPE_METATYPE: add_type(s, t->as.metatype.base); add_number(s, "protocol", t->as.metatype.is_protocol); break;
        case TYPE_SELF: case TYPE_ANY: case TYPE_ERROR: break;
        default: add_type(s, t->as.unary.inner); break;
    }
    add(s, ">");
}

static void add_pattern(Shape *s, const AstPattern *p) {
    if (!p) return;
    add(s, " /");
    add(s, ast_pattern_kind_name(p->kind));
    switch (p->kind) {
        case PAT_IDENT: add_word(s, p->as.ident.name); break;
        case PAT_VALUE_BINDING:
            add_number(s, "var", p->as.binding.is_var);
            add_number(s, "inout", p->as.binding.is_inout);
            add_pattern(s, p->as.binding.inner);
            break;
        case PAT_TUPLE:
            for (uint32_t i = 0; i < p->as.tuple.elem_count; i++) {
                add_word(s, p->as.tuple.elems[i].label);
                add_pattern(s, p->as.tuple.elems[i].pat);
            }
            break;
        case PAT_ENUM_CASE:
            add_type(s, p->as.enum_case.type);
            add_word(s, p->as.enum_case.case_name.name);
            add_pattern(s, p->as.enum_case.sub_pat);
            break;
        case PAT_OPTIONAL: add_pattern(s, p->as.optional.inner); break;
        case PAT_IS: add_type(s, p->as.is_pat.type); break;
        case PAT_EXPR: add_expr(s, p->as.expr_pat.expr); break;
        default: break;
    }
    add(s, "/");
}

static void add_conditions(Shape *s, const AstCondition *conds, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        add_number(s, "condition", (uint64_t)conds[i].kind + 1);
        add_number(s, "var", conds[i].is_var);
        add_pattern(s, conds[i].pattern);
        add_type(s, conds[i].type);
        if (conds[i].expr) add_expr(s, conds[i].expr);
        if (conds[i].kind == COND_AVAILABILITY) {
            add_number(s, "word", conds[i].loc.len);
            add_word(s, conds[i].avail_text);
        }
    }
}

static void add_cases(Shape *s, const AstSwitchCase *cases, uint32_t count);

static void add_if_config(Shape *s, const AstIfConfigClause *clauses, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        add(s, " #");
        add_word(s, clauses[i].directive);
        if (clauses[i].condition) add_expr(s, clauses[i].condition);
        for (uint32_t j = 0; j < clauses[i].decl_count; j++) add_decl(s, clauses[i].decls[j]);
        if (clauses[i].case_count > 0) add_cases(s, clauses[i].cases, clauses[i].case_count);
        else add_stmts(s, clauses[i].stmts, clauses[i].stmt_count);
        if (clauses[i].chain) add_expr(s, clauses[i].chain);
    }
}

static void add_cases(Shape *s, const AstSwitchCase *cases, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        const AstSwitchCase *c = &cases[i];
        add(s, "\n case");
        if (c->if_config || c->directive) {
            add_if_config(s, c->if_config, c->if_config_count);
            if (c->directive) add_expr(s, c->directive);
            continue;
        }
        add_number(s, "default", c->is_default);
        add_number(s, "unknown", c->is_unknown);
        for (uint32_t j = 0; j < c->pattern_count; j++) {
            add_pattern(s, c->patterns[j]);
            if (c->where_clauses && c->where_clauses[j]) add_expr(s, c->where_clauses[j]);
        }
        add_stmts(s, c->stmts, c->stmt_count);
    }
}

static void add_closure(Shape *s, const AstExpr *e) {
    add_attrs(s, e->as.closure.attrs);
    for (uint32_t i = 0; i < e->as.closure.capture_count; i++) {
        add(s, " capture");
        add_number(s, "mods", e->as.closure.captures[i].mods);
        add_word(s, e->as.closure.captures[i].name.name);
        if (e->as.closure.captures[i].init) add_expr(s, e->as.closure.captures[i].init);
    }
    for (uint32_t i = 0; i < e->as.closure.param_count; i++) {
        const AstClosureParam *p = &e->as.closure.params[i];
        add(s, " param");
        add_attrs(s, p->attrs);
        add_word(s, p->first_name.name);
        add_word(s, p->second_name.name);
        add_type(s, p->type);
        add_number(s, "variadic", p->is_variadic);
    }
    add_number(s, "async", e->as.closure.is_async);
    add_number(s, "throws", e->as.closure.is_throws);
    add_type(s, e->as.closure.throws_type);
    add_type(s, e->as.closure.ret_type);
    add_stmts(s, e->as.closure.body, e->as.closure.body_count);
}

static void add_key_path(Shape *s, const AstExpr *e) {
    add_type(s, e->as.keypath.root_type);
    if (e->as.keypath.comp_count == 0) add_word(s, e->as.keypath.path_raw);
    for (uint32_t i = 0; i < e->as.keypath.comp_count; i++) {
        const AstKeyPathComp *c = &e->as.keypath.comps[i];
        add_number(s, "part", (uint64_t)c->kind + 1);
        add_word(s, c->name.name);
        add_args(s, c->args, c->arg_count);
        add_types(s, "types", c->type_args, c->type_arg_count);
    }
}

static bool is_parens(const AstExpr *e) {
    return e->kind == EXPR_TUPLE && e->as.tuple.elem_count == 1 && e->as.tuple.elems[0].label.len == 0 &&
           e->as.tuple.elems[0].value;
}

static void add_expr(Shape *s, const AstExpr *e) {
    while (is_parens(e)) {
        s->parens++;
        e = e->as.tuple.elems[0].value;
    }
    add(s, " (");
    add(s, ast_expr_kind_name(e->kind));
    if (e->fold_error) add(s, " misfolded");
    switch (e->kind) {
        case EXPR_INT: case EXPR_FLOAT: case EXPR_STRING: case EXPR_REGEX: add_word(s, e->as.lit); break;
        case EXPR_STRING_INTERP:
            for (uint32_t i = 0; i < e->as.interp.part_count; i++) add_expr(s, e->as.interp.parts[i]);
            break;
        case EXPR_BOOL: add_number(s, "true", e->as.bool_val); break;
        case EXPR_IDENT: case EXPR_IMPLICIT_MEMBER: add_word(s, e->as.ident.name); break;
        case EXPR_MEMBER: add_expr(s, e->as.member.base); add_word(s, e->as.member.member.name); break;
        case EXPR_CALL: case EXPR_SUBSCRIPT:
            add_expr(s, e->as.call.callee);
            add_args(s, e->as.call.args, e->as.call.arg_count);
            add_trailers(s, e->as.call.trailers, e->as.call.trailer_count);
            break;
        case EXPR_SPECIALIZE:
            add_expr(s, e->as.specialize.base);
            add_types(s, "types", e->as.specialize.type_args, e->as.specialize.type_arg_count);
            break;
        case EXPR_PREFIX: case EXPR_POSTFIX: case EXPR_BINARY: case EXPR_ASSIGN:
            add_word(s, e->as.op_expr.op);
            if (e->as.op_expr.lhs) add_expr(s, e->as.op_expr.lhs);
            if (e->as.op_expr.rhs) add_expr(s, e->as.op_expr.rhs);
            break;
        case EXPR_TERNARY:
            add_expr(s, e->as.ternary.cond);
            add_expr(s, e->as.ternary.then_expr);
            add_expr(s, e->as.ternary.else_expr);
            break;
        case EXPR_CAST: add_word(s, e->as.cast.op); add_expr(s, e->as.cast.expr); add_type(s, e->as.cast.type); break;
        case EXPR_TRY: add_word(s, e->as.try_expr.qualifier); add_expr(s, e->as.try_expr.expr); break;
        case EXPR_CLOSURE: add_closure(s, e); break;
        case EXPR_TUPLE: add_args(s, e->as.tuple.elems, e->as.tuple.elem_count); break;
        case EXPR_ARRAY:
            for (uint32_t i = 0; i < e->as.array.elem_count; i++) add_expr(s, e->as.array.elems[i]);
            break;
        case EXPR_DICT:
            for (uint32_t i = 0; i < e->as.dict.elem_count; i++) {
                add_expr(s, e->as.dict.elems[i].key);
                add_expr(s, e->as.dict.elems[i].value);
            }
            break;
        case EXPR_KEYPATH: add_key_path(s, e); break;
        case EXPR_POUND_EXPR:
            add_word(s, e->as.pound.name);
            add_args(s, e->as.pound.args, e->as.pound.arg_count);
            add_trailers(s, e->as.pound.trailers, e->as.pound.trailer_count);
            break;
        case EXPR_IF: case EXPR_SWITCH: case EXPR_DO: add_stmt(s, e->as.stmt_expr.stmt); break;
        case EXPR_IF_CONFIG:
            add_expr(s, e->as.if_config.base);
            add_if_config(s, e->as.if_config.clauses, e->as.if_config.clause_count);
            break;
        case EXPR_TYPE: add_type(s, e->as.type_expr.type); break;
        case EXPR_ERROR: case EXPR_NIL: case EXPR_SELF: case EXPR_SUPER: case EXPR_WILDCARD: break;
        default: add_expr(s, e->as.unary.inner); break;
    }
    add(s, ")");
}

static void add_catches(Shape *s, const AstCatchClause *catches, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        add(s, " catch");
        for (uint32_t j = 0; j < catches[i].pattern_count; j++) {
            add_pattern(s, catches[i].patterns[j]);
            if (catches[i].where_clauses && catches[i].where_clauses[j]) add_expr(s, catches[i].where_clauses[j]);
        }
        add_stmts(s, catches[i].body, catches[i].body_count);
    }
}

static void add_for(Shape *s, const AstStmt *st) {
    add_number(s, "case", st->as.for_in.is_case);
    add_number(s, "try", st->as.for_in.is_try);
    add_number(s, "await", st->as.for_in.is_await);
    add_number(s, "unsafe", st->as.for_in.is_unsafe);
    add_pattern(s, st->as.for_in.pattern);
    add_type(s, st->as.for_in.type);
    add_expr(s, st->as.for_in.sequence);
    if (st->as.for_in.where_expr) add_expr(s, st->as.for_in.where_expr);
    add_stmts(s, st->as.for_in.body, st->as.for_in.body_count);
}

static void add_stmt(Shape *s, const AstStmt *st) {
    add(s, "\n [");
    add(s, ast_stmt_kind_name(st->kind));
    switch (st->kind) {
        case STMT_DECL: add_decl(s, st->as.decl); break;
        case STMT_EXPR: case STMT_RETURN: case STMT_THROW: if (st->as.expr) add_expr(s, st->as.expr); break;
        case STMT_BREAK: case STMT_CONTINUE: add_word(s, st->as.label.name); break;
        case STMT_DEFER: add_stmts(s, st->as.block.body, st->as.block.body_count); break;
        case STMT_IF: case STMT_GUARD:
            add_conditions(s, st->as.if_stmt.conds, st->as.if_stmt.cond_count);
            add_stmts(s, st->as.if_stmt.then_body, st->as.if_stmt.then_count);
            if (st->as.if_stmt.else_if) add_stmt(s, st->as.if_stmt.else_if);
            add_stmts(s, st->as.if_stmt.else_body, st->as.if_stmt.else_count);
            break;
        case STMT_SWITCH:
            add_expr(s, st->as.switch_stmt.subject);
            add_cases(s, st->as.switch_stmt.cases, st->as.switch_stmt.case_count);
            break;
        case STMT_FOR_IN: add_for(s, st); break;
        case STMT_WHILE:
            add_conditions(s, st->as.while_stmt.conds, st->as.while_stmt.cond_count);
            add_stmts(s, st->as.while_stmt.body, st->as.while_stmt.body_count);
            break;
        case STMT_REPEAT_WHILE:
            add_stmts(s, st->as.repeat_while.body, st->as.repeat_while.body_count);
            add_expr(s, st->as.repeat_while.cond);
            break;
        case STMT_DO:
            add_type(s, st->as.do_stmt.throws_type);
            add_stmts(s, st->as.do_stmt.body, st->as.do_stmt.body_count);
            add_catches(s, st->as.do_stmt.catches, st->as.do_stmt.catch_count);
            break;
        case STMT_LABELED: add_word(s, st->as.labeled.label.name); add_stmt(s, st->as.labeled.stmt); break;
        case STMT_IF_CONFIG: add_if_config(s, st->as.if_config.clauses, st->as.if_config.clause_count); break;
        case STMT_ERROR: case STMT_FALLTHROUGH: break;
    }
    add(s, "]");
}

static void add_generics(Shape *s, const AstGenericClause *g, const AstWhereClause *w) {
    for (uint32_t i = 0; i < g->param_count; i++) {
        add(s, " generic");
        add_attrs(s, g->params[i].attrs);
        add_number(s, "pack", g->params[i].is_pack);
        add_word(s, g->params[i].name.name);
        add_type(s, g->params[i].constraint);
    }
    for (uint32_t i = 0; i < w->req_count; i++) {
        add_number(s, "where", (uint64_t)w->reqs[i].kind + 1);
        add_type(s, w->reqs[i].lhs);
        add_type(s, w->reqs[i].rhs);
    }
}

static void add_params(Shape *s, const AstParam *params, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        add(s, " param");
        add_attrs(s, params[i].attrs);
        add_word(s, params[i].label);
        add_word(s, params[i].name.name);
        add_type(s, params[i].type);
        add_number(s, "variadic", params[i].is_variadic);
        if (params[i].default_val) add_expr(s, params[i].default_val);
    }
}

static void add_accessors(Shape *s, const AstAccessor *accessors, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        const AstAccessor *a = &accessors[i];
        add(s, "\n accessor");
        add_attrs(s, a->attrs);
        add_number(s, "mods", a->mods);
        add_word(s, a->kind);
        add_word(s, a->param_name.name);
        add_number(s, "async", a->is_async);
        add_number(s, "throws", a->is_throws);
        add_type(s, a->throws_type);
        add_number(s, "body", a->has_body);
        add_stmts(s, a->body, a->body_count);
    }
}

static void add_names(Shape *s, const char *what, const StrView *names, uint32_t count) {
    add_number(s, what, count);
    for (uint32_t i = 0; i < count; i++) add_word(s, names[i]);
}

static void add_decl(Shape *s, const AstDecl *d) {
    add(s, "\n{");
    add(s, ast_decl_kind_name(d->kind));
    add_attrs(s, d->attrs);
    add_number(s, "mods", d->mods);
    switch (d->kind) {
        case DECL_IMPORT: add_word(s, d->as.import_decl.import_kind); add_word(s, d->as.import_decl.path); break;
        case DECL_STRUCT: case DECL_CLASS: case DECL_ACTOR: case DECL_ENUM: case DECL_PROTOCOL: case DECL_EXTENSION:
            if (d->kind != DECL_EXTENSION) add_word(s, d->as.type_decl.name.name);
            add_type(s, d->as.type_decl.ext_type);
            add_generics(s, &d->as.type_decl.generics, &d->as.type_decl.where_clause);
            add_types(s, "inherits", d->as.type_decl.inherits, d->as.type_decl.inherit_count);
            for (uint32_t i = 0; i < d->as.type_decl.member_count; i++) add_decl(s, d->as.type_decl.members[i]);
            break;
        case DECL_ENUM_CASE:
            add_number(s, "indirect", d->as.enum_case.is_indirect);
            for (uint32_t i = 0; i < d->as.enum_case.elem_count; i++) {
                const AstEnumCaseElem *e = &d->as.enum_case.elems[i];
                add_word(s, e->name.name);
                add_number(s, "payload", e->has_assoc_params);
                for (uint32_t j = 0; j < e->assoc_count; j++) {
                    AstParam p = e->assoc_params[j];
                    p.name.name = sv_empty(); /* the parser may repeat the label here */
                    add_params(s, &p, 1);
                }
                if (e->raw_value) add_expr(s, e->raw_value);
            }
            break;
        case DECL_FUNC: case DECL_INIT: case DECL_DEINIT: case DECL_SUBSCRIPT:
            if (d->kind == DECL_FUNC) add_word(s, d->as.func_decl.name.name);
            add_word(s, d->as.func_decl.failable);
            add_generics(s, &d->as.func_decl.generics, &d->as.func_decl.where_clause);
            add_params(s, d->as.func_decl.params, d->as.func_decl.param_count);
            add_type(s, d->as.func_decl.throws_type);
            add(s, " ->");
            add_type(s, d->as.func_decl.ret_type);
            add_accessors(s, d->as.func_decl.accessors, d->as.func_decl.accessor_count);
            add_number(s, "body", d->as.func_decl.has_body);
            add_stmts(s, d->as.func_decl.body, d->as.func_decl.body_count);
            break;
        case DECL_VAR: case DECL_LET:
            for (uint32_t i = 0; i < d->as.var_decl.binding_count; i++) {
                const AstPatternBinding *b = &d->as.var_decl.bindings[i];
                add_pattern(s, b->pattern);
                add_type(s, b->type);
                if (b->init) add_expr(s, b->init);
                add_number(s, "block", b->has_accessor_block);
                add_accessors(s, b->accessors, b->accessor_count);
            }
            break;
        case DECL_TYPEALIAS: case DECL_ASSOCIATEDTYPE:
            add_word(s, d->as.alias_decl.name.name);
            add_generics(s, &d->as.alias_decl.generics, &d->as.alias_decl.where_clause);
            add_types(s, "inherits", d->as.alias_decl.inherits, d->as.alias_decl.inherit_count);
            add_type(s, d->as.alias_decl.aliased_type);
            break;
        case DECL_PRECEDENCEGROUP:
            add_word(s, d->as.precedence_decl.name.name);
            add_word(s, d->as.precedence_decl.associativity);
            add_number(s, "assignment", d->as.precedence_decl.is_assignment);
            add_names(s, "higher", d->as.precedence_decl.higher_than, d->as.precedence_decl.higher_count);
            add_names(s, "lower", d->as.precedence_decl.lower_than, d->as.precedence_decl.lower_count);
            break;
        case DECL_OPERATOR:
            add_word(s, d->as.operator_decl.op);
            add_word(s, d->as.operator_decl.precedence_group.name);
            break;
        case DECL_MACRO:
            add_word(s, d->as.macro_decl.name.name);
            add_generics(s, &d->as.macro_decl.generics, &d->as.macro_decl.where_clause);
            add_params(s, d->as.macro_decl.params, d->as.macro_decl.param_count);
            add_type(s, d->as.macro_decl.ret_type);
            if (d->as.macro_decl.init) add_expr(s, d->as.macro_decl.init);
            break;
        case DECL_POUND_EXPR: add_expr(s, d->as.pound_decl.expr); break;
        case DECL_IF_CONFIG: add_if_config(s, d->as.if_config.clauses, d->as.if_config.clause_count); break;
        case DECL_STMT: add_stmt(s, d->as.stmt_decl.stmt); break;
        case DECL_ERROR: break;
    }
    add(s, "}");
}

static Shape shape_of(const SourceFile *sf) {
    Shape s = { NULL, 0, 0, 0 };
    add(&s, "");
    for (uint32_t i = 0; i < sf->decl_count; i++) add_decl(&s, sf->decls[i]);
    return s;
}

/* ---- The tokens of a source, sorted, without parentheses and separators ---- */

typedef struct Tokens {
    StrView *items;
    uint32_t count, cap;
} Tokens;

static void push_token(Tokens *t, StrView v) {
    if (t->count == t->cap) {
        t->cap = t->cap ? t->cap * 2 : 256;
        t->items = realloc(t->items, t->cap * sizeof(StrView));
        if (!t->items) abort();
    }
    t->items[t->count++] = v;
}

static int compare_tokens(const void *a, const void *b) {
    const StrView *x = a, *y = b;
    int c = memcmp(x->ptr, y->ptr, x->len < y->len ? x->len : y->len);
    return c ? c : (x->len > y->len) - (x->len < y->len);
}

static Tokens tokens_of(const char *src) {
    Tokens t = { NULL, 0, 0 };
    Lexer lex;
    lexer_init(&lex, src, (uint32_t)strlen(src));
    for (Token tok = lexer_next(&lex); tok.kind != TOK_EOF; tok = lexer_next(&lex)) {
        StrView text = tok_text(&lex, tok);
        switch (tok.kind) {
            case TOK_LPAREN: case TOK_RPAREN: case TOK_COMMA: case TOK_SEMI: continue;
            case TOK_BACKTICK_IDENT: push_token(&t, sv_make(text.ptr + 1, text.len - 2)); continue;
            case TOK_OP: /* how operators stick together depends on what is around them */
                for (uint32_t i = 0; i < text.len; i++) push_token(&t, sv_make(text.ptr + i, 1));
                continue;
            default: push_token(&t, text); continue;
        }
    }
    if (t.count > 0) qsort(t.items, t.count, sizeof(StrView), compare_tokens);
    return t;
}

/* Prints the tokens that only one side has. A `get` may be new: a getter is spelled out where it must be. */
static bool same_tokens(const char *source, const char *printed) {
    Tokens a = tokens_of(source), b = tokens_of(printed);
    uint32_t i = 0, j = 0, shown = 0;
    while (i < a.count || j < b.count) {
        int c = i == a.count ? 1 : j == b.count ? -1 : compare_tokens(&a.items[i], &b.items[j]);
        if (c == 0) {
            i++;
            j++;
            continue;
        }
        StrView only = c < 0 ? a.items[i++] : b.items[j++];
        if (c > 0 && (sv_eq_cstr(only, "get") || sv_eq_cstr(only, "{") || sv_eq_cstr(only, "}"))) continue;
        if (shown++ < 12) printf("%s%s %.*s", shown == 1 ? "  tokens:" : ",", c < 0 ? " lost" : " new", (int)only.len, only.ptr);
    }
    if (shown > 0) printf("\n");
    free(a.items);
    free(b.items);
    return shown == 0;
}

/* ---- Parse, print, parse, print ---- */

typedef enum Trip { TRIP_OK, TRIP_UNPARSED, TRIP_REFUSED, TRIP_TOKENS, TRIP_WRONG } Trip;

static Trip round_trip(Arena *a, const char *src, const char **why) {
    ParseResult pr;
    SourceFile *one = parse_source_file(a, src, (uint32_t)strlen(src), &pr);
    if (!one || !pr.ok) return TRIP_UNPARSED;
    char *first = ds_print_file(a, one, NULL, why);
    if (!first) return TRIP_REFUSED;
    /* the parser knows the generated interface of a module, with its functions without bodies, by the first line */
    size_t mark = strncmp(src, "// swift-interface", 18) == 0 ? strcspn(src, "\n") + 1 : 0;
    char *whole = arena_alloc(a, mark + strlen(first) + 1, 1);
    memcpy(whole, src, mark);
    strcpy(whole + mark, first);
    SourceFile *two = ds_parse_or_report(a, whole, "the printed text");
    if (!two) {
        ds_print_lines(first, 60);
        return TRIP_WRONG;
    }
    bool ok = true;
    Shape x = shape_of(one), y = shape_of(two);
    if (strcmp(x.text, y.text) != 0) {
        printf("  the trees differ\n");
        ds_print_difference(x.text, y.text);
        ok = false;
    } else if (ast_count_nodes(one) - x.parens != ast_count_nodes(two) - y.parens) {
        printf("  %u nodes became %u\n", ast_count_nodes(one) - x.parens, ast_count_nodes(two) - y.parens);
        ok = false;
    }
    free(x.text);
    free(y.text);
    char *second = ds_print_file(a, two, NULL, why);
    if (!second || strcmp(first, second) != 0) {
        printf("  printing again gives another text\n");
        if (second) ds_print_difference(first, second);
        else printf("  %s\n", *why);
        ok = false;
    }
    if (!ok) return TRIP_WRONG;
    return same_tokens(src, first) ? TRIP_OK : TRIP_TOKENS;
}

static bool expect_trip(const char *src) {
    Arena a;
    arena_init(&a, 1 << 20);
    const char *why = NULL;
    Trip t = round_trip(&a, src, &why);
    if (t != TRIP_OK) {
        const char *const what[] = { "", "does not parse", "is refused", "has other tokens", "is wrong" };
        printf("FAIL round trip: %s %s\n", what[t], t == TRIP_REFUSED ? why : "");
        ds_print_lines(src, 40);
    }
    arena_free(&a);
    return t == TRIP_OK;
}

/* All sources of the file `corpus`. */
static void run_corpus(void) {
    if (access("corpus", R_OK) != 0) return;
    DsText t = ds_read_all("corpus");
    uint32_t counts[TRIP_WRONG + 1] = { 0 };
    for (size_t at = 0; at < t.len;) {
        const char *name = t.ptr + at, *src = name + strlen(name) + 1, *why = NULL;
        at += strlen(name) + strlen(src) + 2;
        Arena a;
        arena_init(&a, 1 << 20);
        Trip trip = round_trip(&a, src, &why);
        counts[trip]++;
        if (trip == TRIP_WRONG) printf("CORPUS wrong: %s\n", name);
        if (trip == TRIP_TOKENS) printf("CORPUS other tokens: %s\n", name);
        if (strncmp(name, "SDK", 3) == 0) printf("CORPUS %d: %s\n", (int)trip, name);
        if (trip == TRIP_REFUSED) printf("CORPUS refused: %s: %s\n", name, why);
        arena_free(&a);
    }
    free(t.ptr);
    printf("CORPUS: %u same, %u refused, %u other tokens, %u wrong, %u do not parse\n", counts[TRIP_OK],
           counts[TRIP_REFUSED], counts[TRIP_TOKENS], counts[TRIP_WRONG], counts[TRIP_UNPARSED]);
}

/* ---- Programs ---- */

static const DsCase k_cases[] = {
    { .name = "operators and precedence", .mode = 56, .opt = true, .src =
        "infix operator <+>: AdditionPrecedence\n"
        "infix operator **: Power\n"
        "precedencegroup Power { associativity: right higherThan: MultiplicationPrecedence }\n"
        "func <+> (a: Int, b: Int) -> Int { a * 10 + b }\n"
        "func ** (a: Int, b: Int) -> Int { (0..<b).reduce(1) { r, _ in r * a } }\n"
        "let x: Any = 7\n"
        "let a: Int = 1 + 2 * 3 - 4 <+> 5\n"
        "let b: Int = 2 ** 3 ** 2\n"
        "let c: Int = (2 ** 3) ** 2\n"
        "let d: Bool = true && !false || false\n"
        "let e: Int = 100 - (20 - 3) - 1\n"
        "let f: Int = -(2 + 1) - -4\n"
        "print(a, b, c, d, e, f)\n"
        "print(x as? Int ?\? 0, (x as? Int ?\? 0) > 3 ? \"big\" : \"small\")\n"
        "let g: Int = 1 << 2 + 3 & 6 | 1\n"
        "let h = d ? a > 3 ? 1 : 2 : 3\n"
        "print(g, h, 1...3 ~= 2, (1..<4).count, Array((1...).prefix(2)).count, [5, 6, 7][...1])\n" },
    { .name = "operators declared again", .src =
        "infix operator +-: MultiplicationPrecedence\n"
        "infix operator +: AdditionPrecedence\n"
        "precedencegroup AdditionPrecedence { associativity: right }\n"
        "struct V { var text: String }\n"
        "func + (a: V, b: V) -> V { V(text: \"(\" + a.text + b.text + \")\") }\n"
        "func +- (a: V, b: V) -> V { V(text: \"[\" + a.text + b.text + \"]\") }\n"
        "print(((V(text: \"a\") + V(text: \"b\")) + V(text: \"c\")).text)\n"
        "print((V(text: \"a\") + (V(text: \"b\") + V(text: \"c\"))).text)\n"
        "print((V(text: \"a\") +- V(text: \"b\")).text)\n" },
    { .name = "operator functions as values", .src =
        "struct Money: Comparable, AdditiveArithmetic {\n"
        "    var cents: Int\n"
        "    static var zero: Money { Money(cents: 0) }\n"
        "    static func < (l: Money, r: Money) -> Bool { l.cents < r.cents }\n"
        "    static func + (l: Money, r: Money) -> Money { .init(cents: l.cents + r.cents) }\n"
        "    static func - (l: Money, r: Money) -> Money { .init(cents: l.cents - r.cents) }\n"
        "    static prefix func - (m: Money) -> Money { Money(cents: -m.cents) }\n"
        "    static postfix func ++ (m: inout Money) -> Money { defer { m.cents += 1 }; return m }\n"
        "    static func += (l: inout Money, r: Money) { l = l + r }\n"
        "    static func == <T: BinaryInteger>(l: Money, r: T) -> Bool { l.cents == Int(r) }\n"
        "}\n"
        "postfix operator ++\n"
        "var m = Money(cents: 3)\n"
        "print([1, 2, 3].reduce(0, +), [3, 1, 2].sorted(by: >), zip([1, 2], [3, 4]).map(*))\n"
        "let plus: (Money, Money) -> Money = (+)\n"
        "m += -Money(cents: 1)\n"
        "print(plus(m, m).cents, (m++).cents, m.cents, m == UInt8(3), m > .zero)\n" },
    { .name = "strings", .mode = 56, .opt = true, .src =
        "let n = 3\n"
        "let name = \"x\"\n"
        "print(\"a\\(n + 1)b\\([1, 2].map { $0 * n })\", #\"raw \\(n) \\#(n)\"#)\n"
        "print(\"\"\"\n"
        "    one \\(n)\n"
        "      two \"quoted\" \\(name == \"x\" ? \"yes\" : \"no\")\n"
        "    three \\\n"
        "    joined\n"
        "    \"\"\")\n"
        "print(\"nested \\(\"inner \\(n > 2 ? \"deep \\(n)\" : \"\")\") end\", \"tab\\t\\u{41}\\\\\")\n"
        "print(##\"\"\"\n"
        "  raw \"# \\#(n) \\##(n)\n"
        "  \"\"\"##)\n"
        "extension String.StringInterpolation {\n"
        "    mutating func appendInterpolation(_ v: Int, width: Int) { appendLiteral(String(repeating: \"0\", count: width) + \"\\(v)\") }\n"
        "    mutating func appendInterpolation(twice v: () -> String) { appendLiteral(v() + v()) }\n"
        "}\n"
        "print(\"\\(n, width: 2) \\(twice: { \"ab\" }) \\(twice: { let q = n; return \"\\(q)\" })\")\n"
        "print(\"closure \\({ (a: Int) -> Int in if a > 1 { return a }; return 0 }(5)) \\(if: n)\")\n"
        "extension String.StringInterpolation {\n"
        "    mutating func appendInterpolation(if v: Int) { appendLiteral(\"if\\(v)\") }\n"
        "}\n" },
    { .name = "switch inside an interpolation", .src =
        "let n = 2\n"
        "let s = \"\\({ switch n { case 1: return \"one\"; case 2 where n > 1: return \"two\"; default: return \"many\" } }())\"\n"
        "print(s, \"\\({ () -> Int in var t = 0; for i in 0..<3 { t += i }; while t < 9 { t += 4 }; return t }())\")\n" },
    { .name = "regex literals", .src =
        "let r = /(\\d+)-(\\w+)/\n"
        "let q = #/a/b \"x\"/#\n"
        "if let m = \"12-ab\".wholeMatch(of: r) { print(m.1, m.2) }\n"
        "print(\"a/b \\\"x\\\"\".contains(q))\n"
        "print(\"a b c\".split(separator: /\\ /).count)\n"
        "let long = #/\n"
        "    (\\d+)   # digits\n"
        "    \\s*\n"
        "    [a-z]\n"
        "/#\n"
        "print(\"42  k\".firstMatch(of: long)!.1)\n" },
    { .name = "closures in conditions", .src =
        "let xs = [1, 2, 3]\n"
        "if (xs.contains { $0 > 2 }) { print(\"yes\") }\n"
        "if xs.allSatisfy({ $0 > 0 }), case let y = xs.count, y == 3 { print(\"all\") }\n"
        "for x in (xs.filter { $0 != 2 }) where x > 0 { print(x) }\n"
        "guard let first = (xs.first { $0 > 1 }) else { fatalError() }\n"
        "print(first)\n"
        "var i = 0\n"
        "while (xs.contains { $0 == i + 1 }) { i += 1 }\n"
        "repeat { i -= 1 } while (xs.contains { $0 == i })\n"
        "switch (xs.map { $0 * 2 }) { case [2, 4, 6]: print(\"match\"); default: print(\"none\") }\n"
        "print(i)\n" },
    { .name = "closures of every form", .mode = 56, .opt = true, .src =
        "import Dispatch\n"
        "final class Box { var v = 1; deinit { print(\"box gone\") } }\n"
        "func run<T>(_ f: () throws -> T) rethrows -> T { try f() }\n"
        "func two(a: (Int) -> Int, b: (Int) -> Int) -> Int { a(1) + b(2) }\n"
        "func many(_ f: () -> Void, then g: () -> Void, finally h: (Int, Int) -> Int) { f(); g(); print(h(3, 4)) }\n"
        "do {\n"
        "    let box = Box()\n"
        "    let weakly = { [weak box, k = box.v + 1, unowned(unsafe) other = box] () -> Int in (box?.v ?\? 0) + k + other.v }\n"
        "    let unowned = { [unowned box] in box.v }\n"
        "    print(weakly(), unowned())\n"
        "}\n"
        "print(two { $0 + 1 } b: { v in v * 2 })\n"
        "many { print(\"f\") } then: { print(\"g\") } finally: { a, b in a * b }\n"
        "print(run { 5 }, try run { () throws -> Int in 6 })\n"
        "let empty: () -> Void = { }\n"
        "let ignoring: (Int, Int) -> Int = { _, second in second }\n"
        "let typed = { (a: Int, _ b: inout Int) -> Void in b += a }\n"
        "let sendable: @Sendable (Int) -> Int = { @Sendable (x: Int) in x + 1 }\n"
        "var t = 1\n"
        "typed(4, &t)\n"
        "empty()\n"
        "print(ignoring(1, 2), t, sendable(1), { (xs: Int...) in xs.count }(1, 2, 3))\n"
        "print([3, 1, 2].sorted { $0 < $1 }.map { \"\\($0)\" }.joined(separator: \"-\"), [1].map { $0 }.first!)\n" },
    { .name = "closures called at once and stored", .src =
        "let a = { 3 }()\n"
        "let b: Int = {\n"
        "    let q = a\n"
        "    return q * 2\n"
        "}()\n"
        "struct S { var f: (Int) -> Int; var g: ((Int) -> Int)? }\n"
        "let s = S(f: { $0 + 1 }, g: nil)\n"
        "print(a, b, s.f(1), (s.f)(2), s.g?(1) ?\? -1, S(f: { $0 }) { $0 * 9 }.g!(3))\n"
        "({ print(\"called\") })()\n"
        "let list = [{ 1 }, { 2 }]\n"
        "print(list[1](), list.map { $0() })\n" },
    { .name = "lines that could join", .mode = 56, .opt = true, .src =
        "struct P { static let zero = P(); func show() -> Int { print(\"zero\"); return 1 } }\n"
        "func f() -> Int { print(\"f\"); return 1 }\n"
        "func g(_ x: Int) { print(\"g\", x) }\n"
        "func h(flag: Bool) {\n"
        "    var a = 1, b = 2\n"
        "    let c = a\n"
        "    ;(a, b) = (b, a)\n"
        "    _ = c\n"
        "    ;[1, 2].forEach { print($0) }\n"
        "    let d = b;\n"
        "    { print(\"block\", d) }();\n"
        "    if flag {\n"
        "        return;\n"
        "    }\n"
        "    g(a)\n"
        "    let e = f;\n"
        "    (f)()\n"
        "    _ = e;\n"
        "    -a\n"
        "    return;\n"
        "}\n"
        "h(flag: false)\n"
        "h(flag: true)\n"
        "let open = 3, final = 4\n"
        "_ = open; _ = final\n"
        "print(open + final)\n" },
    { .name = "accessors and observers", .mode = 56, .opt = true, .src =
        "struct S {\n"
        "    var a = 1 { willSet { print(\"will\", newValue) } didSet(old) { print(\"did\", old) } }\n"
        "    var b: Int { a * 2 }\n"
        "    var c: Int { get { a } set(v) { a = v + 1 } }\n"
        "    var d: Int { get { a } nonmutating set { print(\"set\", newValue) } }\n"
        "    private(set) var e = 0 { didSet { print(\"e\") } }\n"
        "    static var count: Int { 5 }\n"
        "    static var stored: Int { get { 6 } set { print(newValue) } }\n"
        "    lazy var late: Int = { print(\"late\"); return 9 }()\n"
        "    subscript(i: Int) -> Int { a + i }\n"
        "    subscript(row r: Int, col c: Int = 2) -> Int { get { r * c } set { a = newValue } }\n"
        "    static subscript(name: String) -> String { name + \"!\" }\n"
        "    subscript<T: Sequence>(seq s: T) -> [T.Element] where T.Element: Comparable { s.sorted() }\n"
        "    mutating func bump() { e += 1 }\n"
        "}\n"
        "var s = S()\n"
        "s.a = 5\n"
        "s.c = 7\n"
        "s.d = 1\n"
        "s.bump()\n"
        "S.stored = 8\n"
        "print(s.b, s.c, s.e, S.count, s[3], s[row: 2], s[row: 2, col: 5], S[\"hi\"], s[seq: [3, 1]])\n"
        "s[row: 0] = 40\n"
        "print(s.a, s.late, s.late)\n" },
    { .name = "getters that start with an accessor word", .src =
        "func get(_ f: () -> Int) -> Int { f() }\n"
        "func set() -> Int { 4 }\n"
        "struct S {\n"
        "    var a: Int { get { get { 3 } } }\n"
        "    var b: Int { get { set() } }\n"
        "    subscript(i: Int) -> Int { get { set() + i } }\n"
        "}\n"
        "print(S().a, S().b, S()[1])\n" },
    { .name = "accessor effects", .src =
        "enum E: Error { case bad(Int) }\n"
        "struct S {\n"
        "    var v: Int { get throws { throw E.bad(1) } }\n"
        "    var w: Int { get async { 2 } }\n"
        "    var x: Int { get async throws(E) { throw .bad(3) } }\n"
        "    subscript(i: Int) -> Int { get async throws { if i > 1 { throw E.bad(i) }; return i } }\n"
        "}\n"
        "do { _ = try S().v } catch { print(error) }\n"
        "print(await S().w)\n"
        "do { _ = try await S().x } catch { let e: E = error; print(e) }\n"
        "print((try? await S()[1]) ?\? 0, (try? await S()[2]) as Any)\n" },
    { .name = "coroutine accessors", .src =
        "struct S {\n"
        "    var store = [1, 2]\n"
        "    var first: Int {\n"
        "        _read { yield store[0] }\n"
        "        _modify { yield &store[0]; print(\"modified\") }\n"
        "    }\n"
        "}\n"
        "var s = S()\n"
        "s.first += 5\n"
        "print(s.first)\n" },
    { .name = "errors", .opt = true, .src =
        "enum E: Error, Equatable { case a(Int), b, c(code: Int, String) }\n"
        "struct Other: Error { }\n"
        "func f(_ i: Int) throws(E) -> Int {\n"
        "    if i > 2 { throw .a(i) }\n"
        "    if i == 1 { throw .b }\n"
        "    if i == 2 { throw .c(code: 7, \"x\") }\n"
        "    return i\n"
        "}\n"
        "for i in 0..<5 {\n"
        "    do { print(try f(i)) }\n"
        "    catch .a(let n) where n > 3 { print(\"big\", n) }\n"
        "    catch .c(code: let c, let s) { print(c, s) }\n"
        "    catch { print(error) }\n"
        "}\n"
        "func g(_ i: Int) throws -> Int { if i == 0 { throw Other() }; return try f(i) }\n"
        "for i in 0..<4 {\n"
        "    do { print(try g(i) + (try g(i))) }\n"
        "    catch is Other { print(\"other\") }\n"
        "    catch E.b, E.a { print(\"a or b\") }\n"
        "    catch let e as E where e != .b { print(\"E\", e) }\n"
        "    catch { print(\"never\", error) }\n"
        "}\n"
        "do throws(E) { _ = try f(1) } catch { let e: E = error; print(e) }\n"
        "print(try? f(1) as Any, try! f(0), (try? f(0)) ?\? 9, (try? f(1)) == nil)\n"
        "func h(_ body: () throws -> Void) rethrows { try body() }\n"
        "h { print(\"no throw\") }\n" },
    { .name = "if and switch expressions", .opt = true, .src =
        "func f(_ i: Int) -> String { switch i { case 0: \"zero\"; case 1, 2: \"few\"; default: \"many\" } }\n"
        "func g(_ b: Bool, _ c: Bool) -> Int { if b { 1 } else if c { 2 } else { 3 } }\n"
        "let a = if f(0) == \"zero\" { 1 } else { 2 }\n"
        "let b: Double = switch a { case 1: 1.5; default: 0 }\n"
        "var c = 0\n"
        "c = if a > 0 { 10 } else { 20 }\n"
        "let d = { if a > 0 { \"one\" } else { \"other\" } }()\n"
        "let e: Int? = if a == 5 { 1 } else { nil }\n"
        "let x: Any = if a > 0 { \"s\" } else { 3 }\n"
        "print(a, b, c, d, e as Any, x, f(2), f(9), g(false, true), g(false, false))\n" },
    { .name = "patterns", .opt = true, .src =
        "enum Shape { case circle(r: Double), rect(Int, Int), line(from: (Int, Int), to: (Int, Int)), none; indirect case both(Shape, Shape) }\n"
        "func show(_ s: Shape?) -> String {\n"
        "    switch s {\n"
        "    case .circle(r: let r)? where r > 2: return \"big \\(r)\"\n"
        "    case .some(.circle(let r)): return \"circle \\(r)\"\n"
        "    case let .rect(w, h)? where w == h: return \"square \\(w)\"\n"
        "    case .rect(1...3, var h)?: h += 1; return \"low \\(h)\"\n"
        "    case .rect?: return \"rect\"\n"
        "    case .line(from: (let a, _), to: (_, let b)): return \"line \\(a) \\(b)\"\n"
        "    case .both(.none, _), .both(_, .none): return \"half\"\n"
        "    case Shape.both?: return \"both\"\n"
        "    case .some(Shape.none): return \"nothing\"\n"
        "    case nil: return \"nil\"\n"
        "    }\n"
        "}\n"
        "let all: [Shape?] = [.circle(r: 3), .circle(r: 1), .rect(4, 4), .rect(2, 9), .rect(8, 9), .line(from: (1, 2), to: (3, 4)),\n"
        "                     .both(.none, .circle(r: 1)), .both(.rect(1, 1), .circle(r: 1)), Shape.none, nil]\n"
        "for s in all { print(show(s)) }\n"
        "for case let .rect(w, h)? in all where w < h { print(w, h) }\n"
        "for case let s? in all { if case .circle = s { print(\"c\") } }\n"
        "let point = (x: 1, y: (2, \"q\"))\n"
        "let (px, (py, ps)) = point\n"
        "if case (x: 1, y: (let q, \"q\")) = point { print(px, py, ps, q) }\n"
        "let value: Any = [1, 2]\n"
        "switch value {\n"
        "case is String: print(\"string\")\n"
        "case let i as Int: print(i)\n"
        "case let l as [Int] where l.count == 2: print(\"list\", l)\n"
        "default: print(\"?\")\n"
        "}\n"
        "switch 5 { case ..<0: print(\"neg\"); case 0, 1: print(\"small\"); case let x where x % 2 == 1: print(\"odd\"); case _: print(\"even\") }\n"
        "guard case .rect(let w, _)? = all[3], var h = Optional(w), w > 1 else { fatalError() }\n"
        "h += 1\n"
        "print(h)\n"
        "while case let n? = Optional(h), n < 9 { h += 3 }\n"
        "print(h)\n" },
    { .name = "labels and jumps", .opt = true, .src =
        "outer: for i in 0..<4 {\n"
        "    inner: for j in 0..<4 {\n"
        "        if j == 2 { continue outer }\n"
        "        if i == 2 { break outer }\n"
        "        switch j { case 0: break; default: break inner }\n"
        "        print(i, j)\n"
        "    }\n"
        "}\n"
        "check: if true { if 1 < 2 { break check }; print(\"no\") }\n"
        "again: while true { repeat { break again } while true }\n"
        "block: do { print(\"in\"); break block }\n"
        "sw: switch 1 { case 1: for _ in 0..<3 { break sw }; print(\"no\"); default: print(\"no\") }\n"
        "switch 1 { case 1: print(\"one\"); fallthrough; case 2: print(\"two\"); default: print(\"no\") }\n"
        "func f() { defer { print(\"d1\") }; defer { print(\"d2\"); print(\"d3\") }; print(\"body\") }\n"
        "f()\n" },
    { .name = "unknown default", .src =
        "import Foundation\n"
        "func f(_ r: ComparisonResult) -> Int {\n"
        "    switch r {\n"
        "    case .orderedAscending: return 1\n"
        "    case .orderedSame: return 2\n"
        "    case .orderedDescending: return 3\n"
        "    @unknown default: return 4\n"
        "    }\n"
        "}\n"
        "print(f(.orderedSame), f(\"a\".compare(\"b\")))\n" },
    { .name = "conditional compilation", .flags = { "-D", "FLAG" }, .src =
        "#if FLAG && !OTHER\n"
        "print(\"flag\")\n"
        "#elseif os(Linux) || arch(x86_64)\n"
        "print(\"linux\")\n"
        "#else\n"
        "print(\"else\")\n"
        "#endif\n"
        "#if swift(>=5.9) && compiler(>=6) && canImport(Foundation, _version: 1)\n"
        "import Foundation\n"
        "#endif\n"
        "#if hasFeature(NoSuchFeature) || hasAttribute(nonsense)\n"
        "print(\"nonsense\")\n"
        "#endif\n"
        "struct S {\n"
        "    #if FLAG\n"
        "    var a = 1\n"
        "    #if OTHER\n"
        "    var b = 2\n"
        "    #else\n"
        "    var b: String { \"b\" }\n"
        "    #endif\n"
        "    #else\n"
        "    var a = 3\n"
        "    #endif\n"
        "    func f() -> Int {\n"
        "        #if FLAG\n"
        "        let q = 5\n"
        "        #else\n"
        "        let q = 6\n"
        "        #endif\n"
        "        #if false\n"
        "        #endif\n"
        "        return q\n"
        "    }\n"
        "}\n"
        "enum E {\n"
        "    case x\n"
        "    #if FLAG\n"
        "    case y\n"
        "    #endif\n"
        "}\n"
        "func g(_ e: E) -> Int {\n"
        "    switch e {\n"
        "    case .x: return 1\n"
        "    #if FLAG\n"
        "    case .y: return 2\n"
        "    #else\n"
        "    case .z: return 3\n"
        "    #endif\n"
        "    }\n"
        "}\n"
        "print(S().a, S().b, S().f(), g(.y))\n" },
    { .name = "conditional members in a chain", .flags = { "-D", "FLAG" }, .src =
        "struct V {\n"
        "    var t = \"\"\n"
        "    func add(_ s: String) -> V { V(t: t + s) }\n"
        "    func wrap(_ f: (V) -> V) -> V { f(self).add(\")\") }\n"
        "}\n"
        "let v = V()\n"
        "    .add(\"a\")\n"
        "    #if FLAG\n"
        "    .add(\"b\")\n"
        "    .wrap { $0.add(\"(\") }\n"
        "    #if NESTED\n"
        "    .add(\"n\")\n"
        "    #else\n"
        "    .add(\"m\")\n"
        "    #endif\n"
        "    #else\n"
        "    .add(\"c\")\n"
        "    #endif\n"
        "    .add(\"d\")\n"
        "print(v.t)\n"
        "func f() -> String {\n"
        "    V()\n"
        "    #if NESTED\n"
        "        .add(\"x\")\n"
        "    #endif\n"
        "        .add(\"y\").t\n"
        "}\n"
        "print(f())\n" },
    { .name = "availability", .src =
        "@available(macOS 10.15, iOS 13, *)\n"
        "struct A { var v = 1 }\n"
        "@available(*, deprecated, renamed: \"newer(_:)\", message: \"use \\\"newer\\\"\")\n"
        "func older(_ x: Int) -> Int { x }\n"
        "@available(swift 5.0)\n"
        "@available(macOS, introduced: 10.15, obsoleted: 99.0)\n"
        "func newer(_ x: Int) -> Int { x + 1 }\n"
        "if #available(macOS 11, iOS 14, *), 1 < 2 { print(\"new\") } else { print(\"old\") }\n"
        "if #unavailable(macOS 11, iOS 14) { print(\"old\") } else { print(\"new\") }\n"
        "func f() -> Int { guard #available(macOS 12, *) else { return 0 }; return A().v }\n"
        "@available(macOS, unavailable)\n"
        "func never() { }\n"
        "print(f(), newer(1))\n" },
    { .name = "generics", .opt = true, .src =
        "protocol Shape<Unit> { associatedtype Unit: Comparable = Int; associatedtype Sub: Shape where Sub.Unit == Unit; var size: Unit { get }; var sub: Sub? { get } }\n"
        "struct Sq: Shape { typealias Sub = Sq; var size = 2; var sub: Sq? { size > 1 ? Sq(size: size - 1) : nil } }\n"
        "struct Pair<A, B: Equatable> where A: Hashable {\n"
        "    let a: A, b: B\n"
        "    struct Inner<C> { var c: C; var a: A }\n"
        "    func map<T>(_ f: (A) throws -> T) rethrows -> Pair<T, B> where T: Hashable { Pair<T, B>(a: try f(a), b: b) }\n"
        "    typealias Swapped = Pair<B, A> where A: Equatable, B: Hashable\n"
        "    typealias Of<X> = [X: B] where X: Hashable\n"
        "}\n"
        "extension Pair where A == Int, B: CustomStringConvertible { var text: String { \"\\(a):\\(b.description)\" } }\n"
        "extension Pair: Equatable where A: Equatable { }\n"
        "extension [Int] { func total() -> Int { reduce(0, +) } }\n"
        "extension Dictionary<String, Int>.Keys { func big() -> Int { count * 100 } }\n"
        "func largest<S: Shape>(_ s: S) -> S.Unit where S.Unit: AdditiveArithmetic, S.Sub == S { max(s.size, s.sub?.size ?\? S.Unit.zero) }\n"
        "func any(_ s: any Shape<Int>, _ t: some Shape<Int>) -> Int { s.size + t.size }\n"
        "func opaque() -> some Collection<Int> & BidirectionalCollection { [1, 2, 3] }\n"
        "let p = Pair(a: 1, b: \"x\")\n"
        "print(p.map { $0 + 1 }.text, p == p, [1, 2].total(), [\"a\": 1].keys.big(), largest(Sq()), any(Sq(), Sq(size: 5)))\n"
        "print(Pair<Int, String>.Inner<[Int]>(c: [1], a: 3).c, opaque().last!, Pair<Int, Int>.Swapped(a: 1, b: 2).b, [Pair<Int, Int>]().count)\n"
        "let d: Pair<Int, Int>.Of<String> = [\"k\": 4]\n"
        "print(d[\"k\"]!, Array<Optional<Int>>([1, nil]).count, Dictionary<String, [Int]>(minimumCapacity: 3).isEmpty)\n" },
    { .name = "parameter packs", .src =
        "func each<each T: CustomStringConvertible>(_ value: repeat each T) -> [String] {\n"
        "    var out: [String] = []\n"
        "    repeat out.append((each value).description)\n"
        "    for v in repeat each value { out.append(\"\\(v)\") }\n"
        "    return out\n"
        "}\n"
        "func pairs<each A, each B>(_ a: (repeat each A), _ b: (repeat each B)) -> (repeat (each A, each B)) {\n"
        "    (repeat (each a, each b))\n"
        "}\n"
        "struct Tup<each E> { var e: (repeat each E); init(_ e: repeat each E) { self.e = (repeat each e) } }\n"
        "print(each(1, \"a\", 2.5), Tup(1, \"b\").e.1, Tup<Int, String>(3, \"c\").e.0)\n"
        "func both<each A>(_ a: (repeat each A), _ b: repeat each A, c: [(repeat each A)] = []) -> (Int, repeat each A) { (c.count, repeat each a) }\n"
        "print(pairs((1, true), (\"z\", 2)), both((1, \"b\"), 2, \"c\"))\n"
        "typealias Fn<each A> = (repeat each A) -> (repeat (each A)?)\n"
        "struct Box<T> { var t: T }\n"
        "let fn: Fn<Int, String> = { ($0, $1) }\n"
        "func box<each A>(_ a: repeat each A) -> Box<(repeat each A)> { Box(t: (repeat each a)) }\n" },
    { .name = "value generics and inline arrays", .flags = { "-target", "arm64-apple-macosx26.0" }, .src =
        "struct Ring<let N: Int, T> { static var size: Int { N }; var t: T }\n"
        "extension Ring where N == 4 { var four: String { \"four\" } }\n"
        "let r = Ring<4, String>(t: \"x\")\n"
        "let a: [3 of Int] = [1, 2, 3]\n"
        "let b: InlineArray<2, Int> = [4, 5]\n"
        "var sum = 0\n"
        "for i in a.indices { sum += a[i] }\n"
        "print(Ring<4, String>.size, r.four, sum, b[1], a.count)\n" },
    { .name = "noncopyable and ownership", .src =
        "struct File: ~Copyable {\n"
        "    let id: Int\n"
        "    consuming func close() { print(\"close\", id); discard self }\n"
        "    borrowing func peek() -> Int { id }\n"
        "    deinit { print(\"deinit\", id) }\n"
        "}\n"
        "protocol Holder: ~Copyable { mutating func set(_ x: consuming Int) }\n"
        "func take(_ f: consuming File) -> Int { f.id }\n"
        "func look(_ f: borrowing File, _ n: inout Int, _ g: __owned String) { n += f.peek() }\n"
        "func wrap<T: ~Copyable>(_ t: consuming T) -> Wrapper<T> { Wrapper(t: t) }\n"
        "struct Wrapper<T: ~Copyable>: ~Copyable { var t: T }\n"
        "extension Wrapper: Copyable where T: Copyable { }\n"
        "var n = 1\n"
        "do { let f = File(id: 3); look(f, &n, \"g\"); f.close() }\n"
        "func moves() { let g = File(id: 4); let moved = consume g; print(take(moved)) }\n"
        "moves()\n"
        "let s = \"abc\"\n"
        "let t = copy s\n"
        "print(t, wrap(5).t)\n" },
    { .name = "actors and isolation", .opt = true, .src =
        "actor Counter {\n"
        "    var n = 0\n"
        "    nonisolated let id = 7\n"
        "    nonisolated(unsafe) var loose = 1\n"
        "    func add(_ k: Int = 1) async -> Int { n += k; return n }\n"
        "    nonisolated func plain() -> Int { id }\n"
        "    func with<T: Sendable>(_ f: @Sendable (isolated Counter) async throws -> T) async rethrows -> T { try await f(self) }\n"
        "}\n"
        "@globalActor actor Own { static let shared = Own() }\n"
        "@MainActor final class Model { var v = 1; nonisolated init() { }; @Own func own() -> Int { 3 } }\n"
        "@MainActor func update(_ m: Model) { m.v += 1 }\n"
        "func isolatedTo(_ a: isolated (any Actor)? = #isolation) -> Bool { a != nil }\n"
        "nonisolated(unsafe) var global = 1\n"
        "let c = Counter()\n"
        "let m = Model()\n"
        "update(m)\n"
        "async let one = c.add()\n"
        "async let two = c.add(5)\n"
        "let sum = await one + two\n"
        "global += 1\n"
        "print(sum > 6, c.plain(), await c.n, await m.own(), m.v, global, isolatedTo())\n"
        "print(await c.with { (me: isolated Counter) -> Int in me.n += 1; return me.n })\n"
        "let task = Task { @MainActor [m] in m.v += 1; return m.v }\n"
        "print(await task.value)\n"
        "let r = await withTaskGroup(of: Int.self) { g in for i in 1...3 { g.addTask { i * i } }; var t = 0; for await v in g { t += v }; return t }\n"
        "print(r)\n" },
    { .name = "async sequences", .src =
        "struct Ticks: AsyncSequence, AsyncIteratorProtocol {\n"
        "    typealias Element = Int\n"
        "    var n = 0\n"
        "    mutating func next() async throws -> Int? { n += 1; return n > 3 ? nil : n }\n"
        "    func makeAsyncIterator() -> Ticks { self }\n"
        "}\n"
        "for try await t in Ticks() where t != 2 { print(t) }\n"
        "for try await case let t in Ticks() { print(t); if t == 1 { break } }\n"
        "let s = AsyncStream<Int?> { c in c.yield(1); c.yield(nil); c.yield(3); c.finish() }\n"
        "for await case let v? in s { print(v) }\n" },
    { .name = "classes", .mode = 5, .src =
        "class Base {\n"
        "    class var kind: String { \"base\" }\n"
        "    static let shared = Base()\n"
        "    var v: Int\n"
        "    required init(v: Int) { self.v = v }\n"
        "    convenience init() { self.init(v: 1) }\n"
        "    init?(text: String) { guard let v = Int(text) else { return nil }; self.v = v }\n"
        "    func f() -> String { \"base f\" }\n"
        "    fileprivate func hidden() -> Int { v }\n"
        "    deinit { print(\"gone\", v) }\n"
        "}\n"
        "final class Sub: Base {\n"
        "    override class var kind: String { \"sub\" + super.kind }\n"
        "    override var v: Int { didSet { print(\"v\", oldValue) } }\n"
        "    weak var friend: Base?\n"
        "    unowned let owner: Base\n"
        "    unowned(unsafe) let loose: Base\n"
        "    init(owner: Base) { self.owner = owner; loose = owner; super.init(v: 2) }\n"
        "    required init(v: Int) { fatalError() }\n"
        "    override func f() -> String { \"sub \" + super.f() }\n"
        "}\n"
        "do {\n"
        "    let b = Base(text: \"5\")\n"
        "    let s = Sub(owner: b!)\n"
        "    s.friend = b\n"
        "    s.v = 9\n"
        "    print(type(of: s as Base).kind, s.f(), s.friend?.v ?\? 0, s.owner.hidden(), s.loose === b!, Base(text: \"x\") == nil)\n"
        "}\n"
        "struct U { let v: Int!; init!(v: Int) { if v < 0 { return nil }; self.v = v } }\n"
        "let u: U! = U(v: 3)\n"
        "print(u.v + 1, U(v: -1) == nil)\n" },
    { .name = "objective c", .src =
        "import Foundation\n"
        "@objc protocol Greeter { func greet() -> String; @objc optional func bye() -> String; @objc optional var name: String { get } }\n"
        "@objc(MyThing) class Thing: NSObject, Greeter {\n"
        "    @objc dynamic var count = 0\n"
        "    @objc(sayTo:with:) func say(to a: String, with b: Int) -> String { a + \"\\(b)\" }\n"
        "    func greet() -> String { \"hi\" }\n"
        "    @IBAction func tap(_ sender: Any?) { }\n"
        "    @NSCopying var text: NSString = \"t\"\n"
        "}\n"
        "let t = Thing()\n"
        "let g: any Greeter = t\n"
        "print(NSStringFromClass(Thing.self), g.greet(), g.bye?() ?\? \"none\", g.name ?\? \"no name\", t.say(to: \"a\", with: 1))\n"
        "let o = t.observe(\\.count, options: [.new]) { _, c in print(\"changed\", c.newValue!) }\n"
        "t.count = 4\n"
        "withExtendedLifetime(o) { }\n"
        "print(t.responds(to: NSSelectorFromString(\"sayTo:with:\")))\n" },
    { .name = "key paths", .opt = true, .src =
        "struct Q { var a: [Int] = [1, 2]; var s: S? = S(); var t = (1, \"t\"); subscript(k k: String) -> Int { get { k.count } set { } } }\n"
        "struct S { var n = 4; var m: [String: Int] = [\"x\": 8] }\n"
        "let q = Q()\n"
        "print(q[keyPath: \\Q.a[1]], q[keyPath: \\.s?.n] as Any, q[keyPath: \\Q.s!.m[\"x\"]] as Any, q[keyPath: \\Q.t.1], q[keyPath: \\Q.[k: \"abc\"]])\n"
        "print([Q(), Q()].map(\\.a.count), [1, 2].map(\\.self), q[keyPath: \\Q.a.first?.magnitude] as Any)\n"
        "let w: WritableKeyPath<Q, Int> = \\.a[0]\n"
        "var z = Q()\n"
        "z[keyPath: w] += 10\n"
        "print(z.a, (\\Q.a as KeyPath<Q, [Int]>) == \\Q.a, [[1], []].filter(\\.isEmpty).count)\n"
        "let k = \\[Int].count\n"
        "let l = \\Array<Int>.[0]\n"
        "print([5, 6][keyPath: k], [5, 6][keyPath: l], Optional(3)[keyPath: \\Int?.?.description] as Any)\n" },
    { .name = "optional chaining", .src =
        "final class N { var next: N?; var v: Int; var f: ((Int) -> Int)?; var list: [Int]? = [1]; init(_ v: Int, _ n: N? = nil) { self.v = v; next = n } }\n"
        "let n: N? = N(1, N(2, N(3)))\n"
        "print(n?.next?.next?.v as Any, n?.next!.v as Any, (n?.next)!.v, n?.next?.next?.next?.v as Any)\n"
        "n?.next?.v = 7\n"
        "n?.f = { $0 + 1 }\n"
        "n!.next!.list?[0] += 4\n"
        "print(n!.next!.v, n?.f?(1) as Any, n?.list?.first.map { $0 + 1 } as Any, n!.next!.list![0], (n?.list)?.count as Any)\n"
        "let deep: Int?\? = 3\n"
        "print(deep!!, deep?\?.description as Any, (deep as? Int) ?\? 0)\n" },
    { .name = "names in backticks", .src =
        "enum `enum` { case `default`, `self`, some, `case`(`in`: Int); static let `class` = 1 }\n"
        "struct `struct` { var `var` = 1, `let` = 2; func `func`(`in` `for`: Int, `inout`: Int) -> Int { `for` + `inout` + `var` }; init() { }; static func `init`() -> Int { 77 } }\n"
        "let s = `struct`()\n"
        "print(s.var, s.func(in: 1, `inout`: 2), `enum`.default, `enum`.`self`, `enum`.class, `enum`.case(in: 3), `struct`.`init`())\n"
        "func `raw name`(_ x: Int) -> Int { x + 1 }\n"
        "print(`raw name`(1))\n"
        "let `repeat` = 3, `Any` = 4\n"
        "print(`repeat` + `Any`)\n"
        "if case .case(in: let v) = `enum`.case(in: 9) { print(v) }\n"
        "func label(for: Int, in x: Int, where: Int = 1) -> Int { `for` + x + `where` }\n"
        "print(label(for: 1, in: 2))\n"
        "let f = label(for:in:where:)\n"
        "print(f(1, 2, 3))\n" },
    { .name = "types of every kind", .src =
        "typealias F = @Sendable (_ a: Int, inout [String: [Int]?]) throws -> ((Int) -> Int)?\n"
        "typealias T = (x: Int, y: (String, Bool), z: ())\n"
        "typealias M = (any Error).Type\n"
        "protocol P { }; protocol Q { }\n"
        "struct A: P, Q { struct B { struct C { var v = 1 } } }\n"
        "func f(_ x: any P & Q, _ m: any P.Type, _ n: (any P).Type, _ o: (any P & Q)?, _ e: ((Int) -> Void)?) -> String { \"\\(x is A) \\(m) \\(n) \\(o != nil) \\(e != nil)\" }\n"
        "func auto(_ x: @autoclosure () -> Int, _ esc: @escaping @autoclosure () -> String) -> () -> String { print(x()); return esc }\n"
        "func c(_ g: @convention(c) (Int32) -> Int32) -> Int32 { g(4) }\n"
        "let ff: F = { a, d in d[\"k\"] = [a]; return { $0 + a } }\n"
        "var dict: [String: [Int]?] = [:]\n"
        "print(try ff(3, &dict)!(4), dict[\"k\"]!! as [Int], f(A(), A.self, (any P).self, nil, { _ in }), auto(5, \"lazy\")())\n"
        "let t: T = (1, (\"s\", true), ())\n"
        "let i: A.B.C = .init(), arr: [[Int]?]? = [[1], nil], mt: [any P.Type] = [A.self]\n"
        "print(t.y.0, i.v, arr!.count, mt.count, c { $0 * 2 }, M.self, [Int].self, Int?.self, [String: Int].Type.self, (Int, String).self, (() -> Void).self)\n"
        "let fn: (Int) -> (Int) -> Int = { a in { b in a - b } }\n"
        "print(fn(5)(3), ((Int) -> Int).self, Array<(Int, Int)>.self)\n" },
    { .name = "enums", .src =
        "indirect enum Tree<T> { case leaf, node(Tree, T, Tree) }\n"
        "enum Raw: String, CaseIterable, Sendable { case a = \"A\", b, c = \"sea\" }\n"
        "enum Num: Int { case neg = -5, next, big = 1_000, hex = 0x7ff }\n"
        "enum Fn { case f((Int) -> Int), g(Int = 3, b: String? = nil), h }\n"
        "func sum(_ t: Tree<Int>) -> Int { switch t { case .leaf: 0; case let .node(l, v, r): sum(l) + v + sum(r) } }\n"
        "print(sum(.node(.node(.leaf, 1, .leaf), 2, .leaf)), Raw.allCases.map(\\.rawValue), Num.next.rawValue, Num.hex.rawValue)\n"
        "if case .g(let a, b: let b) = Fn.g() { print(a, b as Any) }\n"
        "if case .f(let f) = Fn.f({ $0 * 2 }) { print(f(4)) }\n"
        "if case .h = Fn.h { print(\"h\") }\n" },
    { .name = "casts", .src =
        "class A { }; class B: A { var v = 3 }\n"
        "let x: Any = B()\n"
        "let a = x as! A\n"
        "print((a as? B)?.v ?\? 0, x is A, (x as? Int) == nil, (a as! B).v + 1, !(x is Int), (x as? B)!.v < 5 && x is B)\n"
        "let n = 3\n"
        "print((n as Int) < 4, n as Int + 1, Double(n) as Double / 2, [1, 2] as Set<Int> == [2, 1], (\"a\" as Any) as? String as Any)\n"
        "let c = n > 2 ? x as? B : nil\n"
        "print(c!.v, (n as Int?)! & 1, (n as Any as? Int)! << 2)\n" },
    { .name = "inout, pointers and assignment", .src =
        "func swap2(_ a: inout Int, _ b: inout [Int]) { (a, b[0]) = (b[0], a) }\n"
        "var a = 1, b = [2, 3], t = (0, \"q\")\n"
        "swap2(&a, &b)\n"
        "t.0 += 5; t.1 = \"w\"\n"
        "(a, _) = (a * 2, 0)\n"
        "withUnsafeMutablePointer(to: &a) { $0.pointee = ($0.pointee + 1) * 2 }\n"
        "let r = withUnsafeBytes(of: &a) { $0.count }\n"
        "print(a, b, t, r, ~a & 0xff, -a.magnitude.description.count, a.advanced(by: -1))\n"
        "var m: [String: [Int]] = [:]\n"
        "m[\"x\", default: []].append(1)\n"
        "m[\"x\"]?[0] -= 5\n"
        "_ = m.removeValue(forKey: \"y\")\n"
        "print(m, b.withUnsafeBufferPointer { p in p[0] + p[1] })\n" },
    { .name = "nested types, extensions and access", .flags = { "-package-name", "kit" }, .src =
        "public struct Outer {\n"
        "    public internal(set) var a = 1\n"
        "    fileprivate private(set) var b = 2\n"
        "    package var c: Int { 3 }\n"
        "    internal enum Kind: Equatable { case one, two(Outer.Inner) ; static func make() -> Self { .two(.init()) } }\n"
        "    @usableFromInline internal struct Inner: Equatable { @usableFromInline init() { }; @inlinable var v: Int { 8 } }\n"
        "    @discardableResult public mutating func change() -> Self { a += 1; b += 1; return self }\n"
        "    @inline(__always) public static func + (l: Self, r: Self) -> Int { l.a + r.a }\n"
        "}\n"
        "private extension Outer { static var made: Kind { .make() } }\n"
        "extension Outer: CustomStringConvertible { public var description: String { \"\\(a)/\\(b)/\\(c)\" } }\n"
        "@frozen public enum Side { case left, right }\n"
        "@dynamicMemberLookup @dynamicCallable struct Dyn {\n"
        "    subscript(dynamicMember m: String) -> String { m }\n"
        "    func dynamicallyCall(withArguments a: [Int]) -> Int { a.count }\n"
        "}\n"
        "struct Fun { func callAsFunction(x: Int) -> Int { x } }\n"
        "var o = Outer()\n"
        "o.change()\n"
        "print(o, Outer.made == .two(.init()), o + o, Dyn().hello, Dyn()(1, 2), Fun()(x: 5), Side.left)\n" },
    { .name = "wrappers and builders left alone", .src =
        "@propertyWrapper struct Clamp { var v: Int; let r: ClosedRange<Int>; init(wrappedValue: Int, _ r: ClosedRange<Int>) { self.r = r; v = min(max(wrappedValue, r.lowerBound), r.upperBound) }\n"
        "    var wrappedValue: Int { get { v } set { v = min(max(newValue, r.lowerBound), r.upperBound) } }\n"
        "    var projectedValue: String { \"\\(r)\" } }\n"
        "@resultBuilder enum List { static func buildBlock(_ x: Int...) -> [Int] { x }; static func buildOptional(_ x: [Int]?) -> Int { x?.count ?\? 0 } }\n"
        "struct S { @Clamp(0...10) var a = 50; @Clamp(1...2) var b: Int = 0; @List var l: [Int] { 1; a; if a > 5 { 3; 4 } } }\n"
        "func list(@List _ f: () -> [Int]) -> [Int] { f() }\n"
        "var s = S()\n"
        "print(s.a, s.b, s.$a, s.l, list { 7; 8 })\n"
        "s.a = -3\n"
        "print(s.a)\n"
        "func par(@Clamp(0...3) x: Int) -> (Int, String) { (x, $x) }\n"
        "print(par(x: 9))\n" },
    { .name = "macros in use", .src =
        "print(#line, #function, #column > 0, (#file as String).isEmpty, #fileID.contains(\"/\"))\n"
        "#warning(\"a warning \\\"quoted\\\"\")\n"
        "func f(line: Int = #line, name: StaticString = #function) -> Int { line * 0 + 1 }\n"
        "print(f())\n"
        "struct S { let where_ = #function; func g() -> String { #function } }\n"
        "print(S().where_, S().g())\n" },
    { .name = "numbers and literals", .src =
        "print(1_000, 0xFF, 0b101, 0o17, 1e3, 1.5e-2, 0x1p4, -5, +5, 5.description, 5.0.rounded(), (-5).magnitude, -5.magnitude)\n"
        "print(\"\\u{1F1E9}\\u{1F1EA}\".count, true, nil as Int? as Any, [1, 2,], [\"a\": 1,].count, [:] as [Int: Int], ([] as [Int]).count)\n"
        "let c: Character = \"x\", s: Set = [1], t = (1), u = (a: 1, 2)\n"
        "print(c, s, t, u.a, u.1, ().self, (1, 2).0)\n"
        "print(1...2, (1...).lowerBound, ..<3 ~= 2, !true, ~5, 7 % 3)\n" },
    { .name = "functions with everything", .src =
        "@MainActor @discardableResult\n"
        "func all<T, U: Collection>(_ a: T, b c: U, d: Int..., e: inout Int, f: @MainActor (Int) async throws -> Void = { _ in }, _ g: (() -> T)? = nil) async throws -> (T, U.Element?) where U.Element: Equatable, U.Index == Int {\n"
        "    try await f(d.count)\n"
        "    e += d.reduce(0, +)\n"
        "    return (g?() ?\? a, c.first)\n"
        "}\n"
        "@MainActor func callAll() async throws {\n"
        "    var e = 1\n"
        "    print(try await all(1, b: [2], d: 3, 4, e: &e) { print(\"f\", $0) }, e)\n"
        "    try await all(\"x\", b: [2.5], e: &e, { \"y\" })\n"
        "}\n"
        "try await callAll()\n"
        "func outer(_ n: Int) -> Int { func inner(_ k: Int) -> Int { k == 0 ? 0 : k + inner(k - 1) }; struct L { var q = 2 }; return inner(n) * L().q }\n"
        "print(outer(4))\n"
        "func defaults(_ x: Int = { 1 + 1 }(), y: [Int] = [1], z: String = \"a\\(1)\") -> String { \"\\(x)\\(y)\\(z)\" }\n"
        "print(defaults(), defaults(z: \"q\"))\n"
        "func never() -> Never { fatalError() }\n"
        "let nested = { (x: Int) -> (Int) -> Int in { y in x + y } }\n"
        "print(nested(1)(2))\n" },
    { .name = "module selectors and qualified names", .src =
        "import Foundation\n"
        "let a: Swift.Int = 3\n"
        "let b: Swift.Optional<Swift.Int> = .some(a)\n"
        "let c = Swift.max(a, 2) + Foundation.Date(timeIntervalSince1970: 0).hashValue * 0\n"
        "print(a, b as Any, c, Swift.String(describing: a))\n" },
    { .name = "module selectors", .src =
        "let x: Swift::Int = Swift::max(3, 4)\n"
        "print(x, Swift::Array<Swift::Int>().count)\n" },
    { .name = "library with a main type", .src =
        "@main struct Tool {\n"
        "    static func main() async throws {\n"
        "        let v: [any Sendable] = [1, \"a\"]\n"
        "        print(v.count, await Self.twice(2))\n"
        "    }\n"
        "    @concurrent nonisolated static func twice(_ x: Int) async -> Int { x * 2 }\n"
        "}\n" },
    { .name = "crash alike", .exit_with = "crash", .src =
        "print(\"before\")\n"
        "let xs: [Int] = []\n"
        "precondition(!xs.isEmpty, \"empty \\(xs)\")\n"
        "print(\"after\")\n" },
    { .name = "throwing chains", .src =
        "struct V { var n = 1; func a() throws -> V { V(n: n + 1) }; func b() async throws -> V { V(n: n * 3) }; var c: V { get throws { V(n: n - 1) } } }\n"
        "let v = V()\n"
        "print(try v.a().a().n, try await v.b().a().c.n, try await (v.b()).n + v.a().n)\n"
        "let w = try await [v.a(), v.b()].map { $0.n }\n"
        "let k = try v.a().n > 1 ? try v.c.n : 5\n"
        "print(w, k, (try? v.a())?.n ?\? 0)\n"
        "var y = 0\n"
        "y = try v.a().n\n"
        "y += try v.a().n\n"
        "print(y)\n" },
    { .name = "optional binding shorthand", .src =
        "let a: Int? = 1, b: String? = \"b\"\n"
        "func f() -> String { guard let a, let b, a > 0 else { return \"\" }; return b + \"\\(a)\" }\n"
        "if let a, var b { b += \"!\"; print(a, b) }\n"
        "if let c: Int = a { print(c) }\n"
        "print(f())\n" },
    { .name = "throws in nested functions and isolated closures", .mode = 5, .src =
        "import Foundation\n"
        "let q = DispatchQueue(label: \"q\")\n"
        "let r: Int = q.sync { () -> Int in 4 }\n"
        "let v = try [1, 2].map { (x) throws -> Int in x * r }\n"
        "print(v)\n"
        "let g = DispatchGroup()\n"
        "q.async(group: g, qos: .default) { print(\"async\") }\n"
        "g.wait()\n" },
    { .name = "unsafe and memory markers", .flags = { "-enable-experimental-feature", "StrictMemorySafety" }, .src =
        "let xs = [1, 2, 3]\n"
        "let s = unsafe xs.withUnsafeBufferPointer { p in unsafe p[0] + p[1] }\n"
        "let t: Int = unsafe xs.withUnsafeBufferPointer { unsafe $0.count } + 1\n"
        "print(s, t)\n" },
    { .name = "dollar names of wrappers", .src =
        "@propertyWrapper final class Ref { var wrappedValue: Int; var projectedValue: Ref { self }; init(wrappedValue: Int) { self.wrappedValue = wrappedValue }; init(projectedValue p: Ref) { wrappedValue = p.wrappedValue } }\n"
        "struct S { @Ref var a = 1; func f() -> Int { $a.wrappedValue += 1; return _a.wrappedValue + a } }\n"
        "print(S().f(), [1, 2].map { $0 + 1 }, { $0 + $1 }(1, 2))\n"
        "func g(_ f: (Ref) -> Int) -> Int { f(Ref(wrappedValue: 5)) }\n"
        "print(g { (@Ref $x) in x + $x.wrappedValue }, g { $0.wrappedValue })\n" },
    { .name = "empty packs and variadic closures", .src =
        "struct Holder<each T> { var items: (repeat each T) }\n"
        "func pipeline(_ stages: (Int) -> Int...) -> (Int) -> Int { { input in stages.reduce(input) { value, stage in stage(value) } } }\n"
        "print(MemoryLayout<Holder< >>.size, MemoryLayout<Holder<Int16>>.size, Holder<Int>(items: 5).items)\n"
        "print(pipeline({ $0 + 1 }, -, { $0 * 3 })(4), pipeline()(4), pipeline(abs)(-9))\n" },
    { .name = "getters and closures in defaults and nested generics", .src =
        "protocol Default { init() }\n"
        "extension Int: Default { }\n"
        "struct Store<Key: Hashable, Value: Default> {\n"
        "    private var items: [Key: Value] = [:]\n"
        "    subscript(key: Key, make make: () -> Value = { Value() }) -> Value {\n"
        "        get { items[key] ?\? make() }\n"
        "        set { items[key] = newValue }\n"
        "    }\n"
        "    static func + (l: Self, r: Self) -> Self { var c = l; for (k, v) in r.items { c.items[k] = v }; return c }\n"
        "    func sorted<T>(by path: KeyPath<(key: Key, value: Value), T>) -> [Key] where T: Comparable { items.sorted { $0[keyPath: path] < $1[keyPath: path] }.map(\\.key) }\n"
        "}\n"
        "var a = Store<String, Int>(), b = Store<String, Int>()\n"
        "a[\"x\"] += 2; b[\"y\"] = 1\n"
        "print((a + b).sorted(by: \\.value), a[\"q\"], a[\"q\", make: { 7 }], a[\"z\"] { 8 })\n" },
    { .name = "result of nested statements as values", .src =
        "func size(_ n: Int?) -> String {\n"
        "    let k = switch n { case let n? where n > 9: \"big\"; case .some(let n): if n > 4 { \"mid\" } else { \"small\" }; case nil: \"none\" }\n"
        "    return k + (n.map { \"\\($0)\" } ?\? \"\")\n"
        "}\n"
        "print(size(10), size(5), size(1), size(nil))\n"
        "func parity(_ n: Int) throws -> Int { let r: Int = if n % 2 == 0 { n } else { throw CancellationError() }; return r }\n"
        "print((try? parity(2)) as Any, (try? parity(3)) as Any)\n" },
    { .name = "several specifiers", .src =
        "import Synchronization\n"
        "final class Box { var n = 1 }\n"
        "func use(_ f: (inout sending Box) -> sending Int) -> Int { var b = Box(); return f(&b) }\n"
        "func take(_ b: consuming sending Box) -> Int { b.n }\n"
        "let m = Mutex<[Int]>([1])\n"
        "print(use { b in b.n += 1; return b.n }, take(Box()), m.withLock { (l: inout sending [Int]) -> Int in l.append(4); return l.count })\n" },
    { .name = "module selectors with members", .src =
        "import Foundation\n"
        "let d = Foundation::Date(timeIntervalSince1970: 1)\n"
        "let s: Swift::String = d.Foundation::description.Swift::uppercased()\n"
        "print(s.Swift::count > 3, [1, 2].map(\\.Swift::magnitude), Int.Swift::max > 0)\n" },
    { .name = "isolation of nonisolated async functions", .src =
        "@MainActor final class M { var n = 0; func bump(_ by: Int) { n += by } }\n"
        "struct S {\n"
        "    static func onMain() -> Int { MainActor.assumeIsolated { 5 } }\n"
        "    nonisolated(nonsending) static func same() async -> Int { onMain() }\n"
        "}\n"
        "@MainActor func run() async { print(await S.same()) }\n"
        "await run()\n" },
};

/* Sources that are only parsed: they need modules, targets or features that a small program does not have. */
static const char *const k_round_trips[] = {
    "import struct Foundation.Date\n@testable import Kit\n@_spi(Internal) public import Other.Sub\n",
    "public private(set) var a: Int = 1\nnonisolated(unsafe) var b = 2\n@objc public(set) open var c: Int\n",
    "class C { unowned(safe) let x: C; weak var y: C?; package(set) var z = 1; internal(set) public var w = 2 }\n",
    "distributed actor D { distributed func f() async throws -> Int { 1 } }\n",
    "precedencegroup P { associativity: left higherThan: A, B lowerThan: C assignment: true }\nprecedencegroup Q { }\n",
    "prefix operator +++\npostfix operator +!\ninfix operator <+>\n",
    "func f(_ f: @escaping @Sendable (Int) async throws -> Void, _ h: (inout (Int, Int)) -> Void, k: inout (Int) -> Void) { }\n",
    "func f(_ x: sending Int, y: borrowing T, z: __shared T, w: isolated (any Actor)?, v: @autoclosure @escaping () -> Int) -> sending T { x }\n",
    "func f() throws(any Error) -> () throws(E) -> Void { }\nfunc g(_ b: () throws -> Void) rethrows { }\n",
    "let a: (any P)?, b: any P & Q, c: (any P).Type, d: any P.Type, e: (P & Q)?, f: (some P)?, g: [any P], h: (() -> Void)!\n",
    "let a: [String: [Int?]]??, b: A<B, C.D<E>>.F.Type, c: (Int), d: (a: Int, Int), e: (repeat each T), f: any ~Copyable\n",
    "let a = \\S.a?.b[0]\nlet b = \\.count\nlet c = \\S.f(x:)\nlet d = \\(any P).x\nlet e = \\S.a!.b\nlet g = \\.self\n",
    "let a = f { 1 } b: { 2 } c: { x in x }\nlet b = a[0] { 1 }\nlet c = #m { 1 }\nlet d = #m(1, b: 2) { 3 } c: { 4 }\n",
    "@freestanding(expression) macro m<T>(_ x: T, y: Int = 1) -> T = #externalMacro(module: \"M\", type: \"T\")\n",
    "@attached(member, names: named(x), arbitrary) @attached(extension, conformances: P) macro n() = #externalMacro(module: \"M\", type: \"N\")\n",
    "#Preview { Text(\"a\") }\n#Preview(\"b\", traits: .c) { D() }\nstruct S { #make(1)\n@A #make }\n",
    "switch x {\n#warning(\"w\")\ncase .a: 1\n#if A\ncase .b: 2\n#if B\ncase .c: 3\n#endif\n#elseif C\ndefault: 4\n#endif\n}\n",
    "switch x {\ncase 1:\n#if A\ncase 2: f()\n#endif\n}\n",
    "#if A\nimport B\n@objc class C { }\n#elseif B || !C && (D || E)\nf()\n#else\n#error(\"no\")\n#endif\n",
    "func f() { if a { }\nif a { b } else { c }\n}\n",
    "protocol P<A, B>: AnyObject, Q where A == Int { associatedtype A; associatedtype B: P, Q = Int where B.A == A; init?(); init!(x: Int); static var x: Int { get async throws } ; subscript(i: Int) -> Int { get set } }\n",
    "extension A.B<C>: @unchecked Sendable, @preconcurrency P where C: ~Copyable, C.D == [Int] { }\n",
    "struct S: ~Copyable, @MainActor P, nonisolated Q { }\n",
    "func f() { let x = try await a.b?.c!.d(1)[2]; x = y = z; a ? b : c ? d : e; (a ? b : c) ? d : e; a ?? b ?? c; (a ?? b) ?? c }\n",
    "func f() { x = try y; let a = b as! C<D> ; let c = (a as? Int) < 3; a as B ? c : d; try! x; try? (try x) ; await (a, b) }\n",
    "func f() { a.b.init(); T.init(x: 1); self.init(); super.init(); Self.f(); self[1]; super[1]; type(of: self).x; T.self.f() }\n",
    "func f() { throw try g(); return try await h(); defer { x() }; var x = 1, y: Int, (z, w) = t; x &+= 1; y >>= 2; _ = -x; _ = !y; _ = -(-x); _ = a.0.1 }\n",
    "func f() { (try? x)?.y; (await z).w; (a, b).0; (-1).abs; (-x).y; (a + b).c; [1, 2].d; [:].e; \"s\".f; { 1 }(); ({ 1 }).g; 1.h; 1.5.i; nil; .j; .k(1).l; (.m) }\n",
    "func f() { f(a:b:); f(_:); A.f(x:)(1); g(+, *); (+)(1, 2); x.map(-) }\n",
    "func f() { { [self, weak a, b = c + 1] (x: Int, y) async throws(E) -> Int in 1 }; { @MainActor @Sendable in 1 }; { x, _ in 1 }; { (x, y) in 1 }; { () -> Void in } }\n",
    "func f() -> Int { get }\nvar a: Int { return 1 }\nvar b: Int { @inlinable get { 1 } @inlinable set { } }\nvar c: Int { mutating get { 1 } nonmutating set(x) { } }\n",
    "var a: Int = 1 { @X willSet { } @Y didSet(o) { } }\nvar b: Int { @storageRestrictions(initializes: c) init(x) { c = x } get { 1 } }\n",
    "actor A { init() async { } }\nclass B { isolated deinit { } }\n",
    "enum E: Int { case a = 1, b = -2; case c(x: Int, y: Int, z: @A () -> Void); indirect case d(E) }\n",
    "func f() { while let x = a, case .b = c, #available(iOS 1, *), !d { }; if case let x? = y { }; if case (1, let z) = w { }; guard var a else { return } }\n",
    "func f() { do { } catch let e as E where e.x { } catch E.a(let b), is F { } catch where g { } catch { } }\n",
    "func f() { for try await (a, b) in c where d { }; for case .a(let b)? in c { }; for x: Int in y { }; for var z in w { } }\n",
    "let a = \"\"\"\n  a\n    \\(b) \"c\"\n  \"\"\"\nlet c = #\"\\#(d)\"#\nlet e = \"\\(f(\"g\\(h)\"))\"\nlet i = \"\\(j, k: l)\"\n",
    "@available(iOS 13.0, *) @MainActor public final class A<T: B & C>: D<T>, E where T.F: G { @H(1, i: [2]) var j = 1 }\n",
    "func f() { let _: Int = 1; let (_, _) = a; _ = b; let c: () = (); a.b = { $0 }; a! += 1; a?.b = nil; &a; f(&a.b, &c[1]) }\n",
    "func f() { repeat each x; repeat (each x, y); let t = (repeat each x); g(repeat (each x).y); consume a; copy b.c; f(consume d) }\n",
    "infix operator \xC3\x97: M\nfunc \xC3\x97 <T>(a: T, b: T) -> T { a \xC3\x97 b }\nlet \xF0\x9F\x90\xB6 = 1\nfunc == <T>(a: T, b: T) -> Bool { a }\n",
    "struct S { static func callAsFunction() { }; func `init`() { }; var `self`: Int { 1 } }\nlet x = S.`self`, y = a.default, z = E.in\n",
    "let a = if x { 1 } else { 2 } as Int\nlet b = switch y { case 1: 2; default: throw E.a }\nfunc f() { return if x { 1 } else { 2 } }\n",
    "struct A: @preconcurrency nonisolated P { }\nstruct B: @unchecked Sendable, nonisolated @C D { }\nlet a: any (P & Q?), b: any P & Q\n",
    "let u = (D<Int> & Sendable).self, v = [D<Int> & P](), w: Holder< >, x = Holder< >()\nfunc f(_ x: inout A<B>.C, y: inout D.E.F?) { }\n",
    "func f() { switch k {\ncase .a\n#if A\n.b\n#endif\n: g()\ndefault: h() }\nif x\n#if A\n.c(1)\n#endif\n{ }\n#sourceLocation(file: \"a\", line: 1)\n.e()\n}\n",
    "let a = \\T.Kit::x.Other::y, b = c.Kit::d.Kit::`default`, e: A.Kit::B<C.Kit::D>.Kit::E, f = g?.Kit::h, i = .Kit::j, k = Kit::l(1)\n",
    "let a = b/*c*/./*d*/e, f: G . H, i = j\n    . k\n",
    "func f(_ x: inout sending T, y: consuming sending A.B?, z: inout sending [Int], w: (inout sending V) throws(E) -> sending R, v: sending nonisolated(nonsending) () async -> Void, u: inout sending, t: isolated A) { }\n",
    "@A(\"_const \\\"\") _const let x = 1\nstruct S { static _const let y = 1; __consuming func f() { }; nonisolated(nonsending) func g() async { }; nonisolated func h() { } }\nfunc f() { _local let z = _const }\n",
    "func f() { a\n    .b\n    .c { 1 }\n    .d }\n",
    "func f<each T>(_ x: repeat each T) where repeat each T: P, repeat (each T).A == Int { }\nstruct S<let N: Int, let M: Int> { }\nlet s: S<3, -2>\n",
};

/* ---- Trees that are not made from source ---- */

static AstExpr *built_operator(DsCtx *c, AstExprKind kind, const char *op, AstExpr *lhs, AstExpr *rhs) {
    AstExpr *e = ds_expr(c, kind, (SrcLoc){ 0 });
    e->as.op_expr.op = sv_from_cstr(op);
    e->as.op_expr.lhs = lhs;
    e->as.op_expr.rhs = rhs;
    return e;
}
#define BIN(op, l, r) built_operator(c, EXPR_BINARY, op, l, r)
#define ASSIGN(l, r) built_operator(c, EXPR_ASSIGN, "=", l, r)
#define PRE(op, r) built_operator(c, EXPR_PREFIX, op, NULL, r)
#define POST(op, l) built_operator(c, EXPR_POSTFIX, op, l, NULL)

static AstExpr *built_unary(DsCtx *c, AstExprKind kind, AstExpr *inner) {
    AstExpr *e = ds_expr(c, kind, (SrcLoc){ 0 });
    if (kind == EXPR_TRY) e->as.try_expr.expr = inner;
    else e->as.unary.inner = inner;
    return e;
}
#define UN(kind, x) built_unary(c, kind, x)

static AstExpr *built_ternary(DsCtx *c, AstExpr *cond, AstExpr *a, AstExpr *b) {
    AstExpr *e = ds_expr(c, EXPR_TERNARY, (SrcLoc){ 0 });
    e->as.ternary.cond = cond;
    e->as.ternary.then_expr = a;
    e->as.ternary.else_expr = b;
    return e;
}
#define TERN(x, a, b) built_ternary(c, x, a, b)

static AstExpr *built_cast(DsCtx *c, AstExpr *x, const char *op, AstTypeKind around) {
    AstExpr *e = ds_expr(c, EXPR_CAST, (SrcLoc){ 0 });
    AstType *t = ds_named_type(c, sv_from_cstr("T"), NULL, 0, (SrcLoc){ 0 });
    e->as.cast.expr = x;
    e->as.cast.op = sv_from_cstr(op);
    e->as.cast.type = around == TYPE_NAMED ? t : ds_unary_type(c, around, t, (SrcLoc){ 0 });
    return e;
}
#define CAST(x, op) built_cast(c, x, op, TYPE_NAMED)
#define ID(name) ds_ident(c, sv_from_cstr(name), (SrcLoc){ 0 })
#define NUM(n) ds_int(c, n, (SrcLoc){ 0 })
#define MEMBER(x, name) ds_member(c, x, name, (SrcLoc){ 0 })
#define CALL(f, x) ds_call1(c, f, NULL, x, (SrcLoc){ 0 })
#define CLOSURE(x) built_closure(c, x)

static AstExpr *built_closure(DsCtx *c, AstExpr *value) {
    AstStmt **body = arena_alloc(c->arena, sizeof(AstStmt *), sizeof(void *));
    body[0] = ds_expr_stmt(c, value);
    return ds_closure(c, body, 1, (SrcLoc){ 0 });
}

static bool expect_expr(DsCtx *c, const AstExpr *e, const char *want, bool keep_dollar) {
    const char *why = NULL;
    DsPrintOptions o = { .keep_dollar = keep_dollar };
    const char *got = ds_print_expr(c->arena, e, &o, &why);
    if (got && want && strcmp(got, want) == 0) return true;
    if (!got && !want && why) return true;
    printf("FAIL built expression: wanted %s, got %s\n", want ? want : "a refusal", got ? got : why ? why : "nothing");
    return false;
}

static uint32_t run_built_expressions(DsCtx *c) {
    const struct { const AstExpr *e; const char *want; } t[] = {
        { BIN("*", BIN("+", ID("a"), ID("b")), ID("c")), "(a + b) * c" },
        { BIN("+", BIN("*", ID("a"), ID("b")), ID("c")), "a * b + c" },
        { BIN("-", ID("a"), BIN("-", ID("b"), ID("c"))), "a - (b - c)" },
        { BIN("-", BIN("-", ID("a"), ID("b")), ID("c")), "a - b - c" },
        { BIN("??", BIN("??", ID("a"), ID("b")), ID("c")), "(a ?? b) ?? c" },
        { BIN("??", ID("a"), BIN("??", ID("b"), ID("c"))), "a ?? b ?? c" },
        { BIN("==", BIN("==", ID("a"), ID("b")), ID("c")), "(a == b) == c" },
        { BIN("<<", BIN("<<", ID("a"), ID("b")), ID("c")), "(a << b) << c" },
        { BIN("<+>", BIN("+", ID("a"), ID("b")), ID("c")), "(a + b) <+> c" },
        { BIN("+", ID("a"), BIN("<+>", ID("b"), ID("c"))), "a + (b <+> c)" },
        { ASSIGN(ID("a"), UN(EXPR_TRY, ID("b"))), "a = try b" },
        { BIN("+", ID("a"), UN(EXPR_TRY, ID("b"))), "a + (try b)" },
        { BIN("+", UN(EXPR_AWAIT, ID("a")), ID("b")), "(await a) + b" },
        { UN(EXPR_TRY, UN(EXPR_AWAIT, BIN("+", ID("a"), ID("b")))), "try await a + b" },
        { MEMBER(UN(EXPR_AWAIT, ID("a")), "b"), "(await a).b" },
        { MEMBER(BIN("+", ID("a"), ID("b")), "c"), "(a + b).c" },
        { MEMBER(PRE("-", ID("a")), "b"), "(-a).b" },
        { PRE("-", MEMBER(ID("a"), "b")), "-a.b" },
        { PRE("-", PRE("-", ID("a"))), "-(-a)" },
        { PRE("!", BIN("&&", ID("a"), ID("b"))), "!(a && b)" },
        { PRE("-", NUM(1)), "-1" },
        { MEMBER(NUM(1), "a"), "1.a" },
        { MEMBER(POST("++", ID("a")), "b"), "a++.b" },
        { CALL(POST("++", ID("a")), ID("b")), "(a++)(b)" },
        { POST("...", NUM(1)), "1..." },
        { TERN(ID("a"), ID("b"), TERN(ID("c"), ID("d"), ID("e"))), "a ? b : c ? d : e" },
        { TERN(TERN(ID("a"), ID("b"), ID("c")), ID("d"), ID("e")), "(a ? b : c) ? d : e" },
        { TERN(ID("a"), TERN(ID("b"), ID("c"), ID("d")), ID("e")), "a ? b ? c : d : e" },
        { BIN("+", TERN(ID("a"), ID("b"), ID("c")), ID("d")), "(a ? b : c) + d" },
        { TERN(BIN("==", ID("a"), ID("b")), UN(EXPR_TRY, ID("c")), ID("d")), "a == b ? try c : d" },
        { BIN("<", CAST(ID("a"), "as?"), ID("b")), "(a as? T) < b" },
        { BIN("==", CAST(ID("a"), "as?"), ID("b")), "a as? T == b" },
        { BIN("&", CAST(ID("a"), "as!"), ID("b")), "(a as! T) & b" },
        { CAST(BIN("+", ID("a"), ID("b")), "as"), "a + b as T" },
        { CAST(BIN("==", ID("a"), ID("b")), "as"), "(a == b) as T" },
        { BIN("+", ID("a"), CAST(ID("b"), "as")), "a + (b as T)" },
        { MEMBER(CAST(ID("a"), "as!"), "b"), "(a as! T).b" },
        { CAST(CAST(ID("a"), "as"), "as?"), "a as T as? T" },
        { CALL(CLOSURE(NUM(1)), ID("a")), "{ 1 }(a)" },
        { MEMBER(UN(EXPR_OPTIONAL_CHAIN, ID("a")), "b"), "a?.b" },
        { UN(EXPR_OPTIONAL_CHAIN, BIN("+", ID("a"), ID("b"))), "(a + b)?" },
        { UN(EXPR_FORCE_UNWRAP, UN(EXPR_TRY, ID("a"))), "(try a)!" },
        { CALL(ID("f"), ID("+")), "f(+)" },
        { CALL(ID("+"), ID("a")), "(+)(a)" },
        { BIN("+", ID("for"), MEMBER(ID("a"), "for")), "`for` + a.for" },
        { UN(EXPR_CONSUME, ID("a")), "consume a" },
        { UN(EXPR_CONSUME, NUM(1)), NULL },
        { UN(EXPR_INOUT, MEMBER(ID("a"), "b")), "&a.b" },
        { ID("$__x1"), "__ds___x1" },
        { ID("$x"), "$x" },
        { ID("$0"), "$0" },
        { ds_expr(c, EXPR_ERROR, (SrcLoc){ 0 }), NULL },
        { BIN("+", ID("a"), NULL), NULL },
        { BIN("", ID("a"), ID("b")), NULL },
        { MEMBER(NULL, "a"), NULL },
        { ID(""), NULL },
    };
    uint32_t failed = 0;
    for (uint32_t i = 0; i < DS_COUNT(t); i++) failed += !expect_expr(c, t[i].e, t[i].want, false);
    failed += !expect_expr(c, ID("$__x1"), "$__x1", true);
    AstExpr *open = BIN("+", ID("a"), ID("b"));
    open->fold_error = "no order between them";
    failed += !expect_expr(c, open, NULL, false);
    printf("built expressions: %u, %u failed\n", DS_COUNT(t) + 2, failed);
    return failed;
}

/* Generated names next to source names that look the same, and statements that would join. */
static uint32_t run_built_file(DsCtx *c) {
    SrcLoc at = { 0 };
    AstDecl *decls[8];
    AstStmt *ret = ds_return(c, NULL, at);
    AstStmt *stmts[] = {
        ds_expr_stmt(c, ID("f")), ds_expr_stmt(c, CALL(CLOSURE(NUM(1)), ID("a"))), ret, ds_expr_stmt(c, ID("g")),
        ds_expr_stmt(c, PRE("-", ID("b"))), ds_expr_stmt(c, ds_expr(c, EXPR_ARRAY, at)),
    };
    uint32_t n = 0;
    decls[n++] = ds_var(c, false, sv_from_cstr("$__a1"), NULL, NUM(1), at);
    decls[n++] = ds_var(c, true, sv_from_cstr("__ds___a1"), NULL, ID("$__a1"), at);
    decls[n++] = ds_var(c, true, sv_from_cstr("$p"), NULL, BIN("+", ID("$p"), ID("$q")), at);
    for (uint32_t i = 0; i < 4; i++) {
        decls[n] = arena_alloc(c->arena, sizeof(AstDecl), sizeof(void *));
        *decls[n] = (AstDecl){ .kind = DECL_STMT, .as.stmt_decl.stmt = stmts[i == 0 ? 0 : i + 2] };
        n++;
    }
    SourceFile sf = { .decls = decls, .decl_count = n };
    const char *why = NULL, *got = ds_print_file(c->arena, &sf, NULL, &why);
    const char *want = "let __ds1___a1 = 1\nvar __ds___a1 = __ds1___a1\nvar __ds1_p = __ds1_p + $q\nf\ng;\n-b;\n[]\n";
    uint32_t failed = !got || strcmp(got, want) != 0;
    if (failed) printf("FAIL built file:\n%s\nwanted:\n%s", got ? got : why, want);

    AstExpr *closure = ds_closure(c, stmts, DS_COUNT(stmts), at);
    failed += !expect_expr(c, closure,
                           "{\n    f;\n    ({ 1 }(a))\n    return;\n    g;\n    -b;\n    []\n}", false);
    return failed;
}

static uint32_t run_built(void) {
    Arena a;
    arena_init(&a, 1 << 20);
    DsCtx c;
    SourceFile none = { 0 };
    SourceFile *files[] = { &none };
    ds_init(&c, &a, ds_facts_from_files(&a, files, 1));
    uint32_t failed = run_built_expressions(&c) + run_built_file(&c);
    arena_free(&a);
    return failed;
}

/* ---- What must be refused: the parser leaves something out, and the places in the source show it ---- */

static const struct { const char *src, *why; } k_refused[] = {
    { "let s = #keyPath(A.b)\n", "#keyPath" },
    { "let p = #Predicate<Int> { $0 == 1 }\n", "generic arguments" },
    { "let f = a < b < c\n", "" },
};

/* ---- What the tree has besides the types ---- */

static const char *const k_kept[] = {
    "func f(_ x: inout\n    sending C, _ y: sending /* c */ isolated C) { }\n",
    "let s = #selector(A.b(_:c:)), t = #selector(getter: A.b), u = #selector(b as (A) -> () -> Void)\n",
    "func f<each T>(_ x: borrowing repeat each T) { let c = { (x: repeat each T) in 1 } }\n",
    "struct Ring<let N: Count, let M: Swift.Int> { }\n",
    "func f() -> <U: P where U.A == Int> U { 1 }\n",
    "func f(_ x: E) { switch x { case Kit::E.a(let v): break; default: break } }\n",
    "enum E { case a(@Sendable () -> Void, b: @escaping @MainActor (Int) -> Int) }\n",
    "let f: (Int, String...) -> Void\n",
    "let f: ([Int]?..., Int) -> Void\n",
    "let f: @Sendable (_ a: Int, _: String, _ b: inout Int) -> (_ c: Int...) -> Void\n",
    "let f: (@escaping () -> Void, @MainActor (Int) -> Int) -> Void\n",
    "let f: ((@MainActor () -> Void)?, (inout (Int, Int)) -> Void)\n",
    "func f(_ x: inout P & Q, _ y: borrowing any P & Q) { }\n",
    "func f(_ x: Box<(repeat each T)>, _ y: (repeat each T)) { }\n",
    "func f() { switch x { case (let y) as Int: g(y); case is Int: g(1); case _ as T: g(2); default: h() } }\n",
    "func f() { do { try g() } catch .a(let v) as E { h(v) } catch (let a, _) as (Int, Int) { h(a) } }\n",
};

static uint32_t run_kept(void) {
    uint32_t failed = 0;
    for (uint32_t i = 0; i < DS_COUNT(k_kept); i++) {
        Arena a;
        arena_init(&a, 1 << 20);
        const char *why = NULL;
        Trip t = round_trip(&a, k_kept[i], &why);
        if (t != TRIP_OK) {
            printf("FAIL not kept (%d, %s): %s", (int)t, why ? why : "-", k_kept[i]);
            failed++;
        }
        arena_free(&a);
    }
    printf("kept: %u, %u failed\n", DS_COUNT(k_kept), failed);
    return failed;
}

static uint32_t run_refused(void) {
    uint32_t failed = 0;
    for (uint32_t i = 0; i < DS_COUNT(k_refused); i++) {
        Arena a;
        arena_init(&a, 1 << 20);
        const char *why = NULL;
        Trip t = round_trip(&a, k_refused[i].src, &why);
        if (t != TRIP_REFUSED || !strstr(why, k_refused[i].why)) {
            printf("FAIL not refused as expected (%d, %s): %s", (int)t, why ? why : "-", k_refused[i].src);
            failed++;
        }
        arena_free(&a);
    }
    printf("refusals: %u, %u failed\n", DS_COUNT(k_refused), failed);
    return failed;
}

/* Generated names are spelled the same way in the tree and in text that is kept as written. */
static uint32_t run_names_in_text(void) {
    static const char src[] = "struct S { @A(uses: $__s1, \\.x, $0) var x: Int { get { $__s1 } } }\n";
    Arena a;
    arena_init(&a, 1 << 20);
    ParseResult r;
    const SourceFile *sf = parse_source_file(&a, src, (uint32_t)strlen(src), &r);
    const char *why = NULL;
    const char *swift = r.ok ? ds_print_file(&a, sf, NULL, &why) : NULL;
    DsPrintOptions keep = { .keep_dollar = true };
    const char *dump = r.ok ? ds_print_file(&a, sf, &keep, &why) : NULL;
    bool ok = swift && dump && strstr(swift, "@A(uses: __ds___s1, \\.x, $0)") && !strstr(swift, "$__") &&
              strstr(dump, "@A(uses: $__s1, \\.x, $0)");
    printf("%s names in attribute text%s%s\n", ok ? "ok" : "FAIL", ok ? "" : ": ", ok ? "" : swift ? swift : why ? why : "-");
    arena_free(&a);
    return !ok;
}

static bool no_pass(DsCtx *c, SourceFile *sf) {
    (void)c;
    (void)sf;
    return true;
}

int main(int argc, char **argv) {
    uint32_t failed = 0;
    if (argc == 1) {
        for (uint32_t i = 0; i < DS_COUNT(k_round_trips); i++) failed += !expect_trip(k_round_trips[i]);
        printf("round trips: %u, %u failed\n", DS_COUNT(k_round_trips), failed);
        for (uint32_t i = 0; i < DS_COUNT(k_cases); i++) {
            bool ok = expect_trip(k_cases[i].src);
            if (!ok) printf("  that was the program `%s`\n", k_cases[i].name);
            failed += !ok;
        }
        printf("programs as round trips: %u\n", DS_COUNT(k_cases));
        failed += run_built();
        failed += run_refused();
        failed += run_kept();
        failed += run_names_in_text();
        run_corpus();
    }
    int code = ds_run_cases("print", k_cases, DS_COUNT(k_cases), no_pass, argc, argv);
    if (failed > 0) printf("AND %u other checks failed\n", failed);
    return code || failed > 0;
}
