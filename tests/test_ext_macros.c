/*
 * test_ext_macros.c — AST unit tests for compiler/macro_expand.c:
 *   @Observable, @Entry, @OptionSet<RawType> and #Preview.
 *
 * Most checks are exact: the macro source is parsed and expanded, the hand-written equivalent is
 * only parsed, and the complete dumps of the two trees (every field except source locations) must
 * be identical. This also proves that synthesized nodes have the shapes the parser produces.
 *
 * Build and run from the repository root:
 *   clang -std=c11 -g -O1 -Wall -Wextra -Werror -fsanitize=address,undefined \
 *     -fno-sanitize-recover=all -o /tmp/test_ext_macros tests/test_ext_macros.c \
 *     compiler/arena.c compiler/lexer.c compiler/text_literal.c compiler/text_cluster.c compiler/number_literal.c compiler/ast.c compiler/parser.c compiler/macro_expand.c \
 *     && /tmp/test_ext_macros
 */
#include "../compiler/macro_expand.h"
#include "../compiler/parser.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_pass = 0;
static int g_fail = 0;

static bool check(bool cond, const char *name) {
    if (cond) g_pass++;
    else g_fail++;
    printf("[%s] %s\n", cond ? "PASS" : "FAIL", name);
    return cond;
}

/* ---- Complete AST dump (everything but source locations) ---- */

typedef struct Out {
    char *data;
    size_t len;
    size_t cap;
} Out;

static void put(Out *o, const char *fmt, ...) {
    va_list ap, ap2;
    va_start(ap, fmt);
    va_copy(ap2, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    size_t need = o->len + (size_t)n + 1;
    if (need > o->cap) {
        o->cap = need * 2;
        o->data = (char *)realloc(o->data, o->cap);
        if (!o->data) abort();
    }
    vsnprintf(o->data + o->len, o->cap - o->len, fmt, ap2);
    va_end(ap2);
    o->len += (size_t)n;
}

static void put_sv(Out *o, StrView s) { put(o, "%.*s", (int)s.len, s.len ? s.ptr : ""); }

/* Source code cannot spell `_$name`, so references write REGISTRAR_NAME and the dump maps the real
 * name to it. test_observable checks the real name separately. */
#define REGISTRAR_NAME "obsRegistrar__"

static void put_ident(Out *o, AstIdent id) {
    if (sv_eq_cstr(id.name, "_$observationRegistrar")) id.name = sv_from_cstr(REGISTRAR_NAME);
    put(o, id.backticked ? "`" : "");
    put_sv(o, id.name);
    put(o, id.backticked ? "`" : "");
}

static void dump_type(Out *o, const AstType *t);
static void dump_expr(Out *o, const AstExpr *e);
static void dump_stmts(Out *o, AstStmt *const *stmts, uint32_t n);
static void dump_stmt(Out *o, const AstStmt *s);
static void dump_decl(Out *o, const AstDecl *d);
static void dump_pattern(Out *o, const AstPattern *p);

static void dump_attrs(Out *o, AstAttrList attrs) {
    for (uint32_t i = 0; i < attrs.count; i++) {
        put(o, " attr:");
        put_sv(o, attrs.items[i].name);
        if (attrs.items[i].has_args) put_sv(o, attrs.items[i].raw_args);
    }
}

static void dump_type(Out *o, const AstType *t) {
    if (!t) { put(o, "<notype>"); return; }
    put(o, "%s(", ast_type_kind_name(t->kind));
    switch (t->kind) {
        case TYPE_NAMED:
            if (t->as.named.base) { dump_type(o, t->as.named.base); put(o, "."); }
            put_ident(o, t->as.named.name);
            for (uint32_t i = 0; i < t->as.named.generic_arg_count; i++) {
                put(o, i ? "," : "<");
                dump_type(o, t->as.named.generic_args[i]);
            }
            if (t->as.named.generic_arg_count) put(o, ">");
            break;
        case TYPE_DICT:
            dump_type(o, t->as.dict.key);
            put(o, ":");
            dump_type(o, t->as.dict.value);
            break;
        case TYPE_TUPLE:
            for (uint32_t i = 0; i < t->as.tuple.elem_count; i++) {
                put(o, i ? "," : "");
                put_sv(o, t->as.tuple.elems[i].label);
                put(o, ":");
                dump_type(o, t->as.tuple.elems[i].type);
            }
            break;
        case TYPE_FUNC:
            for (uint32_t i = 0; i < t->as.func.param_count; i++) {
                put(o, i ? "," : "");
                dump_type(o, t->as.func.params[i]);
            }
            put(o, ")%s%s", t->as.func.is_async ? "async" : "", t->as.func.is_throws ? "throws" : "");
            if (t->as.func.throws_type) dump_type(o, t->as.func.throws_type);
            put(o, "->(");
            dump_type(o, t->as.func.ret_type);
            break;
        case TYPE_ATTRIBUTED:
            dump_attrs(o, t->as.attributed.attrs);
            put_sv(o, t->as.attributed.specifier);
            dump_type(o, t->as.attributed.inner);
            break;
        case TYPE_SELF:
        case TYPE_ANY:
            break;
        case TYPE_OPTIONAL:
        case TYPE_IUO:
        case TYPE_ARRAY:
        case TYPE_OPAQUE:
        case TYPE_EXISTENTIAL:
        case TYPE_SUPPRESSED:
        case TYPE_PACK_EXPANSION:
        case TYPE_PACK_ELEMENT:
            dump_type(o, t->as.unary.inner);
            break;
        case TYPE_INLINE_ARRAY:
            dump_expr(o, t->as.inline_array.count_expr);
            dump_type(o, t->as.inline_array.elem_type);
            break;
        case TYPE_METATYPE:
            dump_type(o, t->as.metatype.base);
            put(o, "%s", t->as.metatype.is_protocol ? ".Protocol" : ".Type");
            break;
        case TYPE_COMPOSITION:
            for (uint32_t i = 0; i < t->as.comp.type_count; i++) {
                put(o, i ? "&" : "");
                dump_type(o, t->as.comp.types[i]);
            }
            break;
        default:
            put(o, "UNDUMPED");
            break;
    }
    put(o, ")");
}

static void dump_args(Out *o, const AstCallArg *args, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        put(o, i ? ", " : "");
        if (args[i].label.len) { put_sv(o, args[i].label); put(o, ": "); }
        dump_expr(o, args[i].value);
    }
}

static void dump_trailers(Out *o, const AstTrailingClosure *trailers, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        put(o, " trailer ");
        put_sv(o, trailers[i].label);
        dump_expr(o, trailers[i].closure);
    }
}

static void dump_effects(Out *o, bool is_async, bool is_throws, const AstType *throws_type) {
    put(o, "%s%s", is_async ? " async" : "", is_throws ? " throws" : "");
    if (throws_type) dump_type(o, throws_type);
}

static void dump_expr(Out *o, const AstExpr *e) {
    if (!e) { put(o, "<noexpr>"); return; }
    put(o, "%s(", ast_expr_kind_name(e->kind));
    switch (e->kind) {
        case EXPR_INT: case EXPR_FLOAT: case EXPR_STRING: case EXPR_REGEX:
            put_sv(o, e->as.lit);
            break;
        case EXPR_STRING_INTERP:
            for (uint32_t i = 0; i < e->as.interp.part_count; i++) dump_expr(o, e->as.interp.parts[i]);
            break;
        case EXPR_BOOL:
            put(o, "%d", e->as.bool_val);
            break;
        case EXPR_NIL: case EXPR_SELF: case EXPR_SUPER: case EXPR_WILDCARD:
        case EXPR_IF_CONFIG: /* one that is left is never expanded, so only its place matters */
            break;
        case EXPR_IDENT: case EXPR_IMPLICIT_MEMBER:
            put_ident(o, e->as.ident);
            break;
        case EXPR_MEMBER: case EXPR_OPTIONAL_CHAIN:
            dump_expr(o, e->as.member.base);
            put(o, ".");
            put_ident(o, e->as.member.member);
            break;
        case EXPR_CALL: case EXPR_SUBSCRIPT:
            dump_expr(o, e->as.call.callee);
            put(o, " args[");
            dump_args(o, e->as.call.args, e->as.call.arg_count);
            put(o, "]");
            dump_trailers(o, e->as.call.trailers, e->as.call.trailer_count);
            break;
        case EXPR_SPECIALIZE:
            dump_expr(o, e->as.specialize.base);
            for (uint32_t i = 0; i < e->as.specialize.type_arg_count; i++) {
                put(o, i ? "," : "<");
                dump_type(o, e->as.specialize.type_args[i]);
            }
            put(o, ">");
            break;
        case EXPR_PREFIX: case EXPR_POSTFIX: case EXPR_BINARY: case EXPR_ASSIGN:
            put_sv(o, e->as.op_expr.op);
            put(o, " ");
            if (e->as.op_expr.lhs) dump_expr(o, e->as.op_expr.lhs);
            put(o, " ");
            if (e->as.op_expr.rhs) dump_expr(o, e->as.op_expr.rhs);
            break;
        case EXPR_TERNARY:
            dump_expr(o, e->as.ternary.cond);
            dump_expr(o, e->as.ternary.then_expr);
            dump_expr(o, e->as.ternary.else_expr);
            break;
        case EXPR_CAST:
            put_sv(o, e->as.cast.op);
            dump_expr(o, e->as.cast.expr);
            dump_type(o, e->as.cast.type);
            break;
        case EXPR_TRY:
            put_sv(o, e->as.try_expr.qualifier);
            dump_expr(o, e->as.try_expr.expr);
            break;
        case EXPR_CLOSURE:
            dump_attrs(o, e->as.closure.attrs);
            for (uint32_t i = 0; i < e->as.closure.capture_count; i++) {
                put(o, "capture %llx ", (unsigned long long)e->as.closure.captures[i].mods);
                put_ident(o, e->as.closure.captures[i].name);
                if (e->as.closure.captures[i].init) dump_expr(o, e->as.closure.captures[i].init);
                put(o, " ");
            }
            for (uint32_t i = 0; i < e->as.closure.param_count; i++) {
                const AstClosureParam *p = &e->as.closure.params[i];
                dump_attrs(o, p->attrs);
                put_ident(o, p->first_name);
                if (p->second_name.name.len) { put(o, "/"); put_ident(o, p->second_name); }
                if (p->type) { put(o, ":"); dump_type(o, p->type); }
                put(o, p->is_variadic ? "... " : " ");
            }
            dump_effects(o, e->as.closure.is_async, e->as.closure.is_throws, e->as.closure.throws_type);
            if (e->as.closure.ret_type) { put(o, "-> "); dump_type(o, e->as.closure.ret_type); }
            dump_stmts(o, e->as.closure.body, e->as.closure.body_count);
            break;
        case EXPR_TUPLE:
            dump_args(o, e->as.tuple.elems, e->as.tuple.elem_count);
            break;
        case EXPR_ARRAY:
            for (uint32_t i = 0; i < e->as.array.elem_count; i++) dump_expr(o, e->as.array.elems[i]);
            break;
        case EXPR_DICT:
            for (uint32_t i = 0; i < e->as.dict.elem_count; i++) {
                dump_expr(o, e->as.dict.elems[i].key);
                put(o, ":");
                dump_expr(o, e->as.dict.elems[i].value);
            }
            break;
        case EXPR_KEYPATH:
            if (e->as.keypath.root_type) dump_type(o, e->as.keypath.root_type);
            put_sv(o, e->as.keypath.path_raw);
            break;
        case EXPR_POUND_EXPR:
            put_sv(o, e->as.pound.name);
            dump_args(o, e->as.pound.args, e->as.pound.arg_count);
            dump_trailers(o, e->as.pound.trailers, e->as.pound.trailer_count);
            break;
        case EXPR_TYPE:
            dump_type(o, e->as.type_expr.type);
            break;
        case EXPR_IF: case EXPR_SWITCH: case EXPR_DO:
            dump_stmt(o, e->as.stmt_expr.stmt);
            break;
        case EXPR_FORCE_UNWRAP: case EXPR_AWAIT: case EXPR_UNSAFE: case EXPR_CONSUME:
        case EXPR_COPY: case EXPR_INOUT: case EXPR_EACH: case EXPR_REPEAT:
            dump_expr(o, e->as.unary.inner);
            break;
        default:
            put(o, "UNDUMPED");
            break;
    }
    put(o, ")");
}

static void dump_pattern(Out *o, const AstPattern *p) {
    if (!p) { put(o, "<nopat>"); return; }
    put(o, "%s(", ast_pattern_kind_name(p->kind));
    switch (p->kind) {
        case PAT_WILDCARD:
            break;
        case PAT_IDENT:
            put_ident(o, p->as.ident);
            break;
        case PAT_VALUE_BINDING:
            put(o, "%s%s ", p->as.binding.is_inout ? "inout " : "", p->as.binding.is_var ? "var" : "let");
            dump_pattern(o, p->as.binding.inner);
            break;
        case PAT_TUPLE:
            for (uint32_t i = 0; i < p->as.tuple.elem_count; i++) {
                put_sv(o, p->as.tuple.elems[i].label);
                dump_pattern(o, p->as.tuple.elems[i].pat);
            }
            break;
        case PAT_ENUM_CASE:
            if (p->as.enum_case.type) dump_type(o, p->as.enum_case.type);
            put(o, ".");
            put_ident(o, p->as.enum_case.case_name);
            if (p->as.enum_case.sub_pat) dump_pattern(o, p->as.enum_case.sub_pat);
            break;
        case PAT_OPTIONAL:
            dump_pattern(o, p->as.optional.inner);
            break;
        case PAT_IS:
            dump_type(o, p->as.is_pat.type);
            break;
        case PAT_EXPR:
            dump_expr(o, p->as.expr_pat.expr);
            break;
        case PAT_ERROR: /* stands for the cases under an #if */
            break;
        default:
            put(o, "UNDUMPED");
            break;
    }
    put(o, ")");
}

static void dump_guarded(Out *o, const AstPattern *p, const AstExpr *where) {
    dump_pattern(o, p);
    if (where) { put(o, " where "); dump_expr(o, where); }
}

static void dump_conds(Out *o, const AstCondition *c, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        put(o, " cond%d%s(", (int)c[i].kind, c[i].is_var ? "var" : "");
        if (c[i].pattern) dump_pattern(o, c[i].pattern);
        if (c[i].type) dump_type(o, c[i].type);
        if (c[i].expr) dump_expr(o, c[i].expr);
        put_sv(o, c[i].avail_text);
        put(o, ")");
    }
}

static void dump_stmts(Out *o, AstStmt *const *stmts, uint32_t n) {
    put(o, "{");
    for (uint32_t i = 0; i < n; i++) {
        put(o, i ? "; " : " ");
        dump_stmt(o, stmts[i]);
    }
    put(o, " }");
}

static void dump_stmt(Out *o, const AstStmt *s) {
    if (!s) { put(o, "<nostmt>"); return; }
    put(o, "%s ", ast_stmt_kind_name(s->kind));
    switch (s->kind) {
        case STMT_DECL:
            dump_decl(o, s->as.decl);
            break;
        case STMT_EXPR: case STMT_RETURN: case STMT_THROW:
            dump_expr(o, s->as.expr);
            break;
        case STMT_BREAK: case STMT_CONTINUE:
            put_sv(o, s->as.label.name);
            break;
        case STMT_FALLTHROUGH:
            break;
        case STMT_DEFER:
            dump_stmts(o, s->as.block.body, s->as.block.body_count);
            break;
        case STMT_IF: case STMT_GUARD:
            dump_conds(o, s->as.if_stmt.conds, s->as.if_stmt.cond_count);
            dump_stmts(o, s->as.if_stmt.then_body, s->as.if_stmt.then_count);
            if (s->as.if_stmt.else_if) dump_stmt(o, s->as.if_stmt.else_if);
            dump_stmts(o, s->as.if_stmt.else_body, s->as.if_stmt.else_count);
            break;
        case STMT_SWITCH:
            dump_expr(o, s->as.switch_stmt.subject);
            for (uint32_t i = 0; i < s->as.switch_stmt.case_count; i++) {
                const AstSwitchCase *c = &s->as.switch_stmt.cases[i];
                put(o, " case%s%s ", c->is_default ? "-default" : "", c->is_unknown ? "-unknown" : "");
                for (uint32_t j = 0; j < c->pattern_count; j++) dump_guarded(o, c->patterns[j], c->where_clauses[j]);
                if (c->if_config_count) put(o, "#if");
                dump_stmts(o, c->stmts, c->stmt_count);
            }
            break;
        case STMT_FOR_IN:
            put(o, "%s%s%s%s", s->as.for_in.is_try ? "try " : "", s->as.for_in.is_await ? "await " : "",
                s->as.for_in.is_unsafe ? "unsafe " : "", s->as.for_in.is_case ? "case " : "");
            dump_guarded(o, s->as.for_in.pattern, s->as.for_in.where_expr);
            if (s->as.for_in.type) { put(o, ":"); dump_type(o, s->as.for_in.type); }
            dump_expr(o, s->as.for_in.sequence);
            dump_stmts(o, s->as.for_in.body, s->as.for_in.body_count);
            break;
        case STMT_WHILE:
            dump_conds(o, s->as.while_stmt.conds, s->as.while_stmt.cond_count);
            dump_stmts(o, s->as.while_stmt.body, s->as.while_stmt.body_count);
            break;
        case STMT_REPEAT_WHILE:
            dump_stmts(o, s->as.repeat_while.body, s->as.repeat_while.body_count);
            dump_expr(o, s->as.repeat_while.cond);
            break;
        case STMT_DO:
            if (s->as.do_stmt.throws_type) dump_type(o, s->as.do_stmt.throws_type);
            dump_stmts(o, s->as.do_stmt.body, s->as.do_stmt.body_count);
            for (uint32_t i = 0; i < s->as.do_stmt.catch_count; i++) {
                const AstCatchClause *c = &s->as.do_stmt.catches[i];
                put(o, " catch ");
                for (uint32_t j = 0; j < c->pattern_count; j++) dump_guarded(o, c->patterns[j], c->where_clauses[j]);
                dump_stmts(o, c->body, c->body_count);
            }
            break;
        case STMT_LABELED:
            put_ident(o, s->as.labeled.label);
            dump_stmt(o, s->as.labeled.stmt);
            break;
        default:
            put(o, "UNDUMPED");
            break;
    }
}

static void dump_generics(Out *o, const AstGenericClause *g) {
    for (uint32_t i = 0; i < g->param_count; i++) {
        put(o, i ? "," : "<");
        put(o, "%s%s", g->params[i].is_pack ? "each " : "", g->params[i].is_suppressed ? "~" : "");
        dump_attrs(o, g->params[i].attrs);
        put_ident(o, g->params[i].name);
        if (g->params[i].constraint) { put(o, ":"); dump_type(o, g->params[i].constraint); }
    }
    if (g->param_count) put(o, ">");
}

static void dump_where(Out *o, const AstWhereClause *w) {
    for (uint32_t i = 0; i < w->req_count; i++) {
        put(o, i ? ", " : " where ");
        dump_type(o, w->reqs[i].lhs);
        put(o, w->reqs[i].kind == REQ_CONFORM ? ":" : "==");
        dump_type(o, w->reqs[i].rhs);
    }
}

static void dump_inherits(Out *o, AstType *const *types, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        put(o, i ? ", " : ": ");
        dump_type(o, types[i]);
    }
}

static void dump_params(Out *o, const AstParam *params, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        const AstParam *p = &params[i];
        put(o, " param ");
        dump_attrs(o, p->attrs);
        put_sv(o, p->label);
        put(o, "/");
        put_ident(o, p->name);
        dump_type(o, p->type);
        put(o, "%s", p->is_variadic ? "..." : "");
        if (p->default_val) dump_expr(o, p->default_val);
    }
}

static void dump_accessors(Out *o, const AstAccessor *accs, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        put(o, "\n      acc ");
        put_sv(o, accs[i].kind);
        put_sv(o, accs[i].param_name.name);
        dump_attrs(o, accs[i].attrs);
        put(o, " mods=%llx", (unsigned long long)accs[i].mods);
        dump_effects(o, accs[i].is_async, accs[i].is_throws, accs[i].throws_type);
        put(o, " ");
        if (accs[i].has_body) dump_stmts(o, accs[i].body, accs[i].body_count);
    }
}

static void dump_decl(Out *o, const AstDecl *d) {
    if (!d) { put(o, "<nodecl>"); return; }
    put(o, "\n  %s", ast_decl_kind_name(d->kind));
    dump_attrs(o, d->attrs);
    put(o, " mods=%llx ", (unsigned long long)d->mods);
    switch (d->kind) {
        case DECL_IMPORT:
            put_sv(o, d->as.import_decl.import_kind);
            put(o, " ");
            put_sv(o, d->as.import_decl.path);
            break;
        case DECL_STRUCT: case DECL_CLASS: case DECL_ACTOR: case DECL_ENUM: case DECL_PROTOCOL:
        case DECL_EXTENSION:
            put_ident(o, d->as.type_decl.name);
            dump_generics(o, &d->as.type_decl.generics);
            if (d->as.type_decl.ext_type) dump_type(o, d->as.type_decl.ext_type);
            dump_inherits(o, d->as.type_decl.inherits, d->as.type_decl.inherit_count);
            dump_where(o, &d->as.type_decl.where_clause);
            put(o, " [");
            for (uint32_t i = 0; i < d->as.type_decl.member_count; i++) dump_decl(o, d->as.type_decl.members[i]);
            put(o, "\n  ]");
            break;
        case DECL_ENUM_CASE:
            put(o, "%s", d->as.enum_case.is_indirect ? "indirect" : "");
            for (uint32_t i = 0; i < d->as.enum_case.elem_count; i++) {
                const AstEnumCaseElem *el = &d->as.enum_case.elems[i];
                put(o, " ");
                put_ident(o, el->name);
                if (el->has_assoc_params) put(o, "(%u)", el->assoc_count);
                dump_params(o, el->assoc_params, el->assoc_count);
                if (el->raw_value) dump_expr(o, el->raw_value);
            }
            break;
        case DECL_FUNC: case DECL_INIT: case DECL_DEINIT: case DECL_SUBSCRIPT:
            put_ident(o, d->as.func_decl.name);
            put_sv(o, d->as.func_decl.failable);
            dump_generics(o, &d->as.func_decl.generics);
            dump_params(o, d->as.func_decl.params, d->as.func_decl.param_count);
            if (d->as.func_decl.throws_type) { put(o, " throws "); dump_type(o, d->as.func_decl.throws_type); }
            if (d->as.func_decl.ret_type) { put(o, " -> "); dump_type(o, d->as.func_decl.ret_type); }
            dump_where(o, &d->as.func_decl.where_clause);
            if (d->as.func_decl.has_body) dump_stmts(o, d->as.func_decl.body, d->as.func_decl.body_count);
            dump_accessors(o, d->as.func_decl.accessors, d->as.func_decl.accessor_count);
            break;
        case DECL_VAR: case DECL_LET:
            for (uint32_t i = 0; i < d->as.var_decl.binding_count; i++) {
                const AstPatternBinding *b = &d->as.var_decl.bindings[i];
                put(o, i ? ", " : "");
                dump_pattern(o, b->pattern);
                put(o, ": ");
                dump_type(o, b->type);
                if (b->init) { put(o, " = "); dump_expr(o, b->init); }
                put(o, b->has_accessor_block ? " accessors" : "");
                dump_accessors(o, b->accessors, b->accessor_count);
            }
            break;
        case DECL_TYPEALIAS: case DECL_ASSOCIATEDTYPE:
            put_ident(o, d->as.alias_decl.name);
            dump_generics(o, &d->as.alias_decl.generics);
            dump_inherits(o, d->as.alias_decl.inherits, d->as.alias_decl.inherit_count);
            dump_where(o, &d->as.alias_decl.where_clause);
            put(o, " = ");
            dump_type(o, d->as.alias_decl.aliased_type);
            break;
        case DECL_MACRO:
            put_ident(o, d->as.macro_decl.name);
            dump_generics(o, &d->as.macro_decl.generics);
            dump_params(o, d->as.macro_decl.params, d->as.macro_decl.param_count);
            if (d->as.macro_decl.ret_type) { put(o, " -> "); dump_type(o, d->as.macro_decl.ret_type); }
            dump_where(o, &d->as.macro_decl.where_clause);
            dump_expr(o, d->as.macro_decl.init);
            break;
        case DECL_POUND_EXPR:
            dump_expr(o, d->as.pound_decl.expr);
            break;
        case DECL_STMT:
            dump_stmt(o, d->as.stmt_decl.stmt);
            break;
        default:
            put(o, "UNDUMPED");
            break;
    }
}

/* ---- Harness ---- */

typedef struct Run {
    Arena arena;
    char *src; /* exact-size heap copy, so ASan catches reads past the end of the source */
    SourceFile *sf;
    MacroExpandResult res;
    bool ret;
    bool parsed;
} Run;

static SourceFile *parse_owned(Arena *arena, const char *src, char **out_copy, bool *out_ok) {
    size_t n = strlen(src);
    char *copy = (char *)malloc(n ? n : 1);
    if (!copy) abort();
    memcpy(copy, src, n);
    ParseResult pr;
    SourceFile *sf = parse_source_file(arena, copy, (uint32_t)n, &pr);
    if (!pr.ok) printf("  parse error at %u:%u: %s\n", pr.first_error.loc.line, pr.first_error.loc.col,
                       pr.first_error.msg);
    *out_copy = copy;
    *out_ok = sf != NULL; /* the texts are shorthand (`var x { get }`), not always valid Swift */
    return sf;
}

static void run_begin(Run *r, const char *src, const MacroConfig *cfg) {
    memset(r, 0, sizeof(*r));
    arena_init(&r->arena, 16 * 1024);
    r->sf = parse_owned(&r->arena, src, &r->src, &r->parsed);
    r->ret = macro_expand_file(&r->arena, r->sf, cfg, &r->res);
}

static void run_end(Run *r) {
    arena_free(&r->arena);
    free(r->src);
}

static char *dump_file(const SourceFile *sf) {
    Out o = {0};
    put(&o, "file");
    for (uint32_t i = 0; i < sf->decl_count; i++) dump_decl(&o, sf->decls[i]);
    return o.data;
}

static void print_first_difference(const char *got, const char *want) {
    size_t i = 0;
    while (got[i] && got[i] == want[i]) i++;
    size_t start = i > 160 ? i - 160 : 0;
    printf("  first difference at byte %zu\n  --- got\n%.400s\n  --- want\n%.400s\n", i, got + start, want + start);
}

/* expand(src) must equal parse(want), with no diagnostics. */
static void expect_cfg(const char *name, const char *src, const char *want, const MacroConfig *cfg) {
    Run r;
    run_begin(&r, src, cfg);
    Arena wa;
    arena_init(&wa, 16 * 1024);
    char *want_src = NULL;
    bool want_ok = false;
    const SourceFile *wsf = parse_owned(&wa, want, &want_src, &want_ok);
    char *got = dump_file(r.sf);
    char *exp = dump_file(wsf);
    bool same = strcmp(got, exp) == 0;
    bool complete = !strstr(got, "UNDUMPED") && !strstr(exp, "UNDUMPED");
    bool clean = r.ret && r.res.ok && r.res.diag_count == 0;
    if (!check(r.parsed && want_ok && same && complete && clean, name)) {
        for (uint32_t i = 0; i < r.res.diag_count; i++) printf("  diag: %s\n", r.res.diags[i].msg);
        if (!complete) printf("  dump is incomplete\n");
        if (!same) print_first_difference(got, exp);
    }

    /* Expanding an already expanded tree must change nothing. */
    MacroExpandResult again;
    bool ok2 = macro_expand_file(&r.arena, r.sf, cfg, &again);
    char *got2 = dump_file(r.sf);
    if (!ok2 || strcmp(got, got2) != 0) {
        check(false, name);
        printf("  expansion is not idempotent\n");
    }
    free(got2);
    free(got);
    free(exp);
    free(want_src);
    arena_free(&wa);
    run_end(&r);
}

static void expect(const char *name, const char *src, const char *want) { expect_cfg(name, src, want, NULL); }

/* Exactly one diagnostic, containing `msg`, at line:col, and the tree left as parsed. */
static void expect_diag(const char *name, MacroDiagKind kind, uint32_t line, uint32_t col, const char *msg,
                        const char *src) {
    Run r;
    run_begin(&r, src, NULL);
    Arena wa;
    arena_init(&wa, 16 * 1024);
    char *copy = NULL;
    bool ok = false;
    const SourceFile *orig = parse_owned(&wa, src, &copy, &ok);
    char *got = dump_file(r.sf);
    char *exp = dump_file(orig);
    const MacroDiag *d = r.res.diag_count ? &r.res.diags[0] : NULL;
    bool good = r.parsed && r.res.diag_count == 1 && d->kind == kind && strstr(d->msg, msg) &&
                d->loc.line == line && d->loc.col == col && r.ret == (kind == MACRO_DIAG_WARNING) &&
                r.res.ok == r.ret && strcmp(got, exp) == 0 &&
                r.res.stats.unexpanded_uses == (kind == MACRO_DIAG_WARNING ? 1u : 0u);
    if (!check(good, name)) {
        for (uint32_t i = 0; i < r.res.diag_count; i++) {
            printf("  diag %u:%u %s\n", r.res.diags[i].loc.line, r.res.diags[i].loc.col, r.res.diags[i].msg);
        }
        if (strcmp(got, exp) != 0) print_first_difference(got, exp);
    }
    free(got);
    free(exp);
    free(copy);
    arena_free(&wa);
    run_end(&r);
}

/* expand(src) equals parse(want), with one warning at line:col that the file needs the compiler. */
static void expect_warned(const char *name, const char *msg, uint32_t line, uint32_t col, const char *src, const char *want) {
    Run r;
    run_begin(&r, src, NULL);
    Arena wa;
    arena_init(&wa, 16 * 1024);
    char *copy = NULL;
    bool ok = false;
    const SourceFile *wsf = parse_owned(&wa, want, &copy, &ok);
    char *got = dump_file(r.sf);
    char *exp = dump_file(wsf);
    const MacroDiag *d = r.res.diag_count ? &r.res.diags[0] : NULL;
    bool good = r.parsed && ok && r.ret && r.res.diag_count == 1 && d->kind == MACRO_DIAG_WARNING &&
                strstr(d->msg, msg) && d->loc.line == line && d->loc.col == col &&
                r.res.stats.unexpanded_uses == 1 && strcmp(got, exp) == 0;
    if (!check(good, name)) {
        for (uint32_t i = 0; i < r.res.diag_count; i++) {
            printf("  diag %u:%u %s\n", r.res.diags[i].loc.line, r.res.diags[i].loc.col, r.res.diags[i].msg);
        }
        if (strcmp(got, exp) != 0) print_first_difference(got, exp);
    }
    free(got);
    free(exp);
    free(copy);
    arena_free(&wa);
    run_end(&r);
}

#define WRAPPER "@propertyWrapper struct Wrapped { var wrappedValue: Int }\n"

/* One initializer could not be analyzed. */
static void expect_undecided(const char *name, uint32_t line, uint32_t col, const char *src, const char *want) {
    expect_warned(name, "cannot tell whether this assignment", line, col, src, want);
}

/* ---- @Observable ---- */

static uint32_t count_lines(const char *s) {
    uint32_t n = 0;
    for (; *s; s++) n += *s == '\n';
    return n;
}

#define REGISTRAR "@ObservationIgnored private let " REGISTRAR_NAME " = Observation.ObservationRegistrar()\n"
#define SHOULD_NOTIFY(CONSTRAINT, RESULT)                                                              \
    "private nonisolated func shouldNotifyObservers<__Member" CONSTRAINT                               \
    ">(_ lhs: __Member, _ rhs: __Member) -> Bool { return " RESULT " }\n"
#define SHOULD_NOTIFY_ALL                                                                              \
    SHOULD_NOTIFY("", "true") SHOULD_NOTIFY(": Equatable", "lhs != rhs")                               \
    SHOULD_NOTIFY(": AnyObject", "lhs !== rhs") SHOULD_NOTIFY(": Equatable & AnyObject", "lhs != rhs")
#define ACCESS_AND_MUTATION(SELF)                                                                      \
    "internal nonisolated func access<__Member>(keyPath: KeyPath<" SELF ", __Member>) {\n"             \
    "  " REGISTRAR_NAME ".access(self, keyPath: keyPath)\n}\n"                                     \
    "internal nonisolated func withMutation<__Member, __MutationResult>(keyPath: KeyPath<" SELF        \
    ", __Member>, _ mutation: () throws -> __MutationResult) rethrows -> __MutationResult {\n"         \
    "  return try " REGISTRAR_NAME ".withMutation(of: self, keyPath: keyPath, mutation)\n}\n"
#define HELPERS(SELF) ACCESS_AND_MUTATION(SELF) SHOULD_NOTIFY_ALL
#define ACCESSORS(N)                                              \
    "{ get { access(keyPath: \\." N "); return _" N " }\n"        \
    "  set { guard shouldNotifyObservers(_" N ", newValue) else { _" N " = newValue; return }\n" \
    "    withMutation(keyPath: \\." N ") { _" N " = newValue } }\n" \
    "  _modify { access(keyPath: \\." N ")\n"                     \
    "    " REGISTRAR_NAME ".willSet(self, keyPath: \\." N ")\n"   \
    "    defer { " REGISTRAR_NAME ".didSet(self, keyPath: \\." N ") }\n" \
    "    yield(&_" N ") } }\n"
/* backing storage + computed property for a plain `var N: T <INIT>` */
#define TRACKED(N, T, INIT)                                       \
    "@ObservationIgnored private var _" N ": " T INIT "\n"        \
    "var " N ": " T " " ACCESSORS(N)
/* a class whose only interesting part is BODY; expands to PRE + BODY2 + helpers */
#define TYPES "class Store { var n = 0 }\nstruct A { struct B { init(x: Int = 1) { } } }\n"
#define OBS(BODY) "@Observable class M {\n" BODY "}\n"
#define EXPANDED(BODY) "class M: Observation.Observable {\n" BODY REGISTRAR HELPERS("M") "}\n"

/* '@Observable' refuses the one property of a class, and leaves the class as written. Other reports may stand beside it. */
static void expect_unseen(const char *attr, const char *rest) {
    char src[256], name[256];
    snprintf(src, sizeof(src), "@Observable class M {\n%s %s\n}\n", attr, rest);
    snprintf(name, sizeof(name), "@Observable does not know the name in: %s %s", attr, rest);
    Run r;
    run_begin(&r, src, NULL);
    Arena wa;
    arena_init(&wa, 16 * 1024);
    char *copy = NULL;
    bool ok = false;
    char *exp = dump_file(parse_owned(&wa, src, &copy, &ok));
    char *got = dump_file(r.sf);
    uint32_t errors = 0, right = 0;
    for (uint32_t i = 0; i < r.res.diag_count; i++) {
        const MacroDiag *d = &r.res.diags[i];
        errors += d->kind == MACRO_DIAG_ERROR;
        right += d->kind == MACRO_DIAG_ERROR && strstr(d->msg, "by this name") && d->loc.line == 2 && d->loc.col == 1;
    }
    if (!check(r.parsed && ok && !r.ret && !r.res.ok && errors == 1 && right == 1 && strcmp(got, exp) == 0, name)) {
        for (uint32_t i = 0; i < r.res.diag_count; i++) {
            printf("  diag %u:%u %s\n", r.res.diags[i].loc.line, r.res.diags[i].loc.col, r.res.diags[i].msg);
        }
        if (strcmp(got, exp) != 0) print_first_difference(got, exp);
    }
    free(got);
    free(exp);
    free(copy);
    arena_free(&wa);
    run_end(&r);
}

static void test_observable(void) {
    printf("\n== @Observable ==\n");
    expect("empty class", OBS(""), EXPANDED(""));
    expect("stored properties, with and without initial value",
           OBS("var count: Int = 0\nvar title: String?\n"),
           EXPANDED(TRACKED("count", "Int", " = 0") TRACKED("title", "String?", "")));
    expect("let, static, class, computed, func, deinit and nested types pass through",
           OBS("let id: Int = 7\nstatic var shared: Int = 1\nclass var kind: Int { 1 }\nvar twice: Int { id * 2 }\n"
               "var rw: Int { get { 1 } set { } }\nfunc f() { }\ndeinit { }\nstruct N { var x: Int }\n"),
           EXPANDED("let id: Int = 7\nstatic var shared: Int = 1\nclass var kind: Int { 1 }\nvar twice: Int { id * 2 }\n"
                    "var rw: Int { get { 1 } set { } }\nfunc f() { }\ndeinit { }\nstruct N { var x: Int }\n"));
    expect("@ObservationIgnored passes through, also lazy and weak",
           OBS("@ObservationIgnored var a: Int = 0\n"
               "@ObservationIgnored lazy var c: Int = 0\n@ObservationIgnored weak var d: M?\n"),
           EXPANDED("@ObservationIgnored var a: Int = 0\n"
                    "@ObservationIgnored lazy var c: Int = 0\n@ObservationIgnored weak var d: M?\n"));
    /* Measured with stock 6.4.4 in modes 5 and 6: '@Observable' looks for the bare name only. (Mode 6 refuses the static var for
     * another reason, that it is shared by all threads.) */
#define QUALIFIED "@Observation.ObservationIgnored let a: Int = 1\n@Observation.ObservationIgnored var b: Int { 1 }\n" \
                  "@Observation.ObservationIgnored static var c: Int = 1\n" \
                  "@ObservationIgnored @Observation.ObservationIgnored var d: Int = 1\n" \
                  "@Observation.ObservationIgnored @ObservationIgnored var e: Int = 1\n"
    expect("a qualified @ObservationIgnored passes through where nothing is observed", OBS(QUALIFIED), EXPANDED(QUALIFIED));
#undef QUALIFIED
    expect_unseen("@Observation.ObservationIgnored", "var a: Int = 0");
    expect_unseen("@Observation::ObservationIgnored", "var a: Int = 0");
    expect_unseen("@ObservationIgnored<Int>", "var a: Int = 0");
    expect_unseen("@Observation.ObservationIgnored", "lazy var a: Int = 0");
    expect_unseen("@Observation.ObservationIgnored", "weak var a: M?");
    expect("an explicit @ObservationTracked marker is consumed",
           OBS("@ObservationTracked var a: Int = 0\n"), EXPANDED(TRACKED("a", "Int", " = 0")));

    expect("the computed property gets a type inferred from an unannotated literal",
           OBS("var i = 1\nvar n = -2\nvar d = 1.5\nvar b = true\nvar s = \"x\"\nvar p = (3)\nvar t = \"\\(1)\"\n"),
           EXPANDED("@ObservationIgnored private var _i = 1\nvar i: Int " ACCESSORS("i")
                    "@ObservationIgnored private var _n = -2\nvar n: Int " ACCESSORS("n")
                    "@ObservationIgnored private var _d = 1.5\nvar d: Double " ACCESSORS("d")
                    "@ObservationIgnored private var _b = true\nvar b: Bool " ACCESSORS("b")
                    "@ObservationIgnored private var _s = \"x\"\nvar s: String " ACCESSORS("s")
                    "@ObservationIgnored private var _p = (3)\nvar p: Int " ACCESSORS("p")
                    "@ObservationIgnored private var _t = \"\\(1)\"\nvar t: String " ACCESSORS("t")));
    expect("collections, casts and zero-argument initializers are inferred too",
           TYPES OBS("var a = [1, 2]\nvar b = [\"k\": [1.5]]\nvar c = [Item]()\nvar d = Set<String>()\n"
               "var e = Store()\nvar f = A.B()\nvar g = x as Double\nvar h = [String: Int]()\n"),
           TYPES EXPANDED("@ObservationIgnored private var _a = [1, 2]\nvar a: [Int] " ACCESSORS("a")
                    "@ObservationIgnored private var _b = [\"k\": [1.5]]\nvar b: [String: [Double]] " ACCESSORS("b")
                    "@ObservationIgnored private var _c = [Item]()\nvar c: [Item] " ACCESSORS("c")
                    "@ObservationIgnored private var _d = Set<String>()\nvar d: Set<String> " ACCESSORS("d")
                    "@ObservationIgnored private var _e = Store()\nvar e: Store " ACCESSORS("e")
                    "@ObservationIgnored private var _f = A.B()\nvar f: A.B " ACCESSORS("f")
                    "@ObservationIgnored private var _g = x as Double\nvar g: Double " ACCESSORS("g")
                    "@ObservationIgnored private var _h = [String: Int]()\nvar h: [String: Int] " ACCESSORS("h")));

    expect("storage modifiers move to the backing property; access stays on the property",
           OBS("weak var w: M?\nunowned var u: M\nunowned(unsafe) var v: M\nnonisolated(unsafe) var n: Int = 0\n"
               "public private(set) var p: Int = 0\nfinal var f: Int = 0\n"),
           EXPANDED("@ObservationIgnored private weak var _w: M?\nvar w: M? " ACCESSORS("w")
                    "@ObservationIgnored private unowned var _u: M\nvar u: M " ACCESSORS("u")
                    "@ObservationIgnored private unowned(unsafe) var _v: M\nvar v: M " ACCESSORS("v")
                    "@ObservationIgnored private nonisolated(unsafe) var _n: Int = 0\n"
                    "nonisolated var n: Int " ACCESSORS("n")
                    "@ObservationIgnored private var _p: Int = 0\npublic private(set) var p: Int " ACCESSORS("p")
                    "@ObservationIgnored private final var _f: Int = 0\nfinal var f: Int " ACCESSORS("f")));
    expect("attributes are kept on the property and copied to the backing property",
           OBS("@MainActor @available(macOS 11, *) var a: Int = 0\n"),
           EXPANDED("@MainActor @available(macOS 11, *) @ObservationIgnored private var _a: Int = 0\n"
                    "@MainActor @available(macOS 11, *) var a: Int " ACCESSORS("a")));
    expect("observers keep the names of their parameters, apart from the setter",
           OBS("var a: Int = 0 { willSet(v) { log(v) } didSet(v) { log(v) } }\nvar b: Int = 0 { didSet(newValue) { log(newValue) } }\n"),
           EXPANDED(TRACKED("a", "Int", " = 0 { willSet(v) { log(v) } didSet(v) { log(v) } }")
                    TRACKED("b", "Int", " = 0 { didSet(newValue) { log(newValue) } }")));
#define EMPTY_GETTER "var a: Void {}\n@ViewBuilder var b: some View {}\n"
    expect("a property with an empty getter is computed", OBS(EMPTY_GETTER), EXPANDED(EMPTY_GETTER));
    expect("a property with only an address, _read or _modify is computed",
           OBS("var a: Int { _read { yield b } }\nvar c: Int { unsafeAddress { p } }\nvar d: Int { _read { yield b } _modify { yield &b } }\n"),
           EXPANDED("var a: Int { _read { yield b } }\nvar c: Int { unsafeAddress { p } }\nvar d: Int { _read { yield b } _modify { yield &b } }\n"));
    expect("willSet and didSet stay on the backing storage",
           OBS("var a: Int = 0 { willSet { if newValue < 0 { return }; log() } didSet { save(oldValue) } }\n"),
           EXPANDED("@ObservationIgnored private var _a: Int = 0 "
                    "{ willSet { if newValue < 0 { return }; log() } didSet { save(oldValue) } }\n"
                    "var a: Int " ACCESSORS("a")));
    expect("several bindings are split; a trailing annotation applies to all of them",
           OBS("var a, b: Int\nvar c = 1, d: String = \"x\"\n"),
           EXPANDED(TRACKED("a", "Int", "") TRACKED("b", "Int", "")
                    "@ObservationIgnored private var _c = 1\nvar c: Int " ACCESSORS("c")
                    TRACKED("d", "String", " = \"x\"")));
    expect("a keyword property name keeps its backticks, its backing name needs none",
           OBS("var `class`: Int\ninit() { self.`class` = 1; self.`class` = 2 }\n"),
           EXPANDED("@ObservationIgnored private var _class: Int\nvar `class`: Int " ACCESSORS("class")
                    "init() { self._class = 1; self.`class` = 2 }\n"));
    expect("generic class, superclass, qualified attribute and other attributes",
           "class Base { }\n@MainActor @Observation.Observable public final class Box<T, U>: Base, P where T: Q {\nvar v: T\n}\n",
           "class Base { }\n@MainActor public final class Box<T, U>: Base, P, Observation.Observable where T: Q {\n"
           TRACKED("v", "T", "") REGISTRAR HELPERS("Box<T, U>") "}\n");
    expect("an existing Observable conformance is not repeated",
           "@Observable class M: Observable { }\n", "class M: Observable {\n" REGISTRAR HELPERS("M") "}\n");
    expect("a conformance inherited from a superclass is not repeated",
           "@Observable class C: B { }\nclass B: A { }\n@Observable class A { }\n",
           "class C: B {\n" REGISTRAR HELPERS("C") "}\nclass B: A { }\n"
           "class A: Observation.Observable {\n" REGISTRAR HELPERS("A") "}\n");
    expect("an inheritance cycle ends the search", "@Observable class A: B { }\nclass B: A { }\n",
           "class A: B, Observation.Observable {\n" REGISTRAR HELPERS("A") "}\nclass B: A { }\n");
    expect("a class parameter pack is expanded in the helpers", "@Observable class M<T, each U> { }\n",
           "class M<T, each U>: Observation.Observable {\n" REGISTRAR HELPERS("M<T, repeat each U>") "}\n");
    expect("members selected by #if are expanded",
           OBS("#if arch(arm64)\nvar a: Int = 0\n#else\nvar b: Int = 0\n#endif\n"),
           EXPANDED(TRACKED("a", "Int", " = 0")));
    expect("nested observable class",
           "struct S {\n" OBS("var a: Int = 0\n") "}\n", "struct S {\n" EXPANDED(TRACKED("a", "Int", " = 0")) "}\n");
#define OWN_HELPERS                                                                                              \
    "func access<T>(keyPath: KeyPath<M, T>) { }\n"                                                               \
    "func withMutation<T, R>(keyPath: KeyPath<M, T>, _ body: () throws -> R) rethrows -> R { try body() }\n"
    expect("hand-written helpers are kept", OBS(OWN_HELPERS),
           "class M: Observation.Observable {\n" OWN_HELPERS REGISTRAR SHOULD_NOTIFY_ALL "}\n");
#define NO_HELPERS(MEMBERS) expect("not a helper: " MEMBERS, OBS(MEMBERS "\n"), EXPANDED(MEMBERS "\n"))
    NO_HELPERS("func access(keyPath: KeyPath<M, Int>) { }");
    NO_HELPERS("func access<T>(keyPath: KeyPath<M, T>, note: String) { }");
    NO_HELPERS("func access<T>(keyPath: KeyPath<Other, T>) { }");
    NO_HELPERS("static func access<T>(keyPath: KeyPath<M, T>) { }");
    NO_HELPERS("func withMutation<T>(keyPath: KeyPath<M, T>) { }");
    NO_HELPERS("func withMutation<T, R>(keyPath: KeyPath<M, T>, body: () -> R) { }");
    NO_HELPERS("class func withMutation<T, R>(keyPath: KeyPath<M, T>, _ body: () -> R) { }");
    NO_HELPERS("func access<T: Equatable>(keyPath: KeyPath<M, T>) { }");
    NO_HELPERS("func withMutation<T: Equatable, R>(keyPath: KeyPath<M, T>, _ body: () throws -> R) rethrows -> R { try body() }");
    NO_HELPERS("func withMutation<T, R: Equatable>(keyPath: KeyPath<M, T>, _ body: () throws -> R) rethrows -> R { try body() }");
    expect("a helper may have a where clause or be constrained to Any",
           OBS("func access<T: Any>(keyPath: KeyPath<M, T>) { }\n"
               "func withMutation<T, R>(keyPath: KeyPath<M, T>, _ body: () -> R) -> R where T: Equatable { body() }\n"),
           "class M: Observation.Observable {\nfunc access<T: Any>(keyPath: KeyPath<M, T>) { }\n"
           "func withMutation<T, R>(keyPath: KeyPath<M, T>, _ body: () -> R) -> R where T: Equatable { body() }\n"
           REGISTRAR SHOULD_NOTIFY_ALL "}\n");

    /* shouldNotifyObservers: an own overload replaces those with the same first constraint */
#define NOTIFY(GENERICS) "func shouldNotifyObservers<" GENERICS ">(_ l: T, _ r: T) -> Bool { false }\n"
#define OWN_NOTIFY(NAME, MEMBERS, LEFT)                                      \
    expect("shouldNotifyObservers: " NAME, OBS("var a: Int = 0\n" MEMBERS), \
           "class M: Observation.Observable {\n" TRACKED("a", "Int", " = 0") MEMBERS REGISTRAR ACCESS_AND_MUTATION("M") LEFT "}\n")
#define NOTIFY_ANY SHOULD_NOTIFY("", "true")
#define NOTIFY_EQUATABLE SHOULD_NOTIFY(": Equatable", "lhs != rhs")
#define NOTIFY_OBJECT SHOULD_NOTIFY(": AnyObject", "lhs !== rhs")
#define NOTIFY_BOTH SHOULD_NOTIFY(": Equatable & AnyObject", "lhs != rhs")
    OWN_NOTIFY("no constraint", NOTIFY("T"), NOTIFY_EQUATABLE NOTIFY_OBJECT NOTIFY_BOTH);
    OWN_NOTIFY("Any", NOTIFY("T: Any"), NOTIFY_EQUATABLE NOTIFY_OBJECT NOTIFY_BOTH);
    OWN_NOTIFY("Equatable", NOTIFY("T: Equatable"), NOTIFY_ANY NOTIFY_OBJECT);
    OWN_NOTIFY("Equatable & AnyObject", NOTIFY("T: Equatable & AnyObject"), NOTIFY_ANY NOTIFY_OBJECT);
    OWN_NOTIFY("AnyObject", NOTIFY("T: AnyObject"), NOTIFY_ANY NOTIFY_EQUATABLE NOTIFY_BOTH);
    OWN_NOTIFY("all", NOTIFY("T") NOTIFY("T: Equatable") NOTIFY("T: AnyObject"), "");
    OWN_NOTIFY("another constraint", NOTIFY("T: Hashable"), SHOULD_NOTIFY_ALL);
    OWN_NOTIFY("not generic", "func shouldNotifyObservers(_ l: Int, _ r: Int) -> Bool { false }\n", SHOULD_NOTIFY_ALL);
    OWN_NOTIFY("static", "static " NOTIFY("T"), SHOULD_NOTIFY_ALL);
    OWN_NOTIFY("another label", "func shouldNotifyObservers<T>(_ l: T, to r: T) -> Bool { false }\n", SHOULD_NOTIFY_ALL);
    OWN_NOTIFY("another result", "func shouldNotifyObservers<T>(_ l: T, _ r: T) { }\n", SHOULD_NOTIFY_ALL);
    OWN_NOTIFY("parameters of different constraints",
               "func shouldNotifyObservers<T: Equatable, U>(_ l: T, _ r: U) -> Bool { false }\n", SHOULD_NOTIFY_ALL);
#define NOTIFY_LEFT_SRC(TYPE) \
    OBS("var a: Int = 0\nfunc shouldNotifyObservers<T>(_ l: " TYPE ", _ r: " TYPE ") -> Bool { false }\n")
#define NOTIFY_LEFT(TYPE)                                                                                            \
    expect_warned("shouldNotifyObservers: a parameter of type " TYPE, "overload of 'shouldNotifyObservers'", 1, 1,   \
                  NOTIFY_LEFT_SRC(TYPE), NOTIFY_LEFT_SRC(TYPE))
    NOTIFY_LEFT("[T]");
    NOTIFY_LEFT("T?");
    expect("unrelated functions with the helper names are not mistaken for them",
           OBS("func access(keyPath: String) { }\nfunc withMutation() { }\n"),
           EXPANDED("func access(keyPath: String) { }\nfunc withMutation() { }\n"));

    MacroConfig cfg;
    macro_config_init_defaults(&cfg);
    cfg.emit_observable_helpers = false;
    expect_cfg("emit_observable_helpers = false omits the helpers", OBS("var a: Int = 0\n"),
               "class M: Observation.Observable {\n" TRACKED("a", "Int", " = 0") REGISTRAR "}\n", &cfg);

    /* The type is not certain: expansion goes ahead without the annotation, and warns. */
    const char *const uncertain[] = {
        "URL(string: \"x\")", "[1, 2.5]", "foo()", "Foo { }", "x as? Int", "~1", "[[1], [2.5]]", "[]", "[:]",
        "[\"a\": 1, \"b\": 2.5]", "[\"a\": 1, 2: 1]", "[1] as Set", "x as Unknown", "x as [Set]", "Unknown()",
        "Failable()", "NeedsArgs()", "Generic()", "Function()", "Fruit.Pear()", "Fruit.Lemon()", "Alias()",
        "Conditional()", "Sub()", "T()", "Int(\"5\")", "(1, 2)", "Explicit()", "Item()", "x as Box", "[1] as IDs",
        "[\"a\": [1]] as [String: Set]", "[G<Int>(), G<String>()]", "[A.B(), C.B()]", "[[1: 1], [1.5: 2]]",
        "[[1: 1], [1: 2.5]]", "[1] as Set<_>", "[[1]] as Array<Array>", "x as Outer.Item", "x as Box.Item",
        "x as Set<Unknown>", "UUID()", "Date()", "Shadowed()", "Twice()",
    };
    const char *const decls =
        "struct Failable { init?() { } }\nstruct NeedsArgs { var n: Int }\nstruct Generic<V> { }\n"
        "func Function() -> Int { 1 }\nenum Fruit { case Pear(Int = 1); static func Lemon() -> Int { 1 } }\n"
        "typealias Alias = Failable\nstruct Conditional {\n#if A\ninit?() { }\n#endif\n}\nclass Sub: Other { }\n"
        "struct Explicit { init(n: Int) { } }\nstruct Item { init(a: Int = 0) { } }\nextension Item { init?() { nil } }\n"
        "struct Box<V> { struct Item { init() { } } }\ntypealias IDs = Set\nclass R { }\n"
        "class G<V>: R { override init() { } }\nclass A { class B: R { override init() { } } }\n"
        "class C { class B: R { override init() { } } }\nfunc UUID() -> String { \"\" }\nextension Date { init?() { nil } }\n"
        "struct Shadowed { }\nfunc f() { struct Shadowed { init?() { nil } } }\n"
        "struct Twice { }\nfunc Twice() -> Int { 1 }\n";
    Run r;
    for (size_t i = 0; i < sizeof(uncertain) / sizeof(uncertain[0]); i++) {
        char src[2048], name[128];
        snprintf(src, sizeof(src), "@Observable class M<T> { var v = %s }\n%s", uncertain[i], decls);
        snprintf(name, sizeof(name), "type of `%s` is not guessed", uncertain[i]);
        run_begin(&r, src, NULL);
        const AstDecl *m = r.sf->decls[0]->as.type_decl.members[1];
        check(r.parsed && r.ret && m->kind == DECL_VAR && m->as.var_decl.bindings[0].accessor_count == 3 &&
                  m->as.var_decl.bindings[0].type == NULL && r.res.stats.unexpanded_uses == 1,
              name);
        run_end(&r);
    }

    run_begin(&r, OBS("var a: Int = 1\nvar b: Int = 2\nlet c: Int = 3\n"), NULL);
    check(sv_eq_cstr(r.sf->decls[0]->as.type_decl.members[5]->as.var_decl.bindings[0].pattern->as.ident.name,
                     "_$observationRegistrar"),
          "registrar name");
    check(r.res.stats.observable_classes_expanded == 1 && r.res.stats.observable_props_rewritten == 2 &&
              r.res.stats.unexpanded_uses == 0,
          "observable statistics");
    run_end(&r);

    expect_diag("@Observable on a struct", MACRO_DIAG_ERROR, 2, 1, "can only be applied to a class",
                "\n@Observable struct S { var a: Int = 0 }\n");
    expect_diag("@Observable on an actor", MACRO_DIAG_ERROR, 1, 1, "can only be applied to a class",
                "@Observable actor S { var a: Int = 0 }\n");

    run_begin(&r, OBS("var a: Int = 0\nprivate var _a: Int = 1\n"), NULL);
    check(!r.ret && r.res.diag_count == 1 && strstr(r.res.diags[0].msg, "invalid redeclaration") &&
              sv_eq_cstr(r.res.diags[0].name, "_a") && r.res.diags[0].loc.line == 2,
          "a member that collides with a backing name is an error");
    run_end(&r);
    expect("a static member or function with the backing name does not collide",
           OBS("var a: Int = 0\nstatic let _a: Int = 1\nfunc _a(x: Int) { }\n"),
           EXPANDED(TRACKED("a", "Int", " = 0") "static let _a: Int = 1\nfunc _a(x: Int) { }\n"));
}

/* @Observable class M with one property, whose expansion needs the compiler because of its type. */
static void expect_uncertain_type(const char *name, const char *before, const char *type, const char *init, const char *after) {
    char src[1024], want[8192];
    snprintf(src, sizeof(src), "%s@Observable class M { var\nx%s = %s }%s", before, type, init, after);
    snprintf(want, sizeof(want),
             "%sclass M: Observation.Observable {\n" "@ObservationIgnored private var _x%s = %s\nvar x%s "
             ACCESSORS("x") REGISTRAR HELPERS("M") "}%s", before, type, init, type, after);
    expect_warned(name, "complete type annotation", 2 + count_lines(before), 1, src, want);
}

/* An expanded @Observable class without members, and the conformance added after other inherited types. */
#define EMPTY_OBS(NAME, CLAUSE) "class " NAME CLAUSE " {\n" REGISTRAR HELPERS(NAME) "}\n"
#define ADD_OBS ", Observation.Observable"

static void test_observable_names(void) {
    printf("\n== @Observable and names in the file ==\n");
    /* Annotations a computed property cannot have */
    const char *const unbound[] = {
        ": Set", ": Array", ": Set<_>", ": [_]", ": Set?", ": Box", ": [Box]", ": [String: Box]", ": (Int, Set)",
        ": Box<Set>", ": Alias", ": AliasOfAlias", ": GenericAlias", ": Swift.Set", ": Box.Inner", ": some P", ": () -> Set",
    };
    for (size_t i = 0; i < sizeof(unbound) / sizeof(unbound[0]); i++) {
        char name[128];
        snprintf(name, sizeof(name), "annotation `%s` may lack generic arguments", unbound[i] + 2);
        expect_uncertain_type(name, "", unbound[i], "f()",
                              "\nstruct Box<T> { struct Inner { } }\ntypealias Alias = Set\ntypealias AliasOfAlias = Alias\n"
                              "typealias GenericAlias<T> = [T]\n");
    }
    expect("complete annotations are accepted, also names from other files",
           "protocol P<T> { }\ntypealias Names = Set<String>\n" OBS("var a: Set<Int> = []\nvar b: Elsewhere = f()\n"
           "var c: any P = f()\nvar d: Names = []\nvar e: (Int, () -> Void)? = nil\nvar f: Other.Set = f()\n"),
           "protocol P<T> { }\ntypealias Names = Set<String>\n"
           EXPANDED(TRACKED("a", "Set<Int>", " = []") TRACKED("b", "Elsewhere", " = f()") TRACKED("c", "any P", " = f()")
                    TRACKED("d", "Names", " = []") TRACKED("e", "(Int, () -> Void)?", " = nil") TRACKED("f", "Other.Set", " = f()")));
    expect("a generic class may name itself and its parameters without arguments",
           "@Observable class M<T> { var a: M? = nil; var b: T? = nil }\n",
           "class M<T>: Observation.Observable {\n" TRACKED("a", "M?", " = nil") TRACKED("b", "T?", " = nil")
           REGISTRAR HELPERS("M<T>") "}\n");

    /* Literals */
    expect_uncertain_type("a nested type named String hides the literal's type", "", "", "\"x\"", "\nextension M { enum String { } }\n");
    expect_uncertain_type("IntegerLiteralType changes the type of a literal", "", "", "5", "\ntypealias IntegerLiteralType = Int32\n");
    expect_uncertain_type("... and FloatLiteralType, inside an array", "", "", "[1.5]", "\ntypealias FloatLiteralType = Float\n");
    expect("literal types declared where they are not visible do not matter",
           OBS("var a: Int = 0\nvar b = 1\n") "struct S { struct Int { }; typealias IntegerLiteralType = Int8 }\n"
           "#if os(Linux)\nstruct Int { }\n#endif\n",
           EXPANDED(TRACKED("a", "Int", " = 0") "@ObservationIgnored private var _b = 1\nvar b: Int " ACCESSORS("b"))
           "struct S { struct Int { }; typealias IntegerLiteralType = Int8 }\n");

    /* Lookup */
    expect("types with the same nested names do not disturb each other",
           "struct S { enum State { case a }; struct Item { } }\nstruct Item { }\nextension S { struct Entry { } }\n"
           "@Observable class M { struct State { }; var a = State(); var b = Item() }\n"
           "struct V: View { enum State { case b }; struct Item { init?() { nil } } }\n",
           "struct S { enum State { case a }; struct Item { } }\nstruct Item { }\nextension S { struct Entry { } }\n"
           "class M: Observation.Observable {\n" "struct State { }\n"
           "@ObservationIgnored private var _a = State()\nvar a: State " ACCESSORS("a")
           "@ObservationIgnored private var _b = Item()\nvar b: Item " ACCESSORS("b") REGISTRAR HELPERS("M") "}\n"
           "struct V: View { enum State { case b }; struct Item { init?() { nil } } }\n");
    expect("an expanded class is still default-constructible",
           "@Observable class A { var a: Int = 0 }\n@Observable class M { var x = A() }\n",
           "class A: Observation.Observable {\n" TRACKED("a", "Int", " = 0") REGISTRAR HELPERS("A") "}\n"
           "class M: Observation.Observable {\n" "@ObservationIgnored private var _x = A()\nvar x: A " ACCESSORS("x")
           REGISTRAR HELPERS("M") "}\n");
    expect_uncertain_type("a member type inherited from a class of this file is not guessed",
                          "class Base { struct Item { init?() { nil } } }\nstruct Item { }\n"
                          "class Mid: Base { ", "", "Item()", " }\n");
    expect_uncertain_type("nor is a member of the extended type",
                          "struct Outer { struct Date { init?() { nil } } }\nextension Outer { ", "", "Date()", " }\n");

    /* Conformance */
    expect("an unconditional conformance in an extension is found",
           "@Observable class M { }\nextension M: Observable { }\n", EMPTY_OBS("M", "") "extension M: Observable { }\n");
    expect("a conformance is found through typealiases, protocols and extensions",
           "typealias O = Observable\nprotocol P: O { }\nprotocol Q { }\nclass A: P { }\nclass B { }\n"
           "extension B: Observation.Observable { }\ntypealias T = B\n"
           "@Observable class C1: O { }\n@Observable class C2: A { }\n@Observable class C3: T { }\n"
           "@Observable class C4: Q, P { }\n@Observable class C5: Q & P { }\n",
           "typealias O = Observable\nprotocol P: O { }\nprotocol Q { }\nclass A: P { }\nclass B { }\n"
           "extension B: Observation.Observable { }\ntypealias T = B\n"
           EMPTY_OBS("C1", ": O") EMPTY_OBS("C2", ": A") EMPTY_OBS("C3", ": T") EMPTY_OBS("C4", ": Q, P")
           EMPTY_OBS("C5", ": Q & P"));
    expect("... and from `where Self:`", "protocol P where Self: Observable { }\n@Observable class M: P { }\n",
           "protocol P where Self: Observable { }\n" EMPTY_OBS("M", ": P"));
    expect("a nested superclass is found, also under #if",
           "struct S {\n#if os(macOS)\n@Observable class A { }\n#endif\n@Observable class B: A { }\n}\n@Observable class D: S.A { }\n",
           "struct S {\n" EMPTY_OBS("A", ": Observation.Observable") EMPTY_OBS("B", ": A") "}\n" EMPTY_OBS("D", ": S.A"));
    expect("the project's own type called Observable is not the library's",
           "class Observable<T> { }\n@Observable class M: Observable<Int> { }\n"
           "enum E { protocol Observable { }\n@Observable class N: Observable { } }\n",
           "class Observable<T> { }\n" EMPTY_OBS("M", ": Observable<Int>" ADD_OBS)
           "enum E { protocol Observable { }\n" EMPTY_OBS("N", ": Observable" ADD_OBS) "}\n");
    expect("the conformance added by the expansion does not make lookups uncertain",
           "struct S { protocol Observable { }; struct Int { } }\n" OBS("var a: Bool = true\nvar b = 1\n"),
           "struct S { protocol Observable { }; struct Int { } }\n"
           EXPANDED(TRACKED("a", "Bool", " = true") "@ObservationIgnored private var _b = 1\nvar b: Int " ACCESSORS("b")));
    expect("a superclass's own clause is resolved where it is written",
           "@Observable class Base { }\nclass Mid: Base { }\nstruct Outer { class Base { }\n@Observable class D: Mid { } }\n",
           EMPTY_OBS("Base", ": Observation.Observable") "class Mid: Base { }\nstruct Outer { class Base { }\n"
           EMPTY_OBS("D", ": Mid") "}\n");
    expect("... in both directions",
           "class Base { }\nclass Mid: Base { }\nstruct Outer { @Observable class Base { }\n@Observable class D: Mid { } }\n",
           "class Base { }\nclass Mid: Base { }\nstruct Outer { " EMPTY_OBS("Base", ": Observation.Observable")
           EMPTY_OBS("D", ": Mid" ADD_OBS) "}\n");
    expect("a class's inheritance clause does not see its members",
           "class Base { }\n@Observable class D: Base { @Observable class Base { } }\n",
           "class Base { }\nclass D: Base, Observation.Observable {\n" EMPTY_OBS("Base", ": Observation.Observable")
           REGISTRAR HELPERS("D") "}\n");
#define UNSURE_CONFORMANCE(NAME, LINE, PRE, CLAUSE, POST)                                                   \
    expect_warned(NAME, "already conforms", LINE, 1, PRE "\n@Observable class D" CLAUSE " { }\n" POST,     \
                  PRE "\n" EMPTY_OBS("D", CLAUSE ADD_OBS) POST)
    UNSURE_CONFORMANCE("a superclass qualified with a module name", 2, "class A: Observable { }", ": App.A", "");
    UNSURE_CONFORMANCE("a superclass nested in an extended type", 3,
                       "enum Outer { }\nextension Outer { class Base: Observable { } }", ": Outer.Base", "");
    UNSURE_CONFORMANCE("a superclass that is a member of the extended type", 3,
                       "struct Outer { class Base: Observable { } }\nextension Outer {", ": Base", "}\n");
    expect_warned("a conditional conformance", "already conforms", 1, 1,
                  "@Observable class D<T> { }\nextension D: Observable where T: P { }\n",
                  "class D<T>: Observation.Observable {\n" REGISTRAR HELPERS("D<T>") "}\nextension D: Observable where T: P { }\n");
    expect_diag("a class with a nested type of its own name is left alone", MACRO_DIAG_WARNING, 1, 1, "same name",
                "@Observable class M { var a: Int = 0; struct M { } }\n");
    expect_diag("the project's own macro called Observable is not expanded", MACRO_DIAG_WARNING, 2, 1, "declares this name itself",
                "macro Observable() = #externalMacro(module: \"P\", type: \"T\")\n@Observable class M { var a: Int = 0 }\n");
    expect("init: a superclass is found through a typealias, a protocol is not one",
           "class B { }\nprotocol P { }\ntypealias T = B & P\ntypealias U = P\n"
           "@Observable class M: T { var a: Int = 0; init() { self.a = 1 } }\n"
           "@Observable class N: U { var a: Int = 0; init() { self.a = 1 } }\n",
           "class B { }\nprotocol P { }\ntypealias T = B & P\ntypealias U = P\n"
           "class M: T, Observation.Observable {\n" TRACKED("a", "Int", " = 0") "init() { self._a = 1 }\n" REGISTRAR HELPERS("M") "}\n"
           "class N: U, Observation.Observable {\n" TRACKED("a", "Int", " = 0") "init() { self.a = 1 }\n" REGISTRAR HELPERS("N") "}\n");
}

/* Wraps an init body in a class with tracked properties a, b and c. */
#define ABC "var a: Int\nvar b: Int\nvar c: Int?\n"
#define ABC_X TRACKED("a", "Int", "") TRACKED("b", "Int", "") TRACKED("c", "Int?", "")
#define EXPECT_INIT(NAME, SRC, WANT) expect("init: " NAME, OBS(ABC SRC "\n"), EXPANDED(ABC_X WANT "\n"))

static void test_observable_init(void) {
    printf("\n== @Observable initializers ==\n");
    EXPECT_INIT("self.x and bare x", "init() { self.a = 1; b = 2 }", "init() { self._a = 1; self._b = 2 }");
    EXPECT_INIT("a parameter shadows a bare name but not self.x",
                "init(a: Int, x b: Int) { self.a = a; b = 3; self.b = b }",
                "init(a: Int, x b: Int) { self._a = a; b = 3; self._b = b }");
    EXPECT_INIT("a local shadows from its declaration to the end of its scope",
                "init() { a = 1; do { var a = 0; a = 2; self.a = a }; a = 3; var b = 0; b = 4 }",
                "init() { self._a = 1; do { var a = 0; a = 2; self._a = a }; self._a = 3; var b = 0; b = 4 }");
    EXPECT_INIT("tuple assignment", "init() { (self.a, b) = (1, 2) }", "init() { (self._a, self._b) = (1, 2) }");
    EXPECT_INIT("wildcard and tuple locals", "init() { let (a, _) = f(); a = 1; b = 2 }",
                "init() { let (a, _) = f(); a = 1; self._b = 2 }");
    EXPECT_INIT("try and await",
                "init() async throws { try self.a = f(); await c = h(); try await b = g(); try await b = g() }",
                "init() async throws { try self._a = f(); await self._c = h(); try await self._b = g(); try await b = g() }");
    EXPECT_INIT("if let binding is visible in the body only",
                "init() { if var a = f() { a = 1; b = 1 } else if x { a = 2 } else { a = 3 }; a = 4 }",
                "init() { if var a = f() { a = 1; self._b = 1 } else if x { self._a = 2 } else { self._a = 3 }; self._a = 4 }");
    EXPECT_INIT("guard let binding is visible after the guard, not in else",
                "init() { guard var a = f() else { a = 0; return }; a = 1; b = a }",
                "init() { guard var a = f() else { self._a = 0; return }; a = 1; self._b = a }");
    EXPECT_INIT("switch cases",
                "init(k: K) { switch k { case .x(let a): a = 1; b = a\n case .y: a = 2\n default: self.a = 3 } }",
                "init(k: K) { switch k { case .x(let a): a = 1; self._b = a\n case .y: self._a = 2\n default: self._a = 3 } }");
    EXPECT_INIT("every form of binding pattern",
                "init(k: K) { switch k { case let .x(a, z: b): a = 1; b = 1\n case let (a, .y(b)): a = 1; b = 1\n"
                "case let a as Int: a = 1; b = 1\n case let b?: a = 1; b = 1\n case (let a, 3): a = 1; b = 1 }; "
                "if case .x(var a) = k { a = 1; b = 1 }; for case let (a, _)? in s { a = 1; b = 1 }; a = 1 }",
                "init(k: K) { switch k { case let .x(a, z: b): a = 1; b = 1\n case let (a, .y(b)): a = 1; b = 1\n"
                "case let a as Int: a = 1; self._b = 1\n case let b?: self._a = 1; b = 1\n case (let a, 3): a = 1; self._b = 1 }; "
                "if case .x(var a) = k { a = 1; self._b = 1 }; for case let (a, _)? in s { a = 1; self._b = 1 }; self._a = 1 }");
    EXPECT_INIT("a case that compares against a property binds nothing",
                "init(k: Int) { switch k { case b: a = 1; b = 2\n default: break } }",
                "init(k: Int) { switch k { case b: self._a = 1; self._b = 2\n default: break } }");
    EXPECT_INIT("loops",
                "init() { for a in s { a = 1; b = a }; while x { a = 1 }; repeat { b = 1 } while y; "
                "l: for i in s { a = i } }",
                "init() { for a in s { a = 1; self._b = a }; while x { self._a = 1 }; repeat { self._b = 1 } while y; "
                "l: for i in s { self._a = i } }");
    EXPECT_INIT("do and catch",
                "init() { do { a = 1 } catch let b { b = 2; a = 2 } catch { b = 3 } }",
                "init() { do { self._a = 1 } catch let b { b = 2; self._a = 2 } catch { self._b = 3 } }");
    EXPECT_INIT("parentheses",
                "init() { (a = 1); try (self.b = f()) }", "init() { (self._a = 1); try (self._b = f()) }");
    EXPECT_INIT("assignments in both branches of a ternary",
                "init() { x ? (a = 1) : (self.a = 2); b = if x { 1 } else { 2 }; a = 3 }",
                "init() { x ? (self._a = 1) : (self._a = 2); self._b = if x { 1 } else { 2 }; a = 3 }");

    /* From the moment every stored property has a value, assignments go through the setter. */
    EXPECT_INIT("setter once complete", "init() { a = 1; a = 2; b = 1; a = 3; self.b = 2; c = 4 }",
                "init() { self._a = 1; self._a = 2; self._b = 1; a = 3; self.b = 2; c = 4 }");
    EXPECT_INIT("within a tuple assignment", "init() { a = 1; (b, c) = (1, 2) }", "init() { self._a = 1; (self._b, c) = (1, 2) }");
    EXPECT_INIT("compound assignment reads first, so it is always complete",
                "init() { a = 1; b = 2; a += 1 }", "init() { self._a = 1; self._b = 2; a += 1 }");
    EXPECT_INIT("assigning the backing storage directly counts",
                "init() { _a = 1; self._b = 2; a = 3 }", "init() { _a = 1; self._b = 2; a = 3 }");
    EXPECT_INIT("a branch without an assignment leaves self incomplete",
                "init() { a = 1; if x { b = 1 }; a = 2; b = 2; a = 3 }",
                "init() { self._a = 1; if x { self._b = 1 }; self._a = 2; self._b = 2; a = 3 }");
    EXPECT_INIT("a branch that leaves does not count",
                "init() throws { a = 1; if x { b = 1 } else if y { b = 2; a = 5; return } else { throw E() }; a = 2 }",
                "init() throws { self._a = 1; if x { self._b = 1 } else if y { self._b = 2; a = 5; return } else { throw E() }; a = 2 }");
    EXPECT_INIT("known functions that never return",
                "init() { a = 1; if x { b = 1 } else { Swift.fatalError() }; a = 2 }",
                "init() { self._a = 1; if x { self._b = 1 } else { Swift.fatalError() }; a = 2 }");
    EXPECT_INIT("guard", "init() { guard x else { a = 1; b = 1; a = 2; return }; a = 3; b = 4; b = 5 }",
                "init() { guard x else { self._a = 1; self._b = 1; a = 2; return }; self._a = 3; self._b = 4; b = 5 }");
    EXPECT_INIT("switch, break and fallthrough",
                "init() { a = 1; switch k { case 1: b = 1; fallthrough\n case 2: a = 2; b = 2\n default: b = 3 }; a = 4 }",
                "init() { self._a = 1; switch k { case 1: self._b = 1; fallthrough\n case 2: self._a = 2; self._b = 2\n default: self._b = 3 }; a = 4 }");
    EXPECT_INIT("break out of a switch before the assignment",
                "init() { a = 1; switch k { case 1: if x { break }; b = 1\n default: b = 3 }; a = 4 }",
                "init() { self._a = 1; switch k { case 1: if x { break }; self._b = 1\n default: self._b = 3 }; self._a = 4 }");
    EXPECT_INIT("a loop body may not run", "init() { a = 1; for _ in s { b = 1; a = 2 }; a = 3 }",
                "init() { self._a = 1; for _ in s { self._b = 1; a = 2 }; self._a = 3 }");
    EXPECT_INIT("while true is left by break only", "init() { a = 1; while true { b = 1; if x { break } }; a = 3 }",
                "init() { self._a = 1; while true { self._b = 1; if x { break } }; a = 3 }");
    EXPECT_INIT("repeat runs once, unless left early",
                "init() { repeat { a = 1 } while x; repeat { if y { continue }; b = 1 } while x; a = 2 }",
                "init() { repeat { self._a = 1 } while x; repeat { if y { continue }; self._b = 1 } while x; self._a = 2 }");
    EXPECT_INIT("labeled break and continue",
                "init() { a = 1; o: do { if x { break o }; b = 1 }; a = 2; "
                "p: repeat { for _ in s { continue p }; b = 1 } while y; a = 3 }",
                "init() { self._a = 1; o: do { if x { break o }; self._b = 1 }; self._a = 2; "
                "p: repeat { for _ in s { continue p }; self._b = 1 } while y; self._a = 3 }");
    EXPECT_INIT("catch starts where the error was thrown",
                "init() { a = 1; do { b = 1; try f() } catch { a = 2 }; do { try f() } catch { a = 3 } }",
                "init() { self._a = 1; do { self._b = 1; try f() } catch { a = 2 }; do { try f() } catch { a = 3 } }");
    EXPECT_INIT("catch after an assignment that throws",
                "init() { a = 1; do { b = try f() } catch { a = 2; b = 2 }; a = 3 }",
                "init() { self._a = 1; do { self._b = try f() } catch { self._a = 2; self._b = 2 }; a = 3 }");
    EXPECT_INIT("an error passes a catch that does not match everything",
                "init() { a = 1; do { do { try f(); b = 1; try? g() } catch is E { b = 2 }; a = 9 } catch { a = 2 } }",
                "init() { self._a = 1; do { do { try f(); self._b = 1; try? g() } catch is E { self._b = 2 }; a = 9 } catch { self._a = 2 } }");
    EXPECT_INIT("defer once complete", "init() { a = 1; b = 1; defer { a = 2 }; b = 3 }",
                "init() { self._a = 1; self._b = 1; defer { a = 2 }; b = 3 }");
    expect("init: every property has a default", OBS("var a: Int = 0\ninit() { a = 1 }\n"),
           EXPANDED(TRACKED("a", "Int", " = 0") "init() { a = 1 }\n"));
    expect("init: an optional constant has no default",
           OBS("var a: Int\nlet k: Int?\ninit() { self.a = 1; self.a = 2; k = 1; self.a = 3 }\n"),
           EXPANDED(TRACKED("a", "Int", "") "let k: Int?\ninit() { self._a = 1; self._a = 2; k = 1; self.a = 3 }\n"));
    expect("init: ignored and constant properties count, lazy and defaulted ones do not",
           OBS("var a: Int\nlet k: Int\n@ObservationIgnored var i: Int\n@ObservationIgnored lazy var l: Int = 1\n"
               "let d: Int = 1\n@ObservationIgnored var o: Int?\ninit() { a = 1; k = 1; a = 2; i = 1; a = 3 }\n"),
           EXPANDED(TRACKED("a", "Int", "") "let k: Int\n@ObservationIgnored var i: Int\n"
                    "@ObservationIgnored lazy var l: Int = 1\nlet d: Int = 1\n@ObservationIgnored var o: Int?\n"
                    "init() { self._a = 1; k = 1; self._a = 2; i = 1; a = 3 }\n"));
#define SUB(HEAD, BODY) "class B { }\nprotocol P { }\n" HEAD " {\n" BODY "}\n"
#define SUB_X(HEAD, BODY) \
    SUB(HEAD ", Observation.Observable", TRACKED("a", "Int", " = 0") BODY REGISTRAR HELPERS("M"))
    expect("init: a subclass is complete when super.init returns",
           SUB("@Observable class M: B", "var a: Int = 0\ninit() { a = 1; a = 2; super.init(); a = 3 }\n"),
           SUB_X("class M: B", "init() { self._a = 1; self._a = 2; super.init(); a = 3 }\n"));
    expect("init: an implicit super.init comes last",
           SUB("@Observable class M: B", "var a: Int = 0\ninit() { a = 1 }\n"),
           SUB_X("class M: B", "init() { self._a = 1 }\n"));
    expect("init: super.init shows that an unknown type is a superclass",
           SUB("@Observable class M: Elsewhere, Observation.Observable", "var a: Int = 0\ninit() { a = 1; super.init(); a = 2 }\n"),
           SUB_X("class M: Elsewhere", "init() { self._a = 1; super.init(); a = 2 }\n"));
    expect("init: a protocol is not a superclass",
           SUB("@Observable class M: P, @unchecked Sendable", "var a: Int = 0\ninit() { a = 1 }\n"),
           SUB_X("class M: P, @unchecked Sendable", "init() { a = 1 }\n"));

    expect("init: a superclass next to the class is not mistaken for a protocol at file level",
           "protocol B { }\nstruct S { class B { }\n@Observable class M: B { var a: Int = 0; init() { a = 1; a = 2 } } }\n",
           "protocol B { }\nstruct S { class B { }\nclass M: B" ADD_OBS " {\n" TRACKED("a", "Int", " = 0")
           "init() { self._a = 1; self._a = 2 }\n" REGISTRAR HELPERS("M") "}\n}\n");

    /* Not decidable from this file: a warning, and the initializer is left as written. */
#define UNSURE_SUPERCLASS(NAME, PRE)                                                                              \
    expect_undecided("init: " NAME, 2, 10,                                                                       \
                     "protocol B { } " PRE " extension S { @Observable class M: B, Observable { var a: Int = 0; init() {\n" \
                     "         a = 1; a = 2 } } }\n",                                                           \
                     "protocol B { } " PRE " extension S { class M: B, Observable {\n" \
                     TRACKED("a", "Int", " = 0") "init() { a = 1; a = 2 }\n" REGISTRAR HELPERS("M") "} }\n")
    UNSURE_SUPERCLASS("a superclass nested in the extended type", "enum S { class B { } }");
    UNSURE_SUPERCLASS("... in another extension", "enum S { } extension S { class B { } }");
    UNSURE_SUPERCLASS("... inherited by the extended type", "class R { class B { } } class S: R { }");
    expect_undecided("init: unknown superclass or protocol", 5, 10,
                     SUB("@Observable class M: Elsewhere, Observation.Observable", "var a: Int = 0; init() {\n         a = 1 }\n"),
                     SUB_X("class M: Elsewhere", "init() { a = 1 }\n"));
#define EXPECT_UNDECIDED(NAME, COL, SRC) \
    expect_undecided("init: " NAME, 5, COL, OBS(ABC SRC "\n"), EXPANDED(ABC_X SRC "\n"))
    EXPECT_UNDECIDED("defer before self is complete", 18, "init() { defer { a = 2 }; a = 1; b = 1 }");
    EXPECT_UNDECIDED("a call that may never return", 49, "init() { a = 1; if x { b = 1 } else { stop() }; a = 2 }");
    expect_undecided("init: a wrapper that may supply a default", 5, 10,
                     WRAPPER OBS("var a: Int = 0\n@Wrapped @ObservationIgnored var w: Int\ninit() { a = 1 }\n"),
                     WRAPPER EXPANDED(TRACKED("a", "Int", " = 0") "@Wrapped @ObservationIgnored var w: Int\ninit() { a = 1 }\n"));

    EXPECT_INIT("closures and reads go through the property",
                "init() { a = 1; b = self.a + a; run { self.a = 2 }; let h = { self.b = 3 } }",
                "init() { self._a = 1; self._b = self.a + a; run { self.a = 2 }; let h = { self.b = 3 } }");
    EXPECT_INIT("other objects and other members are untouched",
                "init(o: M) { o.a = 1; self.z = 1; self.o.b = 2; self.c = nil }",
                "init(o: M) { o.a = 1; self.z = 1; self.o.b = 2; self._c = nil }");
    EXPECT_INIT("a convenience init uses the setters",
                "convenience init(z: Int) { self.init(); self.a = z; b = z }",
                "convenience init(z: Int) { self.init(); self.a = z; b = z }");
    EXPECT_INIT("ordinary methods use the setters", "func f() { self.a = 1; b = 2 }",
                "func f() { self.a = 1; b = 2 }");
}

/* The init body SRC is left as written; the warning points at the text AT. */
#define EXPECT_UNDECIDED_AT(NAME, AT, SRC) \
    expect_undecided("init: " NAME, 5, (uint32_t)(strstr(SRC, AT) - SRC) + 1, OBS(ABC SRC "\n"), EXPANDED(ABC_X SRC "\n"))

static void test_observable_init_paths(void) {
    printf("\n== @Observable initializers: names and paths ==\n");

    /* Redirected names cannot be captured by locals. */
    EXPECT_INIT("a parameter named like the backing storage",
                "init(k _a: Int) { a = _a; b = 1 }", "init(k _a: Int) { self._a = _a; self._b = 1 }");
    EXPECT_INIT("a variable named like the backing storage",
                "init() { var _b = 3; a = 1; b = 5; _b += 1; a = _b }",
                "init() { var _b = 3; self._a = 1; self._b = 5; _b += 1; a = _b }");
    EXPECT_INIT("optional bindings named like the backing storage",
                "init() { guard let _a = o else { return }; if let _b = o { b = _b }; a = _a; b = _a }",
                "init() { guard let _a = o else { return }; if let _b = o { self._b = _b }; self._a = _a; self._b = _a }");
    EXPECT_INIT("parenthesized self",
                "init() { (self).a = 1; (self.b) = 2; (self).a = 3 }",
                "init() { (self)._a = 1; (self._b) = 2; (self).a = 3 }");
    EXPECT_INIT("parenthesized self in a tuple",
                "init() { ((self).a, self.b) = (1, 2); a = 3 }", "init() { ((self)._a, self._b) = (1, 2); a = 3 }");
    EXPECT_INIT("self.self", "init() { self.self.a = 1; b = 2; a = 3 }", "init() { self.self._a = 1; self._b = 2; a = 3 }");

    /* Functions that never return. */
    EXPECT_INIT("a method called exit returns",
                "init() { let s = S(); s.exit(); a = 1; b = 2; a = 3 }",
                "init() { let s = S(); s.exit(); self._a = 1; self._b = 2; a = 3 }");
    EXPECT_INIT("a local function called exit returns",
                "init() { func exit() { }; if x { exit(); a = 1 } else { a = 2 }; b = 1; b = 2 }",
                "init() { func exit() { }; if x { exit(); self._a = 1 } else { self._a = 2 }; self._b = 1; b = 2 }");
    EXPECT_INIT("fatalError and preconditionFailure do not",
                "init() { if x { a = 1 } else if y { fatalError() } else { preconditionFailure() }; b = 1; b = 2 }",
                "init() { if x { self._a = 1 } else if y { fatalError() } else { preconditionFailure() }; self._b = 1; b = 2 }");
    EXPECT_UNDECIDED_AT("a local function called fatalError", "b = 99",
                        "init() { func fatalError() { }; if x { a = 1 } else { fatalError() }; b = 1; b = 99 }");
#define SHADOWED "init() { if x { a = 1 } else { fatalError() }; b = 1; b = 99 }"
#define EXPECT_SHADOWED(NAME, DECL) \
    expect_undecided("init: " NAME, 5, (uint32_t)(strstr(SHADOWED, "b = 99") - SHADOWED) + 1, \
                     OBS(ABC SHADOWED "\n") DECL "\n", EXPANDED(ABC_X SHADOWED "\n") DECL "\n")
    EXPECT_SHADOWED("fatalError declared in the file", "extension M { func fatalError() { } }");
    EXPECT_SHADOWED("a variable called fatalError", "let fatalError = { }");
#undef SHADOWED
#define SHADOWED "init() { if x { a = 1 } else { Swift.fatalError() }; b = 1; b = 99 }"
    EXPECT_SHADOWED("a type called Swift", "enum Swift { static func fatalError() { } }");
#undef SHADOWED
#define SHADOWED "init() { if x { a = 1 } else { let _: Nothing = stop() }; b = 1; b = 99 }"
    EXPECT_SHADOWED("a typealias of Never", "typealias Nothing = Never");
#undef SHADOWED
    EXPECT_INIT("a switch without cases is never left",
                "init() { if x { switch n { } } else { a = 1 }; b = 1; b = 2 }",
                "init() { if x { switch n { } } else { self._a = 1 }; self._b = 1; b = 2 }");
    const char *const may_not_return[] = {
        "stop()", "exit(1)", "try stop()", "await stop()", "try await stop()", "(stop())", "_ = stop()", "_ = try stop()",
        "try _ = stop()", "_ = o.never", "o.never", "o[1]", "_ = never", "let _: Never = stop()", "let n = stop()",
        "let n: Swift.Never = stop()", "defer { stop() }", "do { stop() }",
        "if y { stop() } else { stop() }",
    };
    for (size_t i = 0; i < sizeof(may_not_return) / sizeof(may_not_return[0]); i++) {
        char init[256], src[1024], want[8192], name[128];
        snprintf(init, sizeof(init), "init() { if x { a = 1 } else { %s }; b = 1; b = 99 }", may_not_return[i]);
        snprintf(src, sizeof(src), OBS(ABC "%s\n"), init);
        snprintf(want, sizeof(want), EXPANDED(ABC_X "%s\n"), init);
        snprintf(name, sizeof(name), "init: `%s` may not return", may_not_return[i]);
        expect_undecided(name, 5, (uint32_t)(strstr(init, "b = 99") - init) + 1, src, want);
    }
    EXPECT_INIT("a call that may not return does not matter if there is a way around it",
                "init() { if x { a = 1 } else { if y { stop() } }; b = 1; b = 2; a = 2 }",
                "init() { if x { self._a = 1 } else { if y { stop() } }; self._b = 1; self._b = 2; self._a = 2 }");
    EXPECT_INIT("a call that may not return does not matter if the other paths agree",
                "init() { if x { log() } else { log(); a = 1 }; a = 2; b = 1; b = 2 }",
                "init() { if x { log() } else { log(); self._a = 1 }; self._a = 2; self._b = 1; b = 2 }");

    /* Errors. */
    EXPECT_UNDECIDED_AT("a try that may not throw", "b = 99",
                        "init() { do { try f(); a = 1 } catch { }; b = 1; b = 99 }");
    EXPECT_INIT("an explicit throw is certain",
                "init() { do { if x { throw E() }; a = 1 } catch { }; b = 1; a = 2; b = 2 }",
                "init() { do { if x { throw E() }; self._a = 1 } catch { }; self._b = 1; self._a = 2; b = 2 }");
    EXPECT_INIT("try? and try! keep their errors",
                "init() { do { let v: Int? = try? f(try 1); a = try! g(); c = try g() } catch { b = 1; a = 2 }; b = 4; b = 5 }",
                "init() { do { let v: Int? = try? f(try 1); self._a = try! g(); self._c = try g() } "
                "catch { self._b = 1; a = 2 }; self._b = 4; b = 5 }");
    EXPECT_UNDECIDED_AT("... but an argument may never return", "b = 4",
                        "init() { do { let v: Int? = try? f(try g()); a = try! g(); c = try g() } catch { b = 1; a = 2 }; b = 4; b = 5 }");
    EXPECT_UNDECIDED_AT("catch clauses that may be exhaustive together", "b = 99",
                        "init() { do { do { try f(); a = 1 } catch T.p { a = 2 } catch T.q { a = 3 } } catch { }; b = 1; b = 99 }");
    EXPECT_UNDECIDED_AT("a caught value that is compared, not bound", "a = 99",
                        "init() { do { do { try f(); a = 1 } catch e { a = 2 } } catch { }; b = 1; a = 99; b = 6 }");
    EXPECT_UNDECIDED_AT("try? covers the assignment", "a = 99", "init() { try? self.a = f(); b = 1; a = 99; b = 2 }");
    EXPECT_INIT("assignment under try? before the last property",
                "init() { try? a = f(); a = 2; b = 1; b = 2 }", "init() { try? self._a = f(); self._a = 2; self._b = 1; b = 2 }");
    EXPECT_INIT("a do without catch passes errors on",
                "init() { do { do { a = try f() }; b = try g() } catch { a = 1; b = 1 }; a = 2 }",
                "init() { do { do { self._a = try f() }; self._b = try g() } catch { self._a = 1; self._b = 1 }; a = 2 }");
    EXPECT_UNDECIDED_AT("try in a case pattern", "a = 99",
                        "init() { do { switch k { case try g(): a = 1; default: a = 2 } } catch { }; b = 1; a = 99 }");
    EXPECT_UNDECIDED_AT("try in a where clause", "a = 99",
                        "init() { do { switch k { case 1 where try g(): a = 1; default: a = 2 } } catch { }; b = 1; a = 99 }");
    EXPECT_UNDECIDED_AT("try in an if case pattern", "a = 99",
                        "init() { do { if case try g() = k { }; a = 1 } catch { }; b = 1; a = 99 }");
    EXPECT_UNDECIDED_AT("try in a for case pattern", "a = 99",
                        "init() { do { for case try g() in s { }; a = 1 } catch { }; b = 1; a = 99 }");
    EXPECT_INIT("continue reaches the condition of a repeat loop",
                "init() { do { repeat { if x { continue }; a = 1 } while try g() == 2; a = 9 } catch { b = 1; a = 2 }; b = 4; b = 3 }",
                "init() { do { repeat { if x { continue }; self._a = 1 } while try g() == 2; self._a = 9 } "
                "catch { self._b = 1; self._a = 2 }; self._b = 4; b = 3 }");

    /* Conditions the compiler folds. */
#define EXPECT_A_ASSIGNED(NAME, SRC, WANT) \
    EXPECT_INIT(NAME, "init() { " SRC "; b = 1; b = 2 }", "init() { " WANT "; self._b = 1; b = 2 }")
    EXPECT_A_ASSIGNED("if false", "if false { log() } else { a = 1 }", "if false { log() } else { self._a = 1 }");
    EXPECT_INIT("if true", "init() { if true { a = 1 }; b = 1; a = 1; b = 3 }",
                "init() { if true { self._a = 1 }; self._b = 1; a = 1; b = 3 }");
    EXPECT_A_ASSIGNED("a false condition in a list", "if x, false { } else { a = 1 }", "if x, false { } else { self._a = 1 }");
    EXPECT_A_ASSIGNED("while (true)", "while (true) { a = 1; break }", "while (true) { self._a = 1; break }");
    EXPECT_A_ASSIGNED("while true, true", "while true, true { a = 1; break }", "while true, true { self._a = 1; break }");
    EXPECT_A_ASSIGNED("constant ternary", "true ? (a = 1) : log()", "true ? (self._a = 1) : log()");
    EXPECT_A_ASSIGNED("repeat while true", "if x { a = 1 } else { repeat { if y { throw E() } } while true }",
                      "if x { self._a = 1 } else { repeat { if y { throw E() } } while true }");
    EXPECT_A_ASSIGNED("a labeled loop is left by its label", "o: while true { while x { a = 1; break o } }",
                      "o: while true { while x { self._a = 1; break o } }");
    EXPECT_UNDECIDED_AT("availability", "b = 99", "init() { if #available(macOS 10, *) { a = 1 }; b = 1; b = 99 }");
    EXPECT_UNDECIDED_AT("another constant condition", "b = 99", "init() { if !false { a = 1 }; b = 1; b = 99 }");
    EXPECT_UNDECIDED_AT("an enum case may be the only one", "b = 99", "init() { if case .x = k { a = 1 }; b = 1; b = 99 }");
    EXPECT_UNDECIDED_AT("a default after enum cases may be unreachable", "b = 99",
                        "init() { switch k { case .x: a = 1; default: break }; b = 1; b = 99 }");
    EXPECT_INIT("patterns that can fail",
                "init() { if case 1 = k { a = 1 }; if case let v? = o { a = v }; switch k { case 1: a = 1; default: break }; "
                "b = 1; b = 2; a = 3; b = 4 }",
                "init() { if case 1 = k { self._a = 1 }; if case let v? = o { self._a = v }; "
                "switch k { case 1: self._a = 1; default: break }; self._b = 1; self._b = 2; self._a = 3; b = 4 }");

    /* Optional chains. */
    EXPECT_INIT("arguments of an optional call may not be evaluated",
                "init() { o?.take((self.a = 1)); self.b = 1; self.a = 2; self.b = 3 }",
                "init() { o?.take((self._a = 1)); self._b = 1; self._a = 2; self.b = 3 }");
    EXPECT_INIT("the right side of an optional assignment may not be evaluated",
                "init() { o?.x = f((a = 1)); b = 1; a = 2; b = 3 }",
                "init() { o?.x = f((self._a = 1)); self._b = 1; self._a = 2; b = 3 }");

    /* Default values. */
    expect("init: a tuple of optionals and () start out as nil",
           OBS("var a: Int = 0\n@ObservationIgnored var o: (Int?, s: (String?, ()))\nvar p: (Int?, Int!)\n"
               "init() { a = 1; p = q; a = 2 }\n"),
           EXPANDED(TRACKED("a", "Int", " = 0") "@ObservationIgnored var o: (Int?, s: (String?, ()))\n"
                    TRACKED("p", "(Int?, Int!)", "") "init() { a = 1; p = q; a = 2 }\n"));
    expect("init: other tuples and Optional<T> do not",
           OBS("var a: Int = 0\n@ObservationIgnored var o: (Int?, Int)\n@ObservationIgnored var w: Optional<Int>\n"
               "init() { a = 1; o = q; a = 2; w = nil; a = 4 }\n"),
           EXPANDED(TRACKED("a", "Int", " = 0") "@ObservationIgnored var o: (Int?, Int)\n"
                    "@ObservationIgnored var w: Optional<Int>\n"
                    "init() { self._a = 1; o = q; self._a = 2; w = nil; a = 4 }\n"));
    expect("init: a constant of type () needs no value",
           OBS("var a: Int = 0\nlet v: ()\ninit() { a = 1; v = (); a = 2 }\n"),
           EXPANDED(TRACKED("a", "Int", " = 0") "let v: ()\ninit() { a = 1; v = (); a = 2 }\n"));
    expect("init: a constant tuple with an optional needs a value",
           OBS("var a: Int = 0\nlet v: (Int?, ())\ninit() { a = 1; v = q; a = 2 }\n"),
           EXPANDED(TRACKED("a", "Int", " = 0") "let v: (Int?, ())\ninit() { self._a = 1; v = q; a = 2 }\n"));
    expect_undecided("init: Void needs no value, but the name may mean another type", 4, 10,
                     OBS("var a: Int = 0\n@ObservationIgnored var v: Void\ninit() { a = 1 }\n"),
                     EXPANDED(TRACKED("a", "Int", " = 0") "@ObservationIgnored var v: Void\ninit() { a = 1 }\n"));
    expect_undecided("init: nor does a typealias of ()", 5, 10,
                     "typealias Unit = ()\n" OBS("var a: Int = 0\n@ObservationIgnored var v: Unit\ninit() { a = 1 }\n"),
                     "typealias Unit = ()\n" EXPANDED(TRACKED("a", "Int", " = 0") "@ObservationIgnored var v: Unit\ninit() { a = 1 }\n"));
    expect("init: a typealias of an optional has no default",
           "typealias Maybe = Int?\n" OBS("var a: Int = 0\nvar o: Maybe\ninit() { a = 1; o = 2; a = 3 }\n"),
           "typealias Maybe = Int?\n" EXPANDED(TRACKED("a", "Int", " = 0") TRACKED("o", "Maybe", "")
                                              "init() { self._a = 1; self._o = 2; a = 3 }\n"));
    expect_undecided("init: a defer that initializes an ignored property", 4, 18,
                     OBS("var a: Int = 0\n@ObservationIgnored var i: Int; init() {\n         defer { i = 1 }; a = 1 }\n"),
                     EXPANDED(TRACKED("a", "Int", " = 0") "@ObservationIgnored var i: Int; init() { defer { i = 1 }; a = 1 }\n"));

    /* Deeper than the number of levels that are told apart: undecided, not wrong. */
    char deep[2048];
    size_t n = (size_t)snprintf(deep, sizeof(deep), "@Observable class M { var a: Int; init() { ");
    for (int i = 0; i < 70; i++) n += (size_t)snprintf(deep + n, sizeof(deep) - n, "if x { ");
    n += (size_t)snprintf(deep + n, sizeof(deep) - n, "a = 1 ");
    for (int i = 0; i < 72; i++) n += (size_t)snprintf(deep + n, sizeof(deep) - n, "}");
    Run r;
    run_begin(&r, deep, NULL);
    check(r.parsed && r.ret && r.res.stats.unexpanded_uses == 1, "init: very deep nesting is left to the compiler");
    run_end(&r);
}

static void test_is_observable(void) {
    printf("\n== macro_decl_is_observable ==\n");
    Arena a;
    arena_init(&a, 4096);
    char *copy = NULL;
    bool ok = false;
    SourceFile *sf = parse_owned(&a, "@Observable class A { }\nclass B { }\nclass C: Observable { }\n"
                                     "struct D: Observable { }\nclass E: Other.Observable { }\n"
                                     "@Observable class F: A { }\n", &copy, &ok);
    check(ok && macro_decl_is_observable(sf->decls[0]) && !macro_decl_is_observable(sf->decls[1]) &&
              macro_decl_is_observable(sf->decls[2]) && !macro_decl_is_observable(sf->decls[3]) &&
              !macro_decl_is_observable(sf->decls[4]) && !macro_decl_is_observable(NULL),
          "before expansion");
    macro_expand_file(&a, sf, NULL, NULL);
    check(sf->decls[0]->attrs.count == 0 && macro_decl_is_observable(sf->decls[0]) &&
              !macro_decl_is_observable(sf->decls[1]) && macro_decl_is_observable(sf->decls[5]) &&
              sf->decls[5]->as.type_decl.inherit_count == 1,
          "after expansion, when the attribute is gone, also with an inherited conformance");
    arena_free(&a);
    free(copy);
}

/* ---- @Entry ---- */

#define ENTRY_ACCESSORS(N) \
    "{ get { return self[__Entry_" N ".self] }\n  set { self[__Entry_" N ".self] = newValue } }\n"
#define ENTRY_KEY(N, PROTO, T, V) \
    "private struct __Entry_" N ": " PROTO " { static var defaultValue: " T " { get { return " V " } } }\n"

static void test_entry(void) {
    printf("\n== @Entry ==\n");
    expect("EnvironmentValues",
           "extension EnvironmentValues { @Entry var tint: String = \"red\" }\n",
           "extension EnvironmentValues {\n" ENTRY_KEY("tint", "EnvironmentKey", "String", "\"red\"")
           "var tint: String " ENTRY_ACCESSORS("tint") "}\n");
    expect("Transaction", "extension Transaction { @Entry var fast: Bool = false }\n",
           "extension Transaction {\n" ENTRY_KEY("fast", "TransactionKey", "Bool", "false")
           "var fast: Bool " ENTRY_ACCESSORS("fast") "}\n");
    expect("ContainerValues", "extension ContainerValues { @Entry var n: Int = 1 }\n",
           "extension ContainerValues {\n" ENTRY_KEY("n", "ContainerValueKey", "Int", "1")
           "var n: Int " ENTRY_ACCESSORS("n") "}\n");
    expect("FocusedValues uses a Value typealias and no default",
           "extension FocusedValues { @Entry var a: String?\n@Entry var b: [Int]? = nil }\n",
           "extension FocusedValues {\nprivate struct __Entry_a: FocusedValueKey { typealias Value = String }\n"
           "var a: String? " ENTRY_ACCESSORS("a")
           "private struct __Entry_b: FocusedValueKey { typealias Value = [Int] }\n"
           "var b: [Int]? " ENTRY_ACCESSORS("b") "}\n");
    expect("qualified container and attribute",
           "extension SwiftUI.EnvironmentValues { @SwiftUI.Entry var n: Int = 1 }\n",
           "extension SwiftUI.EnvironmentValues {\n" ENTRY_KEY("n", "EnvironmentKey", "Int", "1")
           "var n: Int " ENTRY_ACCESSORS("n") "}\n");
    expect("an optional without a default is nil; T! has a T? key",
           "extension EnvironmentValues { @Entry var a: Int?\n@Entry var b: Int! }\n",
           "extension EnvironmentValues {\n" ENTRY_KEY("a", "EnvironmentKey", "Int?", "nil")
           "var a: Int? " ENTRY_ACCESSORS("a") ENTRY_KEY("b", "EnvironmentKey", "Int?", "nil")
           "var b: Int! " ENTRY_ACCESSORS("b") "}\n");
    expect("unannotated defaults are inferred",
           "struct Theme { }\nextension EnvironmentValues { @Entry var a = 4\n@Entry var b = Theme() }\n",
           "struct Theme { }\nextension EnvironmentValues {\n" ENTRY_KEY("a", "EnvironmentKey", "Int", "4")
           "var a: Int " ENTRY_ACCESSORS("a") ENTRY_KEY("b", "EnvironmentKey", "Theme", "Theme()")
           "var b: Theme " ENTRY_ACCESSORS("b") "}\n");
    expect("access and attributes stay on the property; the key takes @available only",
           "extension EnvironmentValues {\n@available(macOS 15, *) @MainActor @Entry public private(set) var a: Int = 1\n}\n",
           "extension EnvironmentValues {\n@available(macOS 15, *) " ENTRY_KEY("a", "EnvironmentKey", "Int", "1")
           "@available(macOS 15, *) @MainActor public private(set) var a: Int " ENTRY_ACCESSORS("a") "}\n");
    expect("closure default, keyword name, neighbours and extension access are preserved",
           "public extension EnvironmentValues {\nvar x: Int { 1 }\n@Entry var `in`: () -> Void = { }\nfunc f() { }\n}\n",
           "public extension EnvironmentValues {\nvar x: Int { 1 }\n"
           "private struct __Entry_in: EnvironmentKey { static var defaultValue: () -> Void { get { return { } } } }\n"
           "var `in`: () -> Void " ENTRY_ACCESSORS("in") "func f() { }\n}\n");
    expect("#function in a default names the getter it moves to",
           "extension Transaction { @Entry var f: String = #function }\n",
           "extension Transaction {\n" ENTRY_KEY("f", "TransactionKey", "String", "\"defaultValue\"")
           "var f: String " ENTRY_ACCESSORS("f") "}\n");
    expect("inside #if", "#if os(macOS)\nextension EnvironmentValues {\n#if arch(arm64)\n@Entry var a: Int = 1\n#endif\n}\n#endif\n",
           "extension EnvironmentValues {\n" ENTRY_KEY("a", "EnvironmentKey", "Int", "1") "var a: Int " ENTRY_ACCESSORS("a") "}\n");

    expect_diag("missing default", MACRO_DIAG_ERROR, 2, 31, "missing a default value",
                "import SwiftUI\nextension EnvironmentValues { @Entry var a: Int }\n");
    expect_diag("on a let", MACRO_DIAG_ERROR, 2, 31, "'var' declaration",
                "import SwiftUI\nextension EnvironmentValues { @Entry let a: Int = 1 }\n");
    expect_diag("on a function", MACRO_DIAG_ERROR, 2, 31, "'var' declaration",
                "import SwiftUI\nextension EnvironmentValues { @Entry func a() { } }\n");
    expect_diag("on a static var", MACRO_DIAG_ERROR, 2, 31, "static member",
                "import SwiftUI\nextension EnvironmentValues { @Entry static var a: Int = 1 }\n");
    expect_diag("on a lazy var", MACRO_DIAG_ERROR, 2, 31, "lazy",
                "import SwiftUI\nextension EnvironmentValues { @Entry lazy var a: Int = 1 }\n");
    expect_diag("on a computed property", MACRO_DIAG_ERROR, 2, 31, "stored property",
                "import SwiftUI\nextension EnvironmentValues { @Entry var a: Int { 1 } }\n");
    expect_diag("on several bindings", MACRO_DIAG_ERROR, 2, 31, "simple name",
                "import SwiftUI\nextension EnvironmentValues { @Entry var a = 1, b = 2 }\n");
    expect_diag("on a tuple pattern", MACRO_DIAG_ERROR, 2, 31, "simple name",
                "import SwiftUI\nextension EnvironmentValues { @Entry var (a, b) = (1, 2) }\n");
    expect_diag("FocusedValues, not optional", MACRO_DIAG_ERROR, 2, 27, "must be Optional",
                "import SwiftUI\nextension FocusedValues { @Entry var a: Int = 1 }\n");
    expect_diag("FocusedValues, default is not nil", MACRO_DIAG_ERROR, 2, 27, "must be 'nil'",
                "import SwiftUI\nextension FocusedValues { @Entry var a: Int? = 1 }\n");
    /* Valid programs we cannot expand: a warning, with the source left alone. */
    expect_diag("unknown type is left alone", MACRO_DIAG_WARNING, 1, 31, "type annotation",
                "extension EnvironmentValues { @Entry var a = make(1) }\n");
    expect_diag("a possibly failable initializer is left alone", MACRO_DIAG_WARNING, 1, 31, "type annotation",
                "extension EnvironmentValues { @Entry var a = Foo() }\n");
    expect_diag("without SwiftUI the attribute may be another one", MACRO_DIAG_WARNING, 1, 25, "static member",
                "extension Transaction { @Entry static var a: Int = 1 }\n");
    expect_diag("the project's own Entry", MACRO_DIAG_WARNING, 3, 25, "only expanded inside",
                "import SwiftUI\n@propertyWrapper struct Entry { }\nextension Transaction { @Entry static var a: Int = 1 }\n");
    expect_diag("the project's own container", MACRO_DIAG_WARNING, 3, 25, "only expanded inside",
                "import SwiftUI\nstruct Transaction { }\nextension Transaction { @Entry var a: Int = 1 }\n");
    expect_diag("weak entry is left alone", MACRO_DIAG_WARNING, 1, 31, "weak or unowned",
                "extension EnvironmentValues { @Entry weak var a: C? }\n");
    expect_diag("a project's own @Entry wrapper is left alone", MACRO_DIAG_WARNING, 1, 12, "only expanded inside",
                "struct S { @Entry var a: Int = 1 }\n");
    expect_diag("other extensions are left alone", MACRO_DIAG_WARNING, 1, 31, "only expanded inside",
                "extension Other.Transaction { @Entry var a: Int = 1 }\n");

    /* Names that would mean something else inside the key */
#define ENTRY_LEFT(NAME, MSG, PRE, DECL) \
    expect_diag(NAME, MACRO_DIAG_WARNING, 2, 1, MSG, PRE "; extension EnvironmentValues {\n@Entry " DECL " }\n")
    ENTRY_LEFT("Self in the default", "'Self'", "", "var a: Int = Self.fallback");
    ENTRY_LEFT("Self in the type", "'Self'", "", "var a: Self.Foo = 1");
    ENTRY_LEFT("Self in a cast", "'Self'", "", "var a: Any = [1 as Self.Foo]");
    ENTRY_LEFT("Self in a closure", "'Self'", "", "var a: () -> Int = { let x = 1; if x > 0 { return Self.b }; return x }");
    ENTRY_LEFT("Self in a key path", "'Self'", "", "var a: AnyKeyPath = \\Self.b");
    ENTRY_LEFT("Self in an interpolation", "'Self'", "", "var a: String = \"x\\(Self.b)\"");
    ENTRY_LEFT("a type named like the key's associated type", "'Value'", "struct Value { }", "var a: Value = Value()");
    ENTRY_LEFT("an unbound annotation", "type annotation", "", "var a: Set = [1]");
    ENTRY_LEFT("the project's own key protocol", "key's protocol", "protocol EnvironmentKey { }", "var a: Int = 1");
    ENTRY_LEFT("a nested type named like the literal's", "type annotation", "", "var a = \"x\"; enum String { }");
    ENTRY_LEFT("a nested key protocol", "key's protocol", "", "var a: Int = 1; struct EnvironmentKey { }");
    ENTRY_LEFT("the project's own Entry macro", "only expanded inside", "macro Entry() = #externalMacro(module: \"M\", type: \"T\")",
               "var a: Int = 1");
    expect("an unrelated nested type called Entry does not matter",
           "struct Log { struct Entry { }; struct EnvironmentKey { } }\nextension EnvironmentValues { @Entry var a: Int = 1 }\n",
           "struct Log { struct Entry { }; struct EnvironmentKey { } }\nextension EnvironmentValues {\n"
           ENTRY_KEY("a", "EnvironmentKey", "Int", "1") "var a: Int " ENTRY_ACCESSORS("a") "}\n");

    Run r;
    run_begin(&r, "extension Transaction { @Entry var a: Int = 1 { didSet { f() } }\n@Entry var b: Int = 2 }\n", NULL);
    const AstDecl *ext = r.sf->decls[0];
    check(r.ret && r.res.warning_count == 1 && strstr(r.res.diags[0].msg, "no effect") &&
              ext->as.type_decl.member_count == 4 &&
              ext->as.type_decl.members[1]->as.var_decl.bindings[0].accessor_count == 2,
          "observers are dropped with a warning");
    check(r.res.stats.entry_props_expanded == 2, "entry statistics");
    run_end(&r);
}

/* ---- @OptionSet ---- */

#define RAW(T) "public let rawValue: " T "\npublic init(rawValue: " T ") { self.rawValue = rawValue }\n"
#define OPT(S, N, BIT) "public static let " N ": " S " = " S "(rawValue: 1 << " BIT ")\n"

static void test_option_set(void) {
    printf("\n== @OptionSet ==\n");
    expect("one constant per case, in order",
           "@OptionSet<UInt8> struct Ship { private enum Options: Int { case a; case b, c } }\n",
           "struct Ship: OptionSet {\n" RAW("UInt8") "private enum Options: Int { case a; case b, c }\n"
           OPT("Ship", "a", "0") OPT("Ship", "b", "1") OPT("Ship", "c", "2") "}\n");
    expect("an enum without raw values counts from 0",
           "@OptionSet<Int> struct S { enum Options { case a, b } }\n",
           "struct S: OptionSet {\n" RAW("Int") "enum Options { case a, b }\n" OPT("S", "a", "0") OPT("S", "b", "1") "}\n");
    expect("explicit raw values set the bit and the count continues from them",
           "@OptionSet<UInt64> struct S { enum Options: Int { case a = 3, b; case c = 0x10; case d = 0b1_0; case e = 0o7 } }\n",
           "struct S: OptionSet {\n" RAW("UInt64")
           "enum Options: Int { case a = 3, b; case c = 0x10; case d = 0b1_0; case e = 0o7 }\n"
           OPT("S", "a", "3") OPT("S", "b", "4") OPT("S", "c", "16") OPT("S", "d", "2") OPT("S", "e", "7") "}\n");
    expect("the highest bit of the raw type is usable",
           "@OptionSet<Int8> struct S { enum Options: Int { case top = 7 } }\n",
           "struct S: OptionSet {\n" RAW("Int8") "enum Options: Int { case top = 7 }\n" OPT("S", "top", "7") "}\n");
    expect("qualified attribute and raw type, other attributes, conformances and members kept",
           "@frozen @Swift.OptionSet<Swift.UInt16> public struct S: Sendable, P {\n"
           "static let all: S = [.a]\nenum Options: Int { case a }\nfunc f() { }\n}\n",
           "@frozen public struct S: Sendable, P, OptionSet {\n" RAW("Swift.UInt16")
           "static let all: S = [.a]\nenum Options: Int { case a }\nfunc f() { }\n" OPT("S", "a", "0") "}\n");
    expect("empty argument list", "@OptionSet<Int>( ) struct S { enum Options: Int { case a } }\n",
           "struct S: OptionSet {\n" RAW("Int") "enum Options: Int { case a }\n" OPT("S", "a", "0") "}\n");
    expect("a bit beyond the raw type is legal; the smart shift yields 0",
           "@OptionSet<UInt8> struct S { enum Options: Int { case a = 7, b; case c = 4294967294 } }\n",
           "struct S: OptionSet {\n" RAW("UInt8") "enum Options: Int { case a = 7, b; case c = 4294967294 }\n"
           OPT("S", "a", "7") OPT("S", "b", "8") OPT("S", "c", "4294967294") "}\n");
    expect("project types may share a name with a library type",
           "enum F { typealias Character = UInt8 }\ntypealias Bool = UInt8\n"
           "@OptionSet<F.Character> struct S { enum Options: Int { case a } }\n"
           "@OptionSet<Bool> struct T { enum Options: Int { case a } }\n",
           "enum F { typealias Character = UInt8 }\ntypealias Bool = UInt8\n"
           "struct S: OptionSet {\n" RAW("F.Character") "enum Options: Int { case a }\n" OPT("S", "a", "0") "}\n"
           "struct T: OptionSet {\n" RAW("Bool") "enum Options: Int { case a }\n" OPT("T", "a", "0") "}\n");
    expect("raw type given by a project typealias",
           "@OptionSet<My_Raw1> struct S { enum Options: Int { case a = 40 } }\n",
           "struct S: OptionSet {\n" RAW("My_Raw1") "enum Options: Int { case a = 40 }\n" OPT("S", "a", "40") "}\n");
    expect("hand-written rawValue, init and conformance are not repeated",
           "@OptionSet<Int> struct S: OptionSet { let rawValue: Int\ninit(rawValue: Int) { self.rawValue = rawValue }\n"
           "enum Options: Int { case a } }\n",
           "struct S: OptionSet { let rawValue: Int\ninit(rawValue: Int) { self.rawValue = rawValue }\n"
           "enum Options: Int { case a }\n" OPT("S", "a", "0") "}\n");
    expect("no cases", "@OptionSet<Int> struct S { enum Options: Int { } }\n",
           "struct S: OptionSet {\n" RAW("Int") "enum Options: Int { }\n}\n");
    expect("keyword case name, cases under #if, nested struct",
           "enum N { @OptionSet<Int> struct S { enum Options: Int { case `default`\n#if os(Linux)\ncase x\n#else\ncase y\n#endif\n} } }\n",
           "enum N { struct S: OptionSet {\n" RAW("Int") "enum Options: Int { case `default`\ncase y\n}\n"
           OPT("S", "`default`", "0") "} }\n");

    expect("an unrelated initializer does not replace init(rawValue:)",
           "@OptionSet<Int> struct S { enum Options: Int { case a }\ninit(x: Int) { self.init(rawValue: x) } }\n",
           "struct S: OptionSet {\n" RAW("Int") "enum Options: Int { case a }\ninit(x: Int) { self.init(rawValue: x) }\n"
           OPT("S", "a", "0") "}\n");
    expect("raw types that this file may declare are not rejected",
           "struct Outer { typealias Double = Int; typealias Character = Int }\n"
           "extension Outer { @OptionSet<Double> struct S { enum Options: Int { case a } } }\n"
           "#if os(macOS)\ntypealias Float = Int\n#endif\n@OptionSet<Float> struct T { enum Options: Int { case a } }\n",
           "struct Outer { typealias Double = Int; typealias Character = Int }\nextension Outer { struct S: OptionSet {\n"
           RAW("Double") "enum Options: Int { case a }\n" OPT("S", "a", "0") "} }\n"
           "typealias Float = Int\nstruct T: OptionSet {\n" RAW("Float") "enum Options: Int { case a }\n" OPT("T", "a", "0") "}\n");
    expect("a conformance written through a typealias or protocol is not repeated",
           "typealias O = OptionSet\nprotocol Q: Swift.OptionSet { }\n@OptionSet<Int> struct S: O { enum Options: Int { case a } }\n"
           "@OptionSet<Int> struct T: Q { enum Options: Int { case a } }\n",
           "typealias O = OptionSet\nprotocol Q: Swift.OptionSet { }\nstruct S: O {\n" RAW("Int")
           "enum Options: Int { case a }\n" OPT("S", "a", "0") "}\nstruct T: Q {\n" RAW("Int")
           "enum Options: Int { case a }\n" OPT("T", "a", "0") "}\n");
    expect("rawValue of an unrelated Options does not matter",
           "struct X { enum Options { case a } }\nextension X.Options { var rawValue: Int { 7 } }\n"
           "@OptionSet<Int> struct S { enum Options: Int { case a } }\n",
           "struct X { enum Options { case a } }\nextension X.Options { var rawValue: Int { 7 } }\n"
           "struct S: OptionSet {\n" RAW("Int") "enum Options: Int { case a }\n" OPT("S", "a", "0") "}\n");
    expect_warned("a conformance that may exist", "already conforms", 2, 1,
                  "extension Outer { protocol Q: OptionSet { } }\n@OptionSet<Int> struct S: Outer.Q { enum Options: Int { } }\n",
                  "extension Outer { protocol Q: OptionSet { } }\nstruct S: Outer.Q, OptionSet {\n" RAW("Int")
                  "enum Options: Int { }\n}\n");

    const struct { const char *name; MacroDiagKind kind; const char *msg; const char *src; } invalid[] = {
        { "raw type is not an integer", MACRO_DIAG_ERROR, "must be an integer type", "@OptionSet<String> struct S { enum Options: Int { case a } }\n" },
        { "qualified raw type is not an integer", MACRO_DIAG_ERROR, "must be an integer type", "@OptionSet<Swift.Double> struct S { enum Options: Int { case a } }\n" },
        { "no Options enum", MACRO_DIAG_ERROR, "nested enum named 'Options'", "@OptionSet<Int> struct S { enum Other: Int { case a } }\n" },
        { "on a class", MACRO_DIAG_ERROR, "only be applied to a struct", "@OptionSet<Int> class S { enum Options: Int { case a } }\n" },
        { "on an enum", MACRO_DIAG_ERROR, "only be applied to a struct", "@OptionSet<Int> enum S { enum Options: Int { case a } }\n" },
        { "string-backed options", MACRO_DIAG_ERROR, "integer raw type", "@OptionSet<Int> struct S { enum Options: String { case a } }\n" },
        /* possibly valid: left alone */
        { "options with a protocol only", MACRO_DIAG_WARNING, "have an integer raw type", "@OptionSet<Int> struct S { enum Options: Bits { case a, b } }\n" },
        { "options whose integer type is the project's own", MACRO_DIAG_WARNING, "have an integer raw type", "@OptionSet<Int> struct S { enum Options: Int { case a } }\nprotocol Int { }\n" },
        { "options whose raw type is found through an extension only", MACRO_DIAG_WARNING, "have an integer raw type", "@OptionSet<Int> struct S { enum Options: Bits { case a } }\nextension S { typealias Bits = Int }\n" },
        { "no raw type", MACRO_DIAG_WARNING, "with a raw type", "@OptionSet struct S { enum Options: Int { case a } }\n" },
        { "a project's own attribute", MACRO_DIAG_WARNING, "with a raw type", "@OptionSet class Q { }\n" },
        { "raw type is not a plain name", MACRO_DIAG_WARNING, "plain type name", "@OptionSet<(Int)> struct S { enum Options: Int { case a } }\n" },
        { "generic raw type", MACRO_DIAG_WARNING, "plain type name", "@OptionSet<Array<Int>.Element> struct S { enum Options: Int { case a } }\n" },
        { "macro arguments", MACRO_DIAG_WARNING, "with arguments", "@OptionSet<Int>(\"F\") struct S { enum F: Int { case a } }\n" },
        { "hand-written rawValue in Options", MACRO_DIAG_WARNING, "hand-written", "@OptionSet<Int> struct S { enum Options { case a, b; var rawValue: Int { 3 } } }\n" },
        { "hand-written init(rawValue:) in Options", MACRO_DIAG_WARNING, "hand-written", "@OptionSet<Int> struct S { enum Options: Int { case a; init?(rawValue: Int) { nil } } }\n" },
        { "rawValue in an extension of Options", MACRO_DIAG_WARNING, "hand-written", "@OptionSet<Int> struct S { enum Options { case a } }\nextension S.Options { var rawValue: Int { 7 } }\n" },
        { "rawValue from a protocol", MACRO_DIAG_WARNING, "hand-written", "@OptionSet<Int> struct S { enum Options: P { case a } }\nprotocol P { }\nextension P { var rawValue: Int { 7 } }\n" },
        { "the project's own OptionSet", MACRO_DIAG_WARNING, "declares its own", "@OptionSet<Int> struct S { enum Options: Int { case a } }\nprotocol OptionSet { }\n" },
        { "nested type named like the struct", MACRO_DIAG_WARNING, "same name", "@OptionSet<Int> struct S { enum Options: Int { case a }; struct S { } }\n" },
    };
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); i++) {
        expect_diag(invalid[i].name, invalid[i].kind, 1, 1, invalid[i].msg, invalid[i].src);
    }
#define BAD_CASE(NAME, KIND, MSG, ENUM) \
    expect_diag(NAME, KIND, 2, 6, MSG, "@OptionSet<Int> struct S { static let z: S = []; enum Options" ENUM " }\n")
    BAD_CASE("associated values", MACRO_DIAG_ERROR, "associated values", " {\ncase a(Int) }");
    BAD_CASE("constant already declared", MACRO_DIAG_ERROR, "redeclaration", ": Int {\ncase z }");
    BAD_CASE("negative raw value", MACRO_DIAG_WARNING, "non-negative", ": Int {\ncase a = -1 }");
    BAD_CASE("huge raw value", MACRO_DIAG_WARNING, "non-negative", ": Int {\ncase a = 99999999999999999999 }");
    BAD_CASE("the bit count does not wrap", MACRO_DIAG_WARNING, "non-negative", ": Int {\ncase a = 4294967295, b }");
    BAD_CASE("option named like the struct", MACRO_DIAG_WARNING, "named like its struct", ": Int {\ncase S }");

    Run r;
    run_begin(&r, "@OptionSet<Int> struct S { enum Options: Int { case a, b, c } }\n", NULL);
    check(r.res.stats.option_sets_expanded == 1 && r.res.stats.option_set_cases_synthesized == 3 &&
              r.res.stats.unsupported_macros == 0,
          "option set statistics");
    run_end(&r);
}

/* ---- #Preview ---- */

static void test_preview(void) {
    printf("\n== #Preview ==\n");
    const char *src =
        "import SwiftUI\nstruct V { var a: Int }\n"
        "#Preview { V(a: 1) }\n"
        "#Preview(\"Named\", traits: .sizeThatFitsLayout, .landscapeLeft) { V(a: 2) }\n"
        "@available(iOS 17, *)\n#Preview(\"State\") { @Previewable @State var x = 1; #unknown(x); V(a: x) }\n"
        "#if DEBUG\n#Preview { V(a: 4) }\n#else\n#Preview { V(a: 5) }\n#endif\nstruct W { }\n";
    MacroConfig cfg;
    macro_config_init_defaults(&cfg);
    check(!cfg.keep_preview_stubs, "previews are stripped by default");
    expect("every form is stripped and nothing else changes", src, "import SwiftUI\nstruct V { var a: Int }\nstruct W { }\n");

    Run r;
    run_begin(&r, src, NULL);
    check(r.res.stats.previews_stripped == 4 && r.res.stats.unsupported_macros == 0,
          "previews are counted and their bodies are not diagnosed");
    run_end(&r);

    run_begin(&r, "#Preview { V() }\n", NULL);
    check(r.ret && r.sf->decl_count == 0, "a file containing only a preview becomes empty");
    run_end(&r);

    cfg.keep_preview_stubs = true;
    run_begin(&r, "#Preview { V() }\nstruct S { }\n@available(iOS 17, *)\n#Preview(\"b\") { V() }\n", &cfg);
    Out o = {0};
    for (uint32_t i = 0; i < r.sf->decl_count; i++) dump_decl(&o, r.sf->decls[i]);
    const char *stubs = "\n  func mods=2 __rapidc_preview_0 -> named(Void){ }"
                        "\n  struct mods=0 S [\n  ]"
                        "\n  func mods=2 __rapidc_preview_1 -> named(Void){ }";
    bool same = strcmp(o.data, stubs) == 0;
    if (!check(r.ret && same && r.res.stats.previews_stripped == 2, "keep_preview_stubs leaves one empty function each")) {
        print_first_difference(o.data, stubs);
    }
    free(o.data);
    run_end(&r);
}

/* ---- Interaction, configuration and API compatibility ---- */

static void count_diag(void *ctx, const MacroDiag *diag) {
    (void)diag;
    (*(uint32_t *)ctx)++;
}

static void test_common(void) {
    printf("\n== common ==\n");
    expect("all four macros in one file",
           OBS("var a: Int = 0\n") "extension Transaction { @Entry var t: Int = 1 }\n"
           "@OptionSet<Int> struct S { enum Options: Int { case a } }\n#Preview { V() }\n",
           EXPANDED(TRACKED("a", "Int", " = 0")) "extension Transaction {\n" ENTRY_KEY("t", "TransactionKey", "Int", "1")
           "var t: Int " ENTRY_ACCESSORS("t") "}\nstruct S: OptionSet {\n" RAW("Int")
           "enum Options: Int { case a }\n" OPT("S", "a", "0") "}\n");
    expect("other macros inside expanded declarations still expand",
           OBS("var a: Int = #line\n") "extension Transaction { @Entry var t: Int = #line }\n",
           EXPANDED(TRACKED("a", "Int", " = 2")) "extension Transaction {\n" ENTRY_KEY("t", "TransactionKey", "Int", "4")
           "var t: Int " ENTRY_ACCESSORS("t") "}\n");
    expect("a file without macros is unchanged",
           "import A\nstruct S { @State var a = 1; let b: Int }\nclass C { var x = 0; init() { x = 1 } }\n",
           "import A\nstruct S { @State var a = 1; let b: Int }\nclass C { var x = 0; init() { x = 1 } }\n");

    uint32_t seen = 0;
    MacroConfig cfg;
    macro_config_init_defaults(&cfg);
    cfg.on_diag = count_diag;
    cfg.on_diag_ctx = &seen;
    cfg.flag_unknown_attrs_as_error = true;
    Run r;
    run_begin(&r, "extension Transaction { @Entry var t: Int = 1 }\n@OptionSet<Int> struct S { enum Options: Int { case a } }\n"
                  OBS("@ObservationIgnored var a: Int = 0\n"), &cfg);
    check(r.ret && seen == 0, "expanded macros are not reported as unknown attributes");
    run_end(&r);
    run_begin(&r, "@Mystery class S { }\n@OptionSet<Int> func f() { }\n@Observable enum E { }\n", &cfg);
    check(!r.ret && seen == 3 && r.res.error_count == 3, "unsupported uses reach the diagnostic callback");
    run_end(&r);

    /* An attribute named like a macro of a library may be the project's own. */
    expect("the project's own property wrapper called Tag",
           "@propertyWrapper struct Tag { var wrappedValue: Int }\nstruct S { @Tag var x: Int = 0 }\n",
           "@propertyWrapper struct Tag { var wrappedValue: Int }\nstruct S { @Tag var x: Int = 0 }\n");
    expect_diag("a macro called Tag declared here", MACRO_DIAG_WARNING, 1, 1, "declared in the same file",
                "@Tag struct S { }\nmacro Tag() = #externalMacro(module: \"M\", type: \"T\")\n");
    expect_diag("the library's @Tag", MACRO_DIAG_WARNING, 1, 1, "this macro is not expanded", "@Tag struct S { }\n");
    expect_diag("a macro declaration is valid code", MACRO_DIAG_WARNING, 1, 1, "declared in the project",
                "@attached(member) macro OS() = #externalMacro(module: \"M\", type: \"T\")\n");
    expect_diag("@attached on anything else", MACRO_DIAG_ERROR, 1, 1, "unsupported attached macro", "@attached(member) struct S { }\n");
    const char *const rejected[] = { "Mine", "MainActor" };
    macro_config_init_defaults(&cfg);
    cfg.unsupported_macros = rejected;
    cfg.unsupported_macro_count = 2;
    run_begin(&r, "@Mine struct S { }\n@MainActor struct T { }\n@Model class C { }\n", &cfg);
    check(!r.ret && r.res.error_count == 2 && r.res.warning_count == 1, "the caller can have attributes rejected");
    run_end(&r);
    expect("a macro does not hide a type of the same name",
           "macro Int() = #externalMacro(module: \"M\", type: \"T\")\nextension Transaction { @Entry var t = 1 }\n",
           "macro Int() = #externalMacro(module: \"M\", type: \"T\")\nextension Transaction {\n"
           ENTRY_KEY("t", "TransactionKey", "Int", "1") "var t: Int " ENTRY_ACCESSORS("t") "}\n");

    Arena a;
    arena_init(&a, 4096);
    SourceFile empty = {0};
    MacroExpandResult res;
    check(macro_expand_file(&a, &empty, NULL, &res) && res.ok && empty.decl_count == 0, "empty file, default config");
    check(!macro_expand_file(NULL, &empty, NULL, &res) && !macro_expand_file(&a, NULL, NULL, &res), "missing arguments");
    arena_free(&a);
}

/* ---- Warnings at a given place ---- */

typedef struct Warning {
    const char *at; /* the diagnostic is at the first occurrence of this text; NULL: somewhere */
    const char *msg;
} Warning;

/* expand(src) equals parse(want), with exactly these warnings in this order; src is left as written if want is NULL. */
static void expect_warnings(const char *name, const Warning *w, uint32_t n, const char *src, const char *want) {
    Run r;
    run_begin(&r, src, NULL);
    Arena wa;
    arena_init(&wa, 16 * 1024);
    char *copy = NULL;
    bool ok = false;
    const SourceFile *wsf = parse_owned(&wa, want ? want : src, &copy, &ok);
    char *got = dump_file(r.sf);
    char *exp = dump_file(wsf);
    const bool complete = !strstr(got, "UNDUMPED") && !strstr(exp, "UNDUMPED");
    bool good = r.parsed && ok && complete && r.ret && r.res.ok && r.res.diag_count == n &&
                r.res.stats.unexpanded_uses == n && strcmp(got, exp) == 0;
    for (uint32_t i = 0; good && i < n; i++) {
        const char *at = w[i].at ? strstr(src, w[i].at) : NULL;
        uint32_t line = 1, col = 1;
        for (const char *p = src; at && p < at; p++) {
            col = *p == '\n' ? 1 : col + 1;
            line += *p == '\n';
        }
        const MacroDiag *d = &r.res.diags[i];
        good = d->kind == MACRO_DIAG_WARNING && strstr(d->msg, w[i].msg) &&
               (!w[i].at || (at && d->loc.line == line && d->loc.col == col));
    }
    if (!check(good, name)) {
        for (uint32_t i = 0; i < r.res.diag_count; i++) {
            printf("  diag %u:%u %s\n", r.res.diags[i].loc.line, r.res.diags[i].loc.col, r.res.diags[i].msg);
        }
        if (!complete) printf("  dump is incomplete\n");
        if (strcmp(got, exp) != 0) print_first_difference(got, exp);
    }
    free(got);
    free(exp);
    free(copy);
    arena_free(&wa);
    run_end(&r);
}

static void expect_warning(const char *name, const char *at, const char *msg, const char *src, const char *want) {
    const Warning w = { at, msg };
    expect_warnings(name, &w, 1, src, want);
}

/* One warning at `at`, for results that cannot be written as a source file. `refused`: the file is given up. */
static void expect_only_warning(const char *name, const char *at, const char *msg, bool refused, const char *src) {
    Run r;
    run_begin(&r, src, NULL);
    uint32_t line = 1, col = 1;
    const char *found = strstr(src, at);
    for (const char *p = src; p < found; p++) {
        col = *p == '\n' ? 1 : col + 1;
        line += *p == '\n';
    }
    const MacroDiag *d = r.res.diag_count ? &r.res.diags[0] : NULL;
    check(found && r.parsed && r.res.diag_count == 1 && d->kind == MACRO_DIAG_WARNING && strstr(d->msg, msg) &&
              d->loc.line == line && d->loc.col == col && (r.res.stats.unexpanded_uses == 1) == refused, name);
    run_end(&r);
}

#define FAR_SUPERCLASS "whether a superclass in another file"
#define NEEDS_TYPE "needs a complete type annotation"
#define UNDECIDED "cannot tell whether this assignment"
#define UNKNOWN_ATTR "unknown attribute"
#define LIBRARY_MACRO "this macro is not expanded"

/* ---- Initializers: partial values, wrappers, operators ---- */

/* `a = 99` in INIT is undecided; the members are not tracked, so they are kept as written. */
#define A99_UNDECIDED(NAME, PRE, MEMBERS, INIT)                                       \
    expect_warning("init: " NAME, "a = 99", UNDECIDED, PRE OBS(MEMBERS "var a: Int = 0\n" INIT "\n"), \
                   PRE EXPANDED(MEMBERS TRACKED("a", "Int", " = 0") INIT "\n"))
#define A_DECIDED(NAME, PRE, MEMBERS, INIT, WANT)                             \
    expect("init: " NAME, PRE OBS(MEMBERS "var a: Int = 0\n" INIT "\n"),       \
           PRE EXPANDED(MEMBERS TRACKED("a", "Int", " = 0") WANT "\n"))

static void test_observable_init_parts(void) {
    printf("\n== @Observable initializers: parts, wrappers, operators ==\n");

    /* The language lets a tuple be initialized element by element. */
    A99_UNDECIDED("a tuple constant, element by element", "", "let t: (Int, Int)\n", "init() { t.0 = 1; t.1 = 2; a = 99 }");
    A99_UNDECIDED("... through self", "", "let t: (Int, Int)\n", "init() { self.t.0 = 1; (self.t.1) = 2; a = 99 }");
    A99_UNDECIDED("... by label", "", "let t: (x: Int, y: Int)\n", "init() { t.x = 1; t.y = 2; a = 99 }");
    A99_UNDECIDED("... nested", "", "let t: (Int, (Int, Int))\n", "init() { t.0 = 1; t.1.0 = 2; t.1.1 = 3; a = 99 }");
    A99_UNDECIDED("... of an ignored variable", "", "@ObservationIgnored var t: (Int, Int)\n",
                  "init() { t.0 = 1; t.1 = 2; a = 99 }");
    A_DECIDED("an element assigned after the whole tuple", "", "@ObservationIgnored var t: (Int, Int)\n",
              "init() { a = 1; t = (1, 2); t.0 = 3; a = 4 }", "init() { self._a = 1; t = (1, 2); t.0 = 3; a = 4 }");

    /* init accessors */
#define INIT_ACCESSOR(INIT)                                                                              \
    "@ObservationIgnored private var store: Int\nvar x: Int" INIT                                        \
    " { @storageRestrictions(initializes: store) init(v) { store = v } get { store } set { store = newValue } }\n"
    A99_UNDECIDED("a property with an init accessor", "", INIT_ACCESSOR(""), "init() { x = 1; a = 99 }");
    A99_UNDECIDED("... and an initial value", "", INIT_ACCESSOR(" = 5"), "init() { a = 99 }");

    /* Statements that may never return: `a` or not, b = 1; b = 99 is undecided. */
#define ELSE(STMT) "init() { if x { a = 1 } else { " STMT " }; b = 1; b = 99 }"
#define MAY_NOT_RETURN(STMT) EXPECT_UNDECIDED_AT("may not return: " STMT, "b = 99", ELSE(STMT))
    MAY_NOT_RETURN("1 <!> 2");
    MAY_NOT_RETURN("!!!1");
    MAY_NOT_RETURN("let z = 1 <!> 2");
    MAY_NOT_RETURN("let s: Int = conv(die())");
    MAY_NOT_RETURN("let s = \"\\(die())\"");
    MAY_NOT_RETURN("let s = (die(), 1)");
    MAY_NOT_RETURN("let s: Any = die()");
    MAY_NOT_RETURN("let s = [die()]");
    MAY_NOT_RETURN("s = [die()]");
    MAY_NOT_RETURN("s = conv(die())");
    MAY_NOT_RETURN("if isIt(die()) { }");
    MAY_NOT_RETURN("d[conv(die())] = 4");
    MAY_NOT_RETURN("log += \"\\(die())\"");
    MAY_NOT_RETURN("let s: Empty = mkEmpty()");
    MAY_NOT_RETURN("let s: (Int, Never) = pairNever()");
    MAY_NOT_RETURN("conv(die())");
    MAY_NOT_RETURN("let s: Int = die().hashValue");
    MAY_NOT_RETURN("let s = 1 + die().hashValue");
    MAY_NOT_RETURN("let s: Int = pair().1");
    MAY_NOT_RETURN("let s: Bool = die() == die()");
    MAY_NOT_RETURN("let s: Bool = die() < die()");
    MAY_NOT_RETURN("let s: String = (try! die()).localizedDescription");
    MAY_NOT_RETURN("if die().hashValue == 3 { }");
#define MEMBER_OF_NEVER(NAME, PRE, STMT)                                                    \
    expect_warning("a member of Never: " NAME, "b = 99", UNDECIDED, PRE OBS(ABC ELSE(STMT) "\n"), \
                   PRE EXPANDED(ABC_X ELSE(STMT) "\n"))
    MEMBER_OF_NEVER("in an extension", "extension Never { var five: Int { 5 } }\n", "let s: Int = die().five");
    MEMBER_OF_NEVER("in an extension of its protocol", "extension Error { var five: Int { 5 } }\n", "let s: Int = die().five");
    MEMBER_OF_NEVER("in an extension of a protocol it is given", "protocol P { }\nextension Never: P { }\n"
                    "extension P { var five: Int { 5 } }\n", "let s: Int = die().five");
    MEMBER_OF_NEVER("a labeled element beside one", "func pair() -> (x: Never, n: Int) { fatalError() }\n", "let s: Int = pair().n");
#define RETURNS(STMT)                                                                            \
    EXPECT_INIT("returns: " STMT, "init() { if x { a = 1 } else { " STMT " }; b = 1; b = 99; a = 2; b = 3 }", \
                "init() { if x { self._a = 1 } else { " STMT " }; self._b = 1; self._b = 99; self._a = 2; b = 3 }")
    RETURNS("let s = 1 + 2 * k");
    RETURNS("log += \"x\\(c)\"");
    RETURNS("d[self.c] = 4");
    RETURNS("let n = 1; d[n] = 4; s = [n, n]");
    RETURNS("let s: Int = conv(1)");
    RETURNS("let s: [String] = names()");
    RETURNS("if k > 9 && !y { }");
    RETURNS("log += \"\\(max(1, 3)) \\(String(1).count)\"");
    RETURNS("n += abs(1)");
    RETURNS("let s = name(1).utf8.count");
    RETURNS("var s = \"\"; s = name(1)");
    RETURNS("var s: [Int] = []; s = find(1)");
    MAY_NOT_RETURN("var s: Any = 1; s = die()");
    MAY_NOT_RETURN("var s = \"\"; do { var s: Any = 1; s = die() }");
#define DECLS                                                                                              \
    "var title = \"\"\nvar total: Int = 0\nvar any: Any = 0\nfunc name(_ k: Int) -> String { \"\" }\nfunc setUp() { }\n" \
    "func same<T>(_ x: T) -> T { x }\nfunc die(_ x: Int) -> Int { x }\nstruct Unrelated { var max = 3; func quit() { } }\n"
#define RETURNS_HERE(STMT)                                                                                          \
    expect("returns, by its declaration: " STMT,                                                                    \
           DECLS OBS(ABC "init() { if x { a = 1 } else { " STMT " }; b = 1; b = 99; a = 2; b = 3 }\n"),                \
           DECLS EXPANDED(ABC_X "init() { if x { self._a = 1 } else { " STMT " }; self._b = 1; self._b = 99; self._a = 2; b = 3 }\n"))
#define MAY_NOT_RETURN_HERE(STMT)                                                                                   \
    expect_warning("may not return, by its declaration: " STMT, "b = 99", UNDECIDED, DECLS OBS(ABC ELSE(STMT) "\n"),  \
                   DECLS EXPANDED(ABC_X ELSE(STMT) "\n"))
    RETURNS_HERE("title = String(1)");
    RETURNS_HERE("title = name(1)");
    RETURNS_HERE("total = title.count");
    RETURNS_HERE("log += \"\\(name(1))\"");
    RETURNS_HERE("setUp()");
    RETURNS_HERE("total = max(1, 3)");
    MAY_NOT_RETURN("title = die()");
    MAY_NOT_RETURN_HERE("any = same(die())");
    MAY_NOT_RETURN_HERE("any = die()");
    MAY_NOT_RETURN_HERE("quit()");
    MAY_NOT_RETURN_HERE("let s: Any = die()");
    expect_warning("a class in a function may use a local variable of the same name", "b = 99", UNDECIDED,
                   "var out: Int = 0\nfunc f() { var out: Any = 0\n" OBS(ABC ELSE("out = die()") "\n") "}\n",
                   "var out: Int = 0\nfunc f() { var out: Any = 0\n" EXPANDED(ABC_X ELSE("out = die()") "\n") "}\n");

    /* Cases that are covered by the cases before them */
#define EXPECT_UNDECIDED_CASE(NAME, HEAD, CASES)                                                             \
    expect_warning("init: " NAME, "b = 99", UNDECIDED,                                                       \
                   OBS(ABC "init() { switch " HEAD " { " CASES " }; b = 1; b = 99 }\n"),                      \
                   EXPANDED(ABC_X "init() { switch " HEAD " { " CASES " }; b = 1; b = 99 }\n"))
    EXPECT_UNDECIDED_CASE("a repeated nil case", "o", "case .none: a = 1\n case .some(let x): a = x\n case nil: break");
    EXPECT_UNDECIDED_CASE("a tuple case covered by two others", "(p, q)",
                          "case (true, _): a = 1\n case (false, _): a = 2\n case (_, true): break");
    EXPECT_UNDECIDED_CASE("a guarded case after true and false", "p",
                          "case true: a = 1\n case false: a = 2\n case _ where q: break");
    EXPECT_UNDECIDED_CASE("the same enum case twice", "o", "case .only: a = 1\n case .only: break");
    EXPECT_UNDECIDED_CASE("a default after true and false", "p", "case true: a = 1\n case false: a = 2\n default: break");
    EXPECT_UNDECIDED_CASE("a default after every value of an optional", "o", "case let x?: a = x\n case nil: a = 2\n default: break");
    EXPECT_UNDECIDED_CASE("... and a literal", "o", "case 5: a = 1\n case let x?: a = x\n case nil: a = 2\n default: break");
    EXPECT_UNDECIDED_CASE("... and an optional literal", "o",
                          "case 5?: a = 1\n case let x?: a = x\n case nil: a = 2\n default: break");
    EXPECT_UNDECIDED_CASE("a case after both optional truth values", "o",
                          "case true?: a = 1\n case false?: a = 2\n case _?: break\n case nil: a = 3");
    EXPECT_UNDECIDED_CASE("a default after a constant and every enum case", "e",
                          "case low: a = 1\n case .x: a = 2\n case .y: a = 3\n default: break");
    EXPECT_UNDECIDED_CASE("a default after an enum case and nil", "e", "case .x: a = 1\n case nil: a = 2\n default: break");
#define EXPECT_REACHED(NAME, HEAD, CASES, WANT)                                                              \
    EXPECT_INIT(NAME, "init() { switch " HEAD " { " CASES " }; b = 1; a = 2; b = 2 }",                       \
                "init() { switch " HEAD " { " WANT " }; self._b = 1; self._a = 2; b = 2 }")
    EXPECT_REACHED("optional truth values", "o", "case true?: a = 1\n case false?: log += \"n\"\n case nil: a = 3",
                   "case true?: self._a = 1\n case false?: log += \"n\"\n case nil: self._a = 3");
    EXPECT_REACHED("... written both ways", "o", "case .some(true): a = 1\n case false?: log += \"n\"\n case nil: a = 3",
                   "case .some(true): self._a = 1\n case false?: log += \"n\"\n case nil: self._a = 3");
    EXPECT_REACHED("a default after an optional literal", "o", "case 5?: a = 1\n case nil: a = 3\n default: log += \"n\"",
                   "case 5?: self._a = 1\n case nil: self._a = 3\n default: log += \"n\"");
    EXPECT_REACHED("a default after an optional constant", "o", "case low?: a = 1\n case nil: a = 3\n default: log += \"n\"",
                   "case low?: self._a = 1\n case nil: self._a = 3\n default: log += \"n\"");
    EXPECT_REACHED("a default after constants", "k", "case low: a = 1\n case high: a = 3\n default: log += \"n\"",
                   "case low: self._a = 1\n case high: self._a = 3\n default: log += \"n\"");
    EXPECT_REACHED("a constant beside the enum cases", "e", "case low: a = 1\n case .x: a = 3\n case .y: log += \"n\"",
                   "case low: self._a = 1\n case .x: self._a = 3\n case .y: log += \"n\"");
    EXPECT_REACHED("a default after one truth value", "p", "case true: a = 1\n default: log += \"n\"",
                   "case true: self._a = 1\n default: log += \"n\"");
    EXPECT_REACHED("a default after nil", "o", "case nil: a = 1\n default: log += \"n\"", "case nil: self._a = 1\n default: log += \"n\"");
    EXPECT_REACHED("a default after both truth values, not nil", "o", "case true?, false?: a = 1\n default: log += \"n\"",
                   "case true?, false?: self._a = 1\n default: log += \"n\"");
    EXPECT_REACHED("a default after a guarded case", "k", "case let v where v > 3: a = v\n default: log += \"n\"",
                   "case let v where v > 3: self._a = v\n default: log += \"n\"");
    EXPECT_INIT("a repeated integer literal is checked at run time",
                "init() { switch k { case 0: a = 1\n case 0: break\n default: a = 3 }; b = 1; b = 2; a = 4; b = 5 }",
                "init() { switch k { case 0: self._a = 1\n case 0: break\n default: self._a = 3 }; self._b = 1; self._b = 2; "
                "self._a = 4; b = 5 }");
    EXPECT_INIT("an ordinary switch over an optional",
                "init() { switch o { case .some(let x): b = x; a = 1\n case .none: b = 2 }; a = 2; b = 3 }",
                "init() { switch o { case .some(let x): self._b = x; self._a = 1\n case .none: self._b = 2 }; self._a = 2; b = 3 }");

    /* Property wrappers */
    A_DECIDED("a wrapper with arguments and no type annotation has its value", WRAPPER,
              "@ObservationIgnored @Wrapped(3) var api\n", "init() { a = 1 }", "init() { a = 1 }");
    A99_UNDECIDED("a wrapper with arguments and a type annotation may need one", WRAPPER,
                  "@ObservationIgnored @Wrapped(3) var api: Int\n", "init() { a = 99 }");
    expect("init: assigning the storage of a wrapper initializes its property",
           WRAPPER OBS("@ObservationIgnored @Wrapped var w: Int\nvar a: Int\ninit() { a = 1; _w = Wrapped(wrappedValue: 2); a = 3 }\n"),
           WRAPPER EXPANDED("@ObservationIgnored @Wrapped var w: Int\n" TRACKED("a", "Int", "")
                            "init() { self._a = 1; _w = Wrapped(wrappedValue: 2); a = 3 }\n"));
    const Warning elsewhere[] = { { "@Dep", UNKNOWN_ATTR }, { "a = 99", UNDECIDED } };
    expect_warnings("init: ... declared in another file", elsewhere, 2,
                    OBS("@ObservationIgnored @Dep var api: Int\nvar a: Int = 0\ninit() { a = 99 }\n"),
                    EXPANDED("@ObservationIgnored @Dep var api: Int\n" TRACKED("a", "Int", " = 0") "init() { a = 99 }\n"));
    A_DECIDED("a property named like the storage of another", "",
              "@ObservationIgnored var w: Int\n@ObservationIgnored var _w: Int\n",
              "init() { _w = 1; a = 1; w = 2; a = 3 }", "init() { _w = 1; self._a = 1; w = 2; a = 3 }");

    /* Signs of a superclass that is declared elsewhere */
    const Warning far[] = { { "@Observable", FAR_SUPERCLASS } };
    expect_warnings("init: an override shows that an unknown type is a superclass", far, 1,
                    "@Observable class M: Elsewhere { var a: Int = 0\noverride init() { a = 1 } }\n",
                    "class M: Elsewhere, Observation.Observable {\n" TRACKED("a", "Int", " = 0") "override init() { self._a = 1 }\n"
                    REGISTRAR HELPERS("M") "}\n");
    expect_warnings("init: so does super.init in another initializer", far, 1,
                    "@Observable class M: Elsewhere { var a: Int = 0\ninit(y: Int) { a = y }\n"
                    "init(z: Int) { a = z; super.init(); a = 3 } }\n",
                    "class M: Elsewhere, Observation.Observable {\n" TRACKED("a", "Int", " = 0") "init(y: Int) { self._a = y }\n"
                    "init(z: Int) { self._a = z; super.init(); a = 3 }\n" REGISTRAR HELPERS("M") "}\n");
    expect_warnings("init: super.init in the only initializer", far, 1,
                    "@Observable class M: Elsewhere { var a: Int = 0\ninit() { a = 1; super.init(); a = 2 } }\n",
                    "class M: Elsewhere, Observation.Observable {\n" TRACKED("a", "Int", " = 0")
                    "init() { self._a = 1; super.init(); a = 2 }\n" REGISTRAR HELPERS("M") "}\n");
    const Warning far_and_undecided[] = { { "@Observable", FAR_SUPERCLASS }, { "a = 1", UNDECIDED } };
    expect_warnings("init: without a sign it may be a protocol", far_and_undecided, 2,
                    "@Observable class M: Elsewhere { var a: Int = 0\ninit() { a = 1 } }\n",
                    "class M: Elsewhere, Observation.Observable {\n" TRACKED("a", "Int", " = 0") "init() { a = 1 }\n"
                    REGISTRAR HELPERS("M") "}\n");

    EXPECT_INIT("what an error skipped is not forgotten in the catch clause",
                "init() { do { if k == 0 { noop(); throw E() }; a = 1 } catch { if k > 9 { a = 2 }; b = 1; a = 3 }; b = 4 }",
                "init() { do { if k == 0 { noop(); throw E() }; self._a = 1 } catch { if k > 9 { self._a = 2 }; self._b = 1; "
                "self._a = 3 }; self._b = 4 }");
}

/* ---- Limits and rare forms ---- */

typedef struct Text {
    char *data;
    size_t len, cap;
} Text;

static void add(Text *t, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    va_list again;
    va_copy(again, ap);
    const int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n < 0) abort();
    if (t->len + (size_t)n + 1 > t->cap) {
        t->cap = (t->len + (size_t)n + 1) * 2;
        t->data = realloc(t->data, t->cap);
        if (!t->data) abort();
    }
    vsnprintf(t->data + t->len, (size_t)n + 1, fmt, again);
    va_end(again);
    t->len += (size_t)n;
}

static void add_sum(Text *t, const char *first, int terms) {
    add(t, "%s", first);
    for (int i = 0; i < terms; i++) add(t, " + 1");
}

/* A class with n properties without defaults; all are assigned, then p0 once more. */
static void many_properties(int n, Text *src, Text *want, const char *target, const char *last) {
    add(src, "@Observable class M {\n");
    add(want, "class M: Observation.Observable {\n");
    for (int i = 0; i < n; i++) {
        char name[16];
        snprintf(name, sizeof(name), "p%d", i);
        add(src, "var %s: Int\n", name);
        add(want, "@ObservationIgnored private var _%s: Int\nvar %s: Int ", name, name);
        add(want, ACCESSORS("%s"), name, name, name, name, name, name, name, name, name, name);
    }
    add(src, "init() {\n");
    add(want, "init() {\n");
    for (int i = 0; i < n; i++) {
        add(src, "p%d = 1\n", i);
        add(want, "%sp%d = 1\n", target, i);
    }
    add(src, "p0 = 2 } }\n");
    add(want, "%s = 2 }\n" REGISTRAR HELPERS("M") "}\n", last);
}

static void test_limits(void) {
    printf("\n== limits and rare forms ==\n");
    Text s = {0}, w = {0};
#define RESET() (free(s.data), free(w.data), s = (Text){0}, w = (Text){0})
    many_properties(65, &s, &w, "self._", "p0");
    expect("init: 65 properties, then a setter call", s.data, w.data);
    RESET();
    many_properties(300, &s, &w, "", "p0");
    expect_warning("init: more properties than are told apart", "init()", UNDECIDED, s.data, w.data);
    RESET();

    for (int i = 0; i < 600; i++) add(&s, "protocol P%d: P%d { }\n", i, i + 1);
    add(&s, "protocol P600: Observable { }\n");
    add(&w, "%s" EMPTY_OBS("K", ": P0, Observation.Observable"), s.data);
    add(&s, "@Observable class K: P0 { }\n");
    expect_warning("a conformance behind 600 protocols", "@Observable", "already conforms", s.data, w.data);
    RESET();

    /* A long sum is a tree as deep as it is long: what lies below is unknown, not absent. */
#define TOO_DEEP "nested too deeply to be expanded"
#define AFTER_SUM(NAME, AT, MSG, SRC, WANT)                    \
    do {                                                       \
        add_sum(&s, "let deep = 1", 530);                      \
        add(&w, "%s\n" WANT, s.data);                          \
        add(&s, "\n" SRC);                                     \
        const Warning after[] = { { NULL, TOO_DEEP }, { AT, MSG } }; \
        expect_warnings(NAME, after, 2, s.data, w.data);       \
        RESET();                                               \
    } while (0)
#define UNTYPED(VALUE) "@ObservationIgnored private var _a = " VALUE "\nvar a " ACCESSORS("a")
    AFTER_SUM("a literal in a file with a very long sum", "a = 1", NEEDS_TYPE, OBS("var a = 1\n"), EXPANDED(UNTYPED("1")));
    AFTER_SUM("a nested type in such a file", "a = A.B()", NEEDS_TYPE,
              "struct A { struct B { } }\n" OBS("var a = A.B()\n"), "struct A { struct B { } }\n" EXPANDED(UNTYPED("A.B()")));
    AFTER_SUM("init: fatalError in such a file", "b = 99", UNDECIDED,
              OBS("var a: Int\nvar b: Int\ninit() { if x { a = 1 } else { fatalError() }; b = 1; b = 99 }\n"),
              EXPANDED(TRACKED("a", "Int", "") TRACKED("b", "Int", "")
                       "init() { if x { a = 1 } else { fatalError() }; b = 1; b = 99 }\n"));

    add(&s, "extension Transaction { @Entry var q: Int = ");
    add_sum(&s, "q0", 560);
    add(&s, " }\n");
    const Warning entry[] = { { NULL, TOO_DEEP }, { "@Entry", "'@Entry'" } };
    expect_warnings("@Entry with a very long sum", entry, 2, s.data, NULL);
    RESET();

    add(&s, "struct S { func f() -> Int { ");
    add_sum(&s, "#line", 600);
    add(&s, " } }\n");
    {
        Run r;
        run_begin(&r, s.data, NULL);
        check(r.ret && r.res.diag_count == 1 && r.res.stats.unexpanded_uses == 1 &&
                  strstr(r.res.diags[0].msg, TOO_DEEP) != NULL,
              "an expression that is too deep gives one warning");
        run_end(&r);
    }
    RESET();

    add(&s, "@Observable class M { var a: Int = 0; let b: Int; init() { let z = ");
    add_sum(&s, "{ a = 99; return 1 }()", 300);
    add(&s, "; b = 1 } }\n");
    add(&w, "class M: Observation.Observable {\n" TRACKED("a", "Int", " = 0") "let b: Int; init() { let z = ");
    add_sum(&w, "{ a = 99; return 1 }()", 300);
    add(&w, "; b = 1 }\n" REGISTRAR HELPERS("M") "}\n");
    expect_warning("init: an assignment below a very long sum", NULL, UNDECIDED, s.data, w.data);
    RESET();

    char open[81], close[81], type[256];
    memset(open, '[', 80);
    memset(close, ']', 80);
    open[80] = close[80] = '\0';
    snprintf(type, sizeof(type), ": %sSet%s", open, close);
    expect_uncertain_type("an unbound type 80 levels deep", "", type, "[]", "\n");

    expect("init: an error from an async sequence",
           OBS("var a: Int\ninit(s: S) async { do { for try await x in s { }; a = 1 } catch { a = 2 }; a = 3 }\n"
               "init(t: S) async { a = 1; do { for try await x in t { } } catch { a = 2 } }\n"),
           EXPANDED(TRACKED("a", "Int", "")
                    "init(s: S) async { do { for try await x in s { }; self._a = 1 } catch { self._a = 2 }; a = 3 }\n"
                    "init(t: S) async { self._a = 1; do { for try await x in t { } } catch { a = 2 } }\n"));
    A_DECIDED("a later catch clause that catches everything", "", "@ObservationIgnored var b: Int\n",
              "init() { do { if k { throw E() }; b = 1 } catch E.x { b = 2 } catch { b = 3 }; a = 3 }",
              "init() { do { if k { throw E() }; b = 1 } catch E.x { b = 2 } catch { b = 3 }; a = 3 }");
    A_DECIDED("@NSManaged properties need no value", "", "@ObservationIgnored @NSManaged var m: Int\n", "init() { a = 1 }",
              "init() { a = 1 }");

    /* Names */
    expect_uncertain_type("a type of a function is not visible outside", "func f() { struct Foo { } }\n", "", "Foo()", "\n");
    expect_uncertain_type("a type in an extension of a typealias",
                          "struct Outer { }\ntypealias T = Outer\nextension T { struct Foo { init?() { } } }\nstruct Foo { }\n"
                          "extension Outer { ", "", "Foo()", " }\n");
    expect_uncertain_type("a generic parameter of the function around the class", "struct Foo { }\nfunc f<Foo: P>(_ x: Foo) { ", "",
                          "Foo()", " }\n");
    expect("a type qualified with an imported module is not the one declared here",
           "import Kit\nstruct Foo { init?() { } }\n" OBS("var a: Kit.Foo = f()\nvar c = x as! Int\n"),
           "import Kit\nstruct Foo { init?() { } }\n"
           EXPANDED(TRACKED("a", "Kit.Foo", " = f()")
                    "@ObservationIgnored private var _c = x as! Int\nvar c: Int " ACCESSORS("c")));
    expect_uncertain_type("... but it may be generic", "import Kit\nstruct Foo { }\n", "", "x as! Kit.Foo", "\n");
    expect_uncertain_type("typealiases that name each other", "typealias A = B\ntypealias B = A\nextension A { }\nextension B: P { }\n",
                          ": A.Z", "f()", "\nstruct Q { struct Z { } }\n");
#undef RESET
}

/* ---- @Observable members and types ---- */

static void test_observable_members(void) {
    printf("\n== @Observable: members and types ==\n");
    expect("#function in an observer names the backing storage",
           OBS("var a: Int = 0 { willSet { log(#function) } didSet { let f = { #function }; log(f()) } }\n"
               "@ObservationIgnored var c: Int = 0 { didSet { log(#function) } }\n"
               "func f() { var a: Int = 0 { didSet { log(#function) } }; a = 1 }\n"),
           EXPANDED("@ObservationIgnored private var _a: Int = 0 { willSet { log(\"_a\") } didSet { let f = { \"_a\" }; log(f()) } }\n"
                    "var a: Int " ACCESSORS("a")
                    "@ObservationIgnored var c: Int = 0 { didSet { log(\"c\") } }\n"
                    "func f() { var a: Int = 0 { didSet { log(\"a\") } }; a = 1 }\n"));
    expect("the registrar follows the members, the helpers follow the registrar",
           OBS("let k: Int = 2\nvar a: Int = 0\nfunc f() { }\n"),
           "class M: Observation.Observable {\nlet k: Int = 2\n" TRACKED("a", "Int", " = 0") "func f() { }\n" REGISTRAR HELPERS("M") "}\n");
    expect("an unannotated weak property is optional",
           "class O { }\n" OBS("weak var x = O()\nweak var y = s as! O\nweak var z = s as O?\nunowned var u = s as O\n"),
           "class O { }\n" EXPANDED("@ObservationIgnored private weak var _x = O()\nvar x: O? " ACCESSORS("x")
                                    "@ObservationIgnored private weak var _y = s as! O\nvar y: O? " ACCESSORS("y")
                                    "@ObservationIgnored private weak var _z = s as O?\nvar z: O? " ACCESSORS("z")
                                    "@ObservationIgnored private unowned var _u = s as O\nvar u: O " ACCESSORS("u")));

    /* A superclass in another file */
#define FAR(NAME, PRE, CLAUSE)                                                    \
    expect_warning(NAME, "@Observable", FAR_SUPERCLASS, PRE "@Observable class M" CLAUSE " { }\n", PRE EMPTY_OBS("M", CLAUSE ADD_OBS))
#define NOT_FAR(NAME, PRE, CLAUSE) \
    expect(NAME, PRE "@Observable class M" CLAUSE " { }\n", PRE EMPTY_OBS("M", CLAUSE ADD_OBS))
    FAR("a superclass or protocol from another file", "", ": Elsewhere");
    FAR("... behind a class of this file", "class Mid: Elsewhere { }\n", ": Mid");
    NOT_FAR("known library protocols", "", ": Identifiable, Hashable, Codable, @unchecked Sendable");
    NOT_FAR("a superclass comes first, so this is a protocol", "", ": Sendable, Elsewhere");
    NOT_FAR("a known library class", "", ": NSObject");
    NOT_FAR("... behind a class of this file", "class Mid: NSObject { }\n", ": Mid");
    NOT_FAR("a protocol of this file", "protocol P { }\n", ": P");

    /* Initializers inherited from a superclass */
    expect_uncertain_type("a failable init() may be inherited next to one with a default argument",
                          "class B { init?() { nil }\ninit(z: Int) { } }\n"
                          "class D: B { convenience init(n: Int = 0) { self.init(z: n) } }\n", "", "D()", "\n");
    expect("an init() of the class itself is certain",
           "class B { init?() { nil }\ninit(z: Int) { } }\nclass D: B { override init() { super.init(z: 1) } }\n" OBS("var x = D()\n"),
           "class B { init?() { nil }\ninit(z: Int) { } }\nclass D: B { override init() { super.init(z: 1) } }\n"
           EXPANDED("@ObservationIgnored private var _x = D()\nvar x: D " ACCESSORS("x")));

    expect_uncertain_type("a generic type is not mistaken for the type around the class",
                          "enum A { struct Box<T> { var v: T } }\nenum B { struct Box { } }\nextension B.Box { ", ": A.Box", "f()", " }\n");
    expect_uncertain_type("a qualified name does not take the arguments of the type around the class",
                          "enum A { struct Box<T> { ", ": A.Box", "f()", " } }\n");

    expect_warning("a selector name cannot move to the computed property", "@objc", "selector name",
                   OBS("@objc(foo) var x: Int = 0\n"),
                   EXPANDED("@ObservationIgnored private var _x: Int = 0\n@objc(foo) var x: Int " ACCESSORS("x")));
    expect("@objc without a name", OBS("@objc var x: Int = 0\n"),
           EXPANDED("@objc @ObservationIgnored private var _x: Int = 0\n@objc var x: Int " ACCESSORS("x")));

    /* Names of generic library types that projects also use */
    expect("nil and empty collections show that a name is a complete type",
           OBS("var a: Task? = nil\nvar b: [Result] = []\nvar c: [String: Measurement] = [:]\n"),
           EXPANDED(TRACKED("a", "Task?", " = nil") TRACKED("b", "[Result]", " = []") TRACKED("c", "[String: Measurement]", " = [:]")));
    expect("names from frameworks that the file does not import",
           "import Foundation\n" OBS("var a: State = f()\nvar b: Binding = f()\n"),
           "import Foundation\n" EXPANDED(TRACKED("a", "State", " = f()") TRACKED("b", "Binding", " = f()")));
    expect_uncertain_type("... and that it may import", "import Kit\n", ": Binding", "f()", "\n");
    expect_uncertain_type("a generic type of the standard library", "", ": Result", "f()", "\n");

    expect("the type of an enum case",
           "enum Tab { case home, away(Int); static let main = Tab.home }\n" OBS("var t = Tab.home\n"),
           "enum Tab { case home, away(Int); static let main = Tab.home }\n"
           EXPANDED("@ObservationIgnored private var _t = Tab.home\nvar t: Tab " ACCESSORS("t")));
    expect_uncertain_type("a static member is not a case", "enum Tab { case home; static let main = 1 }\n", "", "Tab.main", "\n");
    expect_uncertain_type("a case with a payload is a function", "enum Tab { case away(Int) }\n", "", "Tab.away", "\n");
    expect_uncertain_type("a case of a generic enum", "enum Tab<T> { case home }\n", "", "Tab.home", "\n");
    expect("an option set can be created without arguments",
           "struct S: OptionSet { let rawValue: Int }\n" OBS("var s = S()\n"),
           "struct S: OptionSet { let rawValue: Int }\n"
           EXPANDED("@ObservationIgnored private var _s = S()\nvar s: S " ACCESSORS("s")));
    expect("... also if the conformance comes from the macro",
           "@OptionSet<Int> struct S { enum Options: Int { case a } }\n" OBS("var s = S()\n"),
           "struct S: OptionSet {\n" RAW("Int") "enum Options: Int { case a }\n" OPT("S", "a", "0") "}\n"
           EXPANDED("@ObservationIgnored private var _s = S()\nvar s: S " ACCESSORS("s")));

    /* Each alias is qualified by the next one twice: without a limit the search doubles at every step. */
    Text s = {0}, w = {0};
    for (int i = 0; i < 40; i++) add(&s, "typealias A%d = A%d.A%d.B\n", i, i + 1, i + 1);
    add(&s, "extension A0: Observable { }\n");
    add(&w, "%sclass M: Observation.Observable {\n" TRACKED("a", "Int", " = 0") REGISTRAR HELPERS("M") "}\n", s.data);
    add(&s, OBS("var a: Int = 0\n"));
    expect_warning("aliases qualified by aliases", "@Observable", "already conforms", s.data, w.data);
    free(s.data);
    free(w.data);
}

/* ---- Literals, #if and option sets ---- */

/* Uses that only the reference compiler can handle: one warning each, never an error, the tree as parsed. */
static void test_left_to_compiler(void) {
    const Warning model[] = {
        { "@Model", LIBRARY_MACRO }, { "@SwiftData.Model", LIBRARY_MACRO }, { "@Attribute", LIBRARY_MACRO },
        { "@Relationship", LIBRARY_MACRO }, { "@Transient", LIBRARY_MACRO },
        { "#Index", "freestanding macros are not expanded" }, { "#Unique", "freestanding macros are not expanded" },
    };
    expect_warnings("persistent models", model, 7,
                    "@Model final class A { var n = 1 }\n@SwiftData.Model final class B {\n"
                    "@Attribute(.unique) var id: Int = 0\n@Relationship(deleteRule: .cascade) var all: [A] = []\n"
                    "@Transient var t = 0\n#Index<B>([\\.id])\n#Unique<B>([\\.id])\n}\n", NULL);
    const Warning views[] = { { "@Query", LIBRARY_MACRO }, { "@Generable", LIBRARY_MACRO }, { "@Guide", LIBRARY_MACRO },
                              { "@Suite", LIBRARY_MACRO }, { "@Test", LIBRARY_MACRO }, { "@Previewable", LIBRARY_MACRO } };
    expect_warnings("macros on properties, types and functions", views, 6,
                    "struct V { @Query(sort: \\A.n) var all: [A] }\n@Generable struct R { @Guide(description: \"d\") var t: String }\n"
                    "@Suite struct T { @Test(\"name\") func f() { } }\nfunc g() { @Previewable @State var x = 1 }\n", NULL);
#define FREESTANDING "freestanding macros are not expanded"
    const Warning exprs[] = { { "#Predicate", FREESTANDING }, { "#Expression", FREESTANDING }, { "#URL", FREESTANDING },
                              { "#bundle", FREESTANDING }, { "#expect", FREESTANDING }, { "#require", FREESTANDING } };
    expect_warnings("macros in expressions, arguments included", exprs, 6,
                    "let p = #Predicate<A> { $0.n == 1 && $0.at == #line }\nlet e = #Expression<A, Int> { $0.n }\n"
                    "let u = #URL(\"https://example.com\")\nlet b = f(bundle: #bundle)\n"
                    "func t() throws { #expect(a == #line); let v = try #require(o) }\n", NULL);

    const Warning unknown[] = { { "@Mystery ", UNKNOWN_ATTR }, { "@Kit.Mystery", UNKNOWN_ATTR }, { "@Boxed<", UNKNOWN_ATTR },
                                { "@Build ", UNKNOWN_ATTR }, { "@DataActor", UNKNOWN_ATTR }, { "@Traced", UNKNOWN_ATTR },
                                { "@Peer", UNKNOWN_ATTR }, { "@Local", UNKNOWN_ATTR } };
    expect_warnings("attributes that may be macros of another file", unknown, 8,
                    "@Mystery struct A { }\n@Kit.Mystery(1) enum B { }\nstruct C { @Boxed<Int> var x: Int\n"
                    "@Build func b() { }\nvar y: Int { @DataActor get { 1 } }\nsubscript(i: Int) -> Int { @Traced get { 1 } } }\n"
                    "enum E { @Peer case a }\nfunc f() { @Local var z = 1 }\n", NULL);
    const Warning in_params[] = { { "@Wrap1", UNKNOWN_ATTR }, { "@Build2", UNKNOWN_ATTR }, { "@Build3", UNKNOWN_ATTR },
                                  { "@Build4", UNKNOWN_ATTR }, { "@Wrap5", UNKNOWN_ATTR } };
    expect_warnings("attributes of parameters", in_params, 5,
                    "func f(@Wrap1 x: Int, @ViewBuilder v: () -> Int) { }\nstruct S { init(@Build2 _ c: () -> Int) { }\n"
                    "subscript(@Build3 c: () -> Int) -> Int { 1 } }\nprotocol P { func g(@Build4 _ c: @escaping () -> Int) }\n"
                    "let h = { (@Wrap5 x: Int) in x }\n", NULL);
#define ON_TYPE(N) { "@Net" #N " ", UNKNOWN_ATTR }
    const Warning in_types[] = { ON_TYPE(1), ON_TYPE(2), ON_TYPE(3), ON_TYPE(4), ON_TYPE(5), ON_TYPE(6),
                                 ON_TYPE(7), ON_TYPE(8), ON_TYPE(9), ON_TYPE(10), ON_TYPE(11) };
    expect_warnings("attributes inside types", in_types, 11,
                    "typealias A = @Net1 () -> Void\nvar b: (@Net2 () -> Void)?\nlet c: [String: [@Net3 () -> Void]] = [:]\n"
                    "func d(_ f: @escaping @Net4 () -> Void) -> @Net5 () -> Void { f }\nenum E { case a(@Net6 () -> Void) }\n"
                    "let g = x as! @Net7 () -> Void\nlet h = { (f: @Net8 () -> Void) -> Void in f() }\n"
                    "let i = Array<@Net9 () -> Void>()\nstruct J: @Net10 P { }\nfunc k() { if let f: @Net11 () -> Void = o { f() } }\n", NULL);
    const Warning kept_by_parser[] = { { "@Net1", UNKNOWN_ATTR }, { "@Net2", UNKNOWN_ATTR }, ON_TYPE(3), { "@Net4", UNKNOWN_ATTR }, ON_TYPE(5) };
    expect_warnings("attributes of closures and generic parameters, and in the type of a for-in", kept_by_parser, 5,
                    "let a = { @Net1 in b() }\nlet c = { @Net2 [d] (e: Int) async -> Int in e }\n"
                    "func f(_ g: [() -> Void]) { for h: @Net3 () -> Void in g { h() } }\nstruct I<@Net4 T> { }\n"
                    "let j = \\K.l<@Net5 () -> Void>\n", NULL);
#define KNOWN_CLOSURE "let a = { @MainActor in b() }\nlet c = { @Sendable @MainActor [d] (e: Int) in e }\nfunc f() { for g: Int in h { i(g) } }\n"
    expect("... where they are known", KNOWN_CLOSURE, KNOWN_CLOSURE);
    const Warning in_clauses[] = { ON_TYPE(1), ON_TYPE(2), ON_TYPE(3), ON_TYPE(4), ON_TYPE(5), ON_TYPE(6), ON_TYPE(7),
                                   ON_TYPE(8), ON_TYPE(9), ON_TYPE(10), ON_TYPE(11) };
    expect_warnings("attributes inside types of clauses; one that several bindings share counts once", in_clauses, 11,
                    "extension A where T == @Net1 () -> Void { }\nextension A<@Net2 () -> Int> { }\n"
                    "func b<T: P>(_ t: T) where T.A == @Net3 () -> Void { }\nfunc c<T: C<@Net4 () -> Void>>(_ t: T) { }\n"
                    "protocol D: P where A == @Net5 () -> Void { }\nprotocol E { associatedtype I: G<@Net6 () -> Void>\n"
                    "associatedtype J where J == @Net7 () -> Void }\nlet f = \\A<@Net8 () -> Void>.self\n"
                    "func g() { do throws(R<@Net9 () -> Void>) { try h() } catch { } }\n"
                    "var i: Int { get throws(R<@Net10 () -> Void>) { 1 } }\nvar j, k: (@Net11 () -> Void)?\n", NULL);
#define SPLIT "#if os(macOS)\n@available(macOS 14, *)\n#endif\n"
    const Warning split[] = { { "@Observable", "or the attributes at it" }, { "@Wrap", "or the attributes at it" } };
    expect_warnings("attributes continued by an #if", split, 2,
                    "@Observable\n" SPLIT "final class M { var x = 1 }\nstruct S {\n@Wrap\n" SPLIT "var y = 1\n}\n", NULL);
#define IN_ARGS "a '#' expression in the arguments"
    const Warning raw[] = { { "@State", IN_ARGS }, { "@AppStorage(#", IN_ARGS }, { "@AppStorage(\"", IN_ARGS },
                            { "@Own", IN_ARGS }, { "\\Foo", "in a key path" } };
    expect_warnings("macros in the text of attribute arguments and key paths", raw, 5,
                    "@propertyWrapper struct Own { var wrappedValue: Int }\nstruct S { @State(initialValue: #magic(3)) var a: Int\n"
                    "@AppStorage(#function) var b = 1\n@AppStorage(\"k\\(#line)\") var c = 1\n@Own(#line) var d: Int }\n"
                    "let k = \\Foo.[#line]\n", NULL);
    const Warning odd[] = { { "\\Q1", "in a key path" }, { "\\Q2", "in a key path" }, { "\\Q3", "in a key path" }, { "@Own(", IN_ARGS },
                            { "\\Q4", "in a key path" }, { "\\Q5", "in a key path" } };
    expect_warnings("... after raw and multi-line strings and comments", odd, 6,
                    "@propertyWrapper struct Own { var wrappedValue: Int }\nlet a = \\Q1[#\"a\\\"#][#line]\n"
                    "let b = \\Q2[\"\"\"\n 5\" wide\n \"\"\"][#line]\nlet c = \\Q3[/* \" */ #line]\nstruct H { @Own(#\"C:\\\"#, #line) var a = 1 }\n"
                    "let d = \\Q4[\"\\(f(\"x\") + #line)\"]\nlet e = \\Q5[#\"\\#(#line)\"#]\n", NULL);
#define ONLY_TEXT "let a = \\Q[\"\"\"\n see \"#hello\" x\n \"\"\"]\nlet b = \\Q[#\"x \" #tag\"#]\nlet c = \\Q[#\"\\(#line)\"#]\n" \
    "@available(*, deprecated, message: \"\"\"\n it\"s #foo\n \"\"\") func d() { }\nlet e = \\Q[\"\\(f(1)) #x\", /* #y */ \"\"]\n"
    expect("... and text that only looks like one", ONLY_TEXT, ONLY_TEXT);
#define NO_POUND "struct S { @AppStorage(\"#theme\") var a = 1; @AppStorage(#\"raw\"#) var b = 1; @Environment(\\.x) var c }\nlet k = \\Foo.[\"#a\"]\n"
    expect("a '#' in a string there is only text", NO_POUND, NO_POUND);
    const Warning no_lowering[] = { { "@Published", UNKNOWN_ATTR }, { "@GestureState", UNKNOWN_ATTR }, { "@SceneStorage", UNKNOWN_ATTR },
                                    { "@AccessibilityFocusState", UNKNOWN_ATTR }, { "@FocusedValue", UNKNOWN_ATTR },
                                    { "@FetchRequest", UNKNOWN_ATTR }, { "@Codable", UNKNOWN_ATTR }, { "@cdecl", UNKNOWN_ATTR } };
    expect_warnings("wrappers that no later stage lowers, and names that are no language attribute", no_lowering, 8,
                    "class M: ObservableObject { @Published var a = 1 }\nstruct V { @GestureState var b = 1\n@SceneStorage(\"k\") var c = 1\n"
                    "@AccessibilityFocusState var d: Bool\n@FocusedValue(\\.x) var e\n@FetchRequest(sortDescriptors: []) var f: R }\n"
                    "@Codable struct C { }\n@cdecl func g() { }\n", NULL);
    expect_warning("@ObservationTracked outside an @Observable class", "@ObservationTracked", UNKNOWN_ATTR,
                   "final class H: Observable { @ObservationTracked var t = 1 }\n", NULL);
    const Warning misplaced[] = { { "@ObservationTracked let", UNKNOWN_ATTR }, { "@ObservationTracked static", UNKNOWN_ATTR } };
    const char *const misplaced_src = OBS("@ObservationTracked let c = 1\n@ObservationTracked static var s = 1\n");
    expect_warnings("... and where it is an error inside one", misplaced, 2, misplaced_src,
                    EXPANDED("@ObservationTracked let c = 1\n@ObservationTracked static var s = 1\n"));
#define OWN_OBSERVABLE "@globalActor actor Observable { static let shared = Observable() }\n"
    expect_warning("the project's own global actor called Observable, on a class", "@Observable", "declares this name itself",
                   OWN_OBSERVABLE "@Observable class C { var x = 1 }\n", NULL);
    expect_warning("... and on a struct", "@Observable", "declares this name itself",
                   OWN_OBSERVABLE "@Observable struct C { var x = 1 }\n", NULL);
    const Warning qualified[] = { { "@SwiftUI.State", UNKNOWN_ATTR } };
    expect_warnings("a qualified wrapper, which later stages do not recognize", qualified, 1,
                    "struct V { @SwiftUI.State var x = 1 }\n", NULL);
#define KNOWN                                                                                                  \
    "@testable import A\n@preconcurrency import B\n@available(macOS 14, *) @MainActor @dynamicMemberLookup\n"     \
    "struct V { @State var a = 1; @Environment(\\.x) var b; @ViewBuilder func c() { }\n@concurrent func d() async { } }\n" \
    "@resultBuilder enum B { static func buildBlock() { } }\n@B func e() { }\n@globalActor actor G { static let shared = G() }\n" \
    "@G final class H { @objc @IBAction func f() { } }\n@c func g() { }\n@inline(never) @_cdecl(\"h\") func h() { }\n"
    expect("language attributes, known wrappers and those of this file are ordinary code", KNOWN, KNOWN);

    const Warning own_preview[] = { { "@freestanding", "declared in the project" }, { "#Preview", FREESTANDING } };
    expect_warnings("the project's own macro called Preview is not stripped", own_preview, 2,
                    "@freestanding(declaration) macro Preview(_ x: Int) = #externalMacro(module: \"M\", type: \"T\")\n#Preview(1)\n", NULL);

    Run r;
    run_begin(&r, "@Model class A { }\n@SwiftData.Model class B { }\n@Mystery class C { }\n@Model struct D { }\n", NULL);
    check(r.res.stats.unsupported_macros == 3 && r.res.stats.unexpanded_uses == 4, "macros and unknown attributes are counted");
    check(r.sf->decl_count == 4 && macro_decl_is_observable(r.sf->decls[0]) && macro_decl_is_observable(r.sf->decls[1]) &&
              !macro_decl_is_observable(r.sf->decls[2]) && !macro_decl_is_observable(r.sf->decls[3]),
          "a persistent model is observable");
    run_end(&r);
}

static void test_expressions(void) {
    printf("\n== literals and #if ==\n");
#define CALLER_DEFAULT "a default argument that depends on the call"
    const Warning defaults[] = { { "#line", CALLER_DEFAULT }, { "#fileID", CALLER_DEFAULT }, { "#function", CALLER_DEFAULT },
                                 { "#column", CALLER_DEFAULT }, { "#filePath", CALLER_DEFAULT } };
    expect_warnings("a literal as a default argument belongs to the caller", defaults, 5,
                    "func f(l: Int = #line, m: Int = (3), s: String = #fileID) { }\nstruct S { init(_ x: String = #function) { }\n"
                    "subscript(i: Int = #column) -> Int { i } }\nenum E { case at(String = #filePath) }\n", NULL);
    expect("inside a larger expression it does not",
           "func f(l: Int = (#line), m: Int = #line + 0) { let n = #line }\n", "func f(l: Int = (1), m: Int = 1 + 0) { let n = 1 }\n");

#define ONE_IF(COND) "#if " COND "\nlet a = 1\n#else\nlet b = 2\n#endif\n"
    expect("OSX is macOS", ONE_IF("os(OSX)"), "let a = 1\n");
    expect("the family of the platforms", ONE_IF("os(anyAppleOS)") ONE_IF("!os(anyAppleOS)"), "let a = 1\nlet b = 2\n");
    expect("the runtime has threads and objects", ONE_IF("_runtime(_multithreaded)") ONE_IF("_runtime(_ObjC)") ONE_IF("_runtime(_Native)"),
           "let a = 1\nlet a = 1\nlet b = 2\n");
    expect("one side can decide a condition", ONE_IF("os(macOS) || hasFeature(X)") "#if hasFeature(X) && os(Linux)\nlet c = 1\n#endif\n",
           "let a = 1\n");
    expect("version numbers do not wrap", ONE_IF("swift(>=99999999999)") ONE_IF("compiler(>=4294967302)"), "let b = 2\nlet b = 2\n");
    /* What the stock compiler answers: mode 5 is the language 5.10, but the same compiler. */
    static const struct { const char *cond; bool mode_5, mode_6; } versions[] = {
        {"swift(>=5.9)", true, true}, {"swift(>=5.10)", true, true}, {"swift(>=5.10.1)", false, true},
        {"swift(>=6)", false, true}, {"swift(>=6.4.4)", false, true}, {"swift(>=6.5)", false, false},
        {"compiler(>=6)", true, true}, {"compiler(>=6.4.4)", true, true}, {"compiler(>=6.4.5)", false, false},
        {"compiler(<6.4.4)", false, false},
    };
    for (size_t i = 0; i < 2 * sizeof(versions) / sizeof(versions[0]); i++) {
        const int mode = i % 2 ? 5 : 6;
        const bool want = mode == 5 ? versions[i / 2].mode_5 : versions[i / 2].mode_6;
        MacroConfig cfg;
        macro_config_init_defaults(&cfg);
        cfg.swift_major = mode;
        char name[80], src[120];
        snprintf(name, sizeof(name), "%s in mode %d", versions[i / 2].cond, mode);
        snprintf(src, sizeof(src), "#if %s\nlet a = 1\n#else\nlet b = 2\n#endif\n", versions[i / 2].cond);
        expect_cfg(name, src, want ? "let a = 1\n" : "let b = 2\n", &cfg);
    }
#define UNKNOWN_IF(COND) expect_warning("unknown condition " COND, "#if", "unrecognized #if condition", ONE_IF(COND), "let b = 2\n")
    UNKNOWN_IF("hasFeature(AsyncAwait)");
    UNKNOWN_IF("hasAttribute(available)");
    UNKNOWN_IF("canImport(Foundation, _version: 99999)");
    UNKNOWN_IF("objectFormat(MachO)");
    UNKNOWN_IF("$AsyncAwait");
    UNKNOWN_IF("compiler(>=6.4.4.1)");
    UNKNOWN_IF("os(macOS) && hasFeature(X)");
    expect("members under #if",
           "func f() -> V {\n  V()\n#if os(macOS)\n    .a(__LINE)\n    .b\n#else\n    .c()\n#endif\n    .d()\n}\n",
           "func f() -> V {\n  V()\n    .a(__LINE)\n    .b\n    .d()\n}\n");
    expect("members under #if that is not taken",
           "func f() -> V {\n  V().a()\n#if os(Linux)\n    .b()\n#endif\n}\n", "func f() -> V {\n  V().a()\n}\n");
    expect("members under nested #if",
           "func f() -> V {\n  V()\n#if os(Linux)\n    .a()\n#else\n    .b()\n#if os(macOS)\n    .c()\n#endif\n    .d()\n#endif\n}\n",
           "func f() -> V {\n  V()\n    .b()\n    .c()\n    .d()\n}\n");
    expect("#if after a case pattern",
           "func f() { switch k {\ncase .a\n#if os(Linux)\n.foo\n#endif\n: g()\ncase E\n#if os(macOS)\n.b\n#endif\n, .c\n"
           "#if os(macOS)\n.d\n#endif\nwhere h: i()\ndefault: break }\nif case .a\n#if os(Linux)\n.foo\n#endif\n= k { g() } }\n",
           "func f() { switch k {\ncase .a: g()\ncase E.b, .c.d where h: i()\ndefault: break }\nif case .a = k { g() } }\n");
    const Warning call_site[] = { { "#line", "a default argument that depends on the call" }, { "#function", "a default argument that depends on the call" } };
    expect_warnings("a default argument that is left bare by #if", call_site, 2,
                    "func f(_ l: Int = #line\n#if os(Linux)\n.magnitude\n#endif\n, _ m: String = #function\n#if os(Linux)\n.a\n"
                    "#else\n#endif\n) { }\n",
                    "func f(_ l: Int = #line, _ m: String = #function) { }\n");
    const Warning in_path[] = { { "@Net1", UNKNOWN_ATTR }, { "<< 2", "adjacent operators" } };
    expect_warnings("arguments in a key path", in_path, 2, "let a = \\B.c[D<@Net1 () -> Void>.self]\nlet e = \\B.[1 << 2 << 3]\n", NULL);
    {
        char many[4096] = "struct R { func m() -> R { self } }\nlet r = run {\n@propertyWrapper struct W { var wrappedValue: Int }\n"
                          "struct H { @W var x = 1 }\n}\n";
        for (int i = 0; i < 60; i++) strcat(many, "#if os(macOS)\n.m()\n#endif\n"); /* takes forever if the work doubles */
        Run r;
        run_begin(&r, many, NULL);
        check(r.parsed && r.res.ok && r.res.diag_count == 1, "a long chain of #if around members"); /* the local @W */
        run_end(&r);
    }
    expect("cases under #if",
           "func f() { switch k {\ncase 1: a()\n#if os(macOS)\ncase 3: g()\ncase 4, 5: h()\n#else\ncase 6: g()\n#endif\n"
           "default: break } }\n",
           "func f() { switch k {\ncase 1: a()\ncase 3: g()\ncase 4, 5: h()\ndefault: break } }\n");
    expect("cases under #if that is not taken",
           "func f() { switch k {\n#if os(Linux)\ncase 3: g()\n#endif\ndefault: break } }\n",
           "func f() { switch k {\ndefault: break } }\n");
    expect("cases under nested #if",
           "func f() { switch k {\n#if os(macOS)\n#if os(Linux)\ncase 3: g()\n#else\ncase 4: g()\n#endif\ncase 5: g()\n#endif\n"
           "default: break } }\n",
           "func f() { switch k {\ncase 4: g()\ncase 5: g()\ndefault: break } }\n");
#define IN_INIT(IF, END) "import Observation\n@Observable class A { var x: Int\ninit(k: Int) { switch k {\n" IF "case 1: x = 5\n" END \
    "default: x = 6 } } }\n"
    {
        Run with, without;
        run_begin(&with, IN_INIT("#if os(macOS)\n", "#else\ncase 2: y = 1\n#endif\n"), NULL);
        run_begin(&without, IN_INIT("", ""), NULL);
        char *got = dump_file(with.sf), *want = dump_file(without.sf);
        check(with.parsed && without.parsed && with.res.ok && with.res.diag_count == 0 && strcmp(got, want) == 0 &&
                  with.res.stats.observable_props_rewritten == 1,
              "an initializer that assigns in a case under #if");
        free(got);
        free(want);
        run_end(&without);
        run_end(&with);
    }
    expect_only_warning("a case after 'default' of a #if", "case 5", "this case follows 'default'", true,
                        "func f() { switch k {\n#if os(macOS)\ndefault: g()\n#endif\ncase 5: g() } }\n");
    expect_only_warning("a switch whose cases are all excluded", "switch k", "no case is left after '#if'", true,
                        "func f() { switch k {\n#if os(Linux)\ndefault: g()\n#endif\n} }\n");
    expect_only_warning("a label without statements", "case 1:", "this case has no statements", true,
                        "func f() { switch k {\ncase 1:\n#if os(macOS)\ncase 5: g()\n#endif\ndefault: g() } }\n");
    expect_warning("a key path with members under #if", "#if", "a '#if' in a key path is not expanded",
                   "func f() {\n  let k = \\A.b\n#if os(macOS)\n    .c\n#endif\n}\n", NULL);
    expect_only_warning("#warning between cases", "#warning", "x", false,
                        "func f() { switch k {\n#warning(\"x\")\ncase 1: g()\ndefault: h() } }\n");
    expect_warning("operators without a common order", "<< b", "adjacent operators are in non-associative precedence group",
                   "func f() { g(a << b << c) }\n", NULL);
    expect_warning("operators declared elsewhere", "<+>",
                   "the precedence of an operator next to another one is not known: it is not declared here, or not clearly",
                   "func f() { g(a <+> b + c) }\n", NULL);
#define CLOSURE_IF "{ () -> Int in\n#if os(macOS)\nreturn 2\n#else\nreturn 3\n#endif\n}()"
#define CLOSURE_2 "{ () -> Int in return 2 }()"
#define PATTERNS(V)                                                                                         \
    "func f() { switch k { case " V ": g()\ndefault: g() }; if case " V " = k { }; while case " V " = k { };" \
    " guard case " V " = k else { return }; for case " V " in s { }; do { try g() } catch " V " { } }\n"         \
    "enum E { case at(Int = " V ") }\n"
    expect("#if inside patterns and defaults of enum cases", PATTERNS(CLOSURE_IF), PATTERNS(CLOSURE_2));

    const Warning freestanding[] = { { "#isolation", "freestanding macros are not expanded" },
                                     { "#Predicate", "freestanding macros are not expanded" } };
    expect_warnings("freestanding macros of the library", freestanding, 2,
                    "func f() { g(#isolation) }\nlet p = #Predicate<M> { $0.n == 1 }\n", NULL);
#define NOT_EXPANDED(ATTR, DECL) expect_warning("the library macro " ATTR, ATTR, "this macro is not expanded", ATTR " " DECL "\n", NULL)
    NOT_EXPANDED("@Animatable", "struct S { var w: Int = 1 }");
    NOT_EXPANDED("@SwiftUI.Animatable", "struct S { var w: Int = 1 }");
    expect_warning("the library macro @TaskLocal", "@TaskLocal", "this macro is not expanded",
                   "enum E { @TaskLocal static var v = 1 }\n", NULL);
    expect_warning("... qualified", "@Swift.TaskLocal", "this macro is not expanded",
                   "enum E { @Swift.TaskLocal static var v = 1 }\n", NULL);
    expect("the project's own wrapper called TaskLocal",
           "@propertyWrapper struct TaskLocal { var wrappedValue: Int }\nstruct S { @TaskLocal var v = 1 }\n",
           "@propertyWrapper struct TaskLocal { var wrappedValue: Int }\nstruct S { @TaskLocal var v = 1 }\n");
    test_left_to_compiler();

    expect("names of functions",
           "struct V { init(x: Int, _ y: Int) { g(#function) }\nsubscript(i: Int) -> String { #function }\n"
           "subscript(at i: Int, _ k: Int) -> String { #function }\nstatic func + (l: V, r: V) -> String { #function }\n"
           "static prefix func - (v: V) -> String { #function }\nfunc `do`(`in` x: Int) { g(#function) }\nlazy var z = #function }\n"
           "func f() { lazy var q = #function }\n",
           "struct V { init(x: Int, _ y: Int) { g(\"init(x:_:)\") }\nsubscript(i: Int) -> String { \"subscript(_:)\" }\n"
           "subscript(at i: Int, _ k: Int) -> String { \"subscript(at:_:)\" }\nstatic func + (l: V, r: V) -> String { \"+(_:_:)\" }\n"
           "static prefix func - (v: V) -> String { \"-(_:)\" }\nfunc `do`(`in` x: Int) { g(\"do(in:)\") }\nlazy var z = \"z\" }\n"
           "func f() { lazy var q = \"q\" }\n");
    expect("an enum case names its default values",
           "enum E { case a(x: String = (#function), Int = 1), b(String = (#function))\n"
           "case `default`(`in`: String = { #function }(), _: Int = 2) }\n",
           "enum E { case a(x: String = (\"a(x:_:)\"), Int = 1), b(String = (\"b(_:)\"))\n"
           "case `default`(`in`: String = { \"default(in:_:)\" }(), _: Int = 2) }\n");
    expect("operators and names that are not ASCII",
           "struct V { static func ≈ (l: V, r: V) -> String { #function }\nstatic func ×= (l: V, r: V) -> String { #function }\n"
           "static prefix func √ (v: V) -> String { #function }\nfunc été(x: Int, de y: Int) -> String { #function }\n"
           "func 名前(_ x: Int, y: Int) -> String { #function }\nfunc 𝑥(x: Int) -> String { #function } }\n",
           "struct V { static func ≈ (l: V, r: V) -> String { \"≈(_:_:)\" }\nstatic func ×= (l: V, r: V) -> String { \"×=(_:_:)\" }\n"
           "static prefix func √ (v: V) -> String { \"√(_:)\" }\nfunc été(x: Int, de y: Int) -> String { \"été(x:de:)\" }\n"
           "func 名前(_ x: Int, y: Int) -> String { \"名前(_:y:)\" }\nfunc 𝑥(x: Int) -> String { \"𝑥(x:)\" } }\n");
    expect("names of extensions",
           "extension A { static let t = #function }\nextension A.B { static let t = #function }\n"
           "extension [Int] { static let t = #function }\n",
           "extension A { static let t = \"A\" }\nextension A.B { static let t = \"B\" }\n"
           "extension [Int] { static let t = \"Array\" }\n");
    expect_warning("#sourceLocation", "#sourceLocation", "is not applied",
                   "#sourceLocation(file: \"gen.swift\", line: 500)\nlet a = #line\n#sourceLocation()\nlet b = 1\n",
                   "#sourceLocation(file: \"gen.swift\", line: 500)\nlet a = 2\n#sourceLocation()\nlet b = 1\n");

    printf("\n== @OptionSet: options ==\n");
#define OPTIONS_LEFT(NAME, MSG, SRC) expect_warning(NAME, "@OptionSet", MSG, SRC, NULL)
    OPTIONS_LEFT("rawValue in an extension of a library protocol", "hand-written",
                 "extension CaseIterable { var rawValue: Int { 3 } }\n"
                 "@OptionSet<Int> struct S { enum Options: Int, CaseIterable { case a } }\n");
    OPTIONS_LEFT("... that every such enum has", "hand-written",
                 "extension RawRepresentable { var rawValue: Int { 3 } }\n@OptionSet<Int> struct S { enum Options: Int { case a } }\n");
    OPTIONS_LEFT("... or that an extension adds", "hand-written",
                 "extension CaseIterable { var rawValue: Int { 3 } }\n@OptionSet<Int> struct S { enum Options: Int { case a } }\n"
                 "extension S.Options: CaseIterable { }\n");
    OPTIONS_LEFT("... or that a protocol from elsewhere may add", "hand-written",
                 "extension CaseIterable { var rawValue: Int { 3 } }\n"
                 "@OptionSet<Int> struct S { enum Options: Int, Elsewhere { case a } }\n");
#define UNRELATED(EXTENSION)                                                                                \
    expect("rawValue in an extension of another type: " EXTENSION,                                          \
           EXTENSION "\n@OptionSet<Int> struct S { enum Options: Int { case a } }\n",                      \
           EXTENSION "\nstruct S: OptionSet {\n" RAW("Int") "enum Options: Int { case a }\n" OPT("S", "a", "0") "}\n")
    UNRELATED("extension Array { var rawValue: Int { 3 } }");
    UNRELATED("extension Array: RawRepresentable where Element == Int { init?(rawValue: String) { nil }\nvar rawValue: String { \"\" } }");
    UNRELATED("extension [Int] { var rawValue: Int { 3 } }");
    UNRELATED("extension Elsewhere { var rawValue: Int { 3 } }");
    UNRELATED("extension Identifiable { var rawValue: Int { 3 } }");
    OPTIONS_LEFT("Character is not certain in an extension of a type that declares it", "integer raw type",
                 "struct Outer { typealias Character = Int }\n"
                 "extension Outer { @OptionSet<Int> struct S { enum Options: Character { case a } } }\n");
    expect("the raw type of the options may be a typealias",
           "typealias Bits = UInt8\n@OptionSet<Int> struct S { enum Options: Bits { case a } }\n",
           "typealias Bits = UInt8\nstruct S: OptionSet {\n" RAW("Int") "enum Options: Bits { case a }\n" OPT("S", "a", "0") "}\n");
    expect("... or qualified",
           "@OptionSet<Int> struct S { enum Options: Swift.Int { case a } }\n",
           "struct S: OptionSet {\n" RAW("Int") "enum Options: Swift.Int { case a }\n" OPT("S", "a", "0") "}\n");
    expect("the raw type may be declared in the struct",
           "@OptionSet<Double> struct S { typealias Double = Int; enum Options: Int { case a } }\n",
           "struct S: OptionSet {\n" RAW("Double") "typealias Double = Int; enum Options: Int { case a }\n" OPT("S", "a", "0") "}\n");
    expect("cases under #if have no constant but count",
           "@OptionSet<Int> struct S { enum Options: Int {\n#if os(macOS)\ncase a\n#endif\ncase b } }\n",
           "struct S: OptionSet {\n" RAW("Int") "enum Options: Int { case a\ncase b }\n" OPT("S", "b", "1") "}\n");
    expect("so they may be written by hand",
           "@OptionSet<Int> struct S { enum Options: Int {\n#if os(macOS)\ncase a\n#endif\ncase b }\nstatic let a: S = [] }\n",
           "struct S: OptionSet {\n" RAW("Int") "enum Options: Int { case a\ncase b }\nstatic let a: S = []\n" OPT("S", "b", "1") "}\n");
    expect_warning("options that are themselves under #if", "@OptionSet", "under #if",
                   "@OptionSet<Int> struct S {\n#if os(macOS)\nenum Options: Int { case a }\n#endif\n}\n",
                   "@OptionSet<Int> struct S { enum Options: Int { case a } }\n");
    expect_warning("the highest implicit bit", "b }", "non-negative",
                   "@OptionSet<Int> struct S { enum Options: Int { case a = 4294967294, b } }\n", NULL);
}

int main(void) {
    test_observable();
    test_observable_names();
    test_observable_init();
    test_observable_init_paths();
    test_is_observable();
    test_observable_init_parts();
    test_limits();
    test_observable_members();
    test_expressions();
    test_entry();
    test_option_set();
    test_preview();
    test_common();
    printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
