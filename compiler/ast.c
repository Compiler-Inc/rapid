#include "ast.h"

const char *ast_decl_kind_name(AstDeclKind k) {
    switch (k) {
        case DECL_ERROR: return "error";
        case DECL_IMPORT: return "import";
        case DECL_STRUCT: return "struct";
        case DECL_CLASS: return "class";
        case DECL_ACTOR: return "actor";
        case DECL_ENUM: return "enum";
        case DECL_PROTOCOL: return "protocol";
        case DECL_EXTENSION: return "extension";
        case DECL_ENUM_CASE: return "enum_case";
        case DECL_FUNC: return "func";
        case DECL_INIT: return "init";
        case DECL_DEINIT: return "deinit";
        case DECL_SUBSCRIPT: return "subscript";
        case DECL_VAR: return "var";
        case DECL_LET: return "let";
        case DECL_TYPEALIAS: return "typealias";
        case DECL_ASSOCIATEDTYPE: return "associatedtype";
        case DECL_PRECEDENCEGROUP: return "precedencegroup";
        case DECL_OPERATOR: return "operator";
        case DECL_MACRO: return "macro";
        case DECL_POUND_EXPR: return "pound_expr";
        case DECL_IF_CONFIG: return "if_config";
        case DECL_STMT: return "stmt";
    }
    return "?";
}

bool ast_func_type_is_variadic(const AstType *t) {
    for (uint32_t i = 0; i < t->as.func.param_count; i++) {
        if (t->as.func.params[i]->is_variadic) return true;
    }
    return false;
}

bool ast_has_specifier(const AstType *t, const char *word) {
    if (t->kind != TYPE_ATTRIBUTED) return false;
    for (uint32_t i = 0; i < t->as.attributed.specifier_count; ++i) {
        if (sv_eq_cstr(t->as.attributed.specifiers[i], word)) return true;
    }
    return false;
}

void ast_add_specifier(Arena *arena, AstType *t, const char *word) {
    const uint32_t n = t->as.attributed.specifier_count;
    StrView *words = ARENA_ALLOC_N(arena, StrView, n + 1);
    if (n) memcpy(words, t->as.attributed.specifiers, n * sizeof *words);
    words[n] = sv_from_cstr(word);
    t->as.attributed.specifiers = words;
    t->as.attributed.specifier_count = n + 1;
    t->as.attributed.specifier = words[0];
}

const char *ast_type_kind_name(AstTypeKind k) {
    switch (k) {
        case TYPE_ERROR: return "error";
        case TYPE_NAMED: return "named";
        case TYPE_OPTIONAL: return "optional";
        case TYPE_IUO: return "iuo";
        case TYPE_ARRAY: return "array";
        case TYPE_DICT: return "dict";
        case TYPE_INLINE_ARRAY: return "inline_array";
        case TYPE_TUPLE: return "tuple";
        case TYPE_FUNC: return "func";
        case TYPE_OPAQUE: return "opaque";
        case TYPE_EXISTENTIAL: return "existential";
        case TYPE_COMPOSITION: return "composition";
        case TYPE_ATTRIBUTED: return "attributed";
        case TYPE_METATYPE: return "metatype";
        case TYPE_SUPPRESSED: return "suppressed";
        case TYPE_PACK_EXPANSION: return "pack_expansion";
        case TYPE_PACK_ELEMENT: return "pack_element";
        case TYPE_SELF: return "Self";
        case TYPE_ANY: return "Any";
    }
    return "?";
}

const char *ast_stmt_kind_name(AstStmtKind k) {
    switch (k) {
        case STMT_ERROR: return "error";
        case STMT_DECL: return "decl";
        case STMT_EXPR: return "expr";
        case STMT_RETURN: return "return";
        case STMT_THROW: return "throw";
        case STMT_BREAK: return "break";
        case STMT_CONTINUE: return "continue";
        case STMT_FALLTHROUGH: return "fallthrough";
        case STMT_DEFER: return "defer";
        case STMT_IF: return "if";
        case STMT_GUARD: return "guard";
        case STMT_SWITCH: return "switch";
        case STMT_FOR_IN: return "for_in";
        case STMT_WHILE: return "while";
        case STMT_REPEAT_WHILE: return "repeat_while";
        case STMT_DO: return "do";
        case STMT_LABELED: return "labeled";
        case STMT_IF_CONFIG: return "if_config";
    }
    return "?";
}

const char *ast_expr_kind_name(AstExprKind k) {
    switch (k) {
        case EXPR_ERROR: return "error";
        case EXPR_INT: return "int";
        case EXPR_FLOAT: return "float";
        case EXPR_STRING: return "string";
        case EXPR_STRING_INTERP: return "string_interp";
        case EXPR_REGEX: return "regex";
        case EXPR_BOOL: return "bool";
        case EXPR_NIL: return "nil";
        case EXPR_IDENT: return "ident";
        case EXPR_IMPLICIT_MEMBER: return "implicit_member";
        case EXPR_SELF: return "self";
        case EXPR_SUPER: return "super";
        case EXPR_WILDCARD: return "wildcard";
        case EXPR_MEMBER: return "member";
        case EXPR_OPTIONAL_CHAIN: return "optional_chain";
        case EXPR_FORCE_UNWRAP: return "force_unwrap";
        case EXPR_CALL: return "call";
        case EXPR_SUBSCRIPT: return "subscript";
        case EXPR_SPECIALIZE: return "specialize";
        case EXPR_PREFIX: return "prefix";
        case EXPR_POSTFIX: return "postfix";
        case EXPR_BINARY: return "binary";
        case EXPR_ASSIGN: return "assign";
        case EXPR_TERNARY: return "ternary";
        case EXPR_CAST: return "cast";
        case EXPR_TRY: return "try";
        case EXPR_AWAIT: return "await";
        case EXPR_UNSAFE: return "unsafe";
        case EXPR_CONSUME: return "consume";
        case EXPR_COPY: return "copy";
        case EXPR_EACH: return "each";
        case EXPR_REPEAT: return "repeat";
        case EXPR_INOUT: return "inout";
        case EXPR_CLOSURE: return "closure";
        case EXPR_TUPLE: return "tuple";
        case EXPR_ARRAY: return "array";
        case EXPR_DICT: return "dict";
        case EXPR_KEYPATH: return "keypath";
        case EXPR_POUND_EXPR: return "pound_expr";
        case EXPR_IF: return "if";
        case EXPR_SWITCH: return "switch";
        case EXPR_DO: return "do";
        case EXPR_IF_CONFIG: return "if_config";
        case EXPR_TYPE: return "type";
    }
    return "?";
}

const char *ast_pattern_kind_name(AstPatternKind k) {
    switch (k) {
        case PAT_ERROR: return "error";
        case PAT_WILDCARD: return "wildcard";
        case PAT_IDENT: return "ident";
        case PAT_VALUE_BINDING: return "value_binding";
        case PAT_TUPLE: return "tuple";
        case PAT_ENUM_CASE: return "enum_case";
        case PAT_OPTIONAL: return "optional";
        case PAT_IS: return "is";
        case PAT_EXPR: return "expr";
    }
    return "?";
}

static void count_type(const AstType *t, uint32_t *n);
static void count_expr(const AstExpr *e, uint32_t *n);
static void count_stmt(const AstStmt *s, uint32_t *n);
static void count_decl(const AstDecl *d, uint32_t *n);
static void count_pat(const AstPattern *p, uint32_t *n);

static void count_type(const AstType *t, uint32_t *n) {
    if (!t) return;
    (*n)++;
    switch (t->kind) {
        case TYPE_NAMED:
            count_type(t->as.named.base, n);
            for (uint32_t i = 0; i < t->as.named.generic_arg_count; i++)
                count_type(t->as.named.generic_args[i], n);
            break;
        case TYPE_OPTIONAL:
        case TYPE_IUO:
        case TYPE_ARRAY:
        case TYPE_OPAQUE:
        case TYPE_EXISTENTIAL:
        case TYPE_SUPPRESSED:
        case TYPE_PACK_EXPANSION:
        case TYPE_PACK_ELEMENT:
            count_type(t->as.unary.inner, n);
            break;
        case TYPE_DICT:
            count_type(t->as.dict.key, n);
            count_type(t->as.dict.value, n);
            break;
        case TYPE_INLINE_ARRAY:
            count_expr(t->as.inline_array.count_expr, n);
            count_type(t->as.inline_array.elem_type, n);
            break;
        case TYPE_TUPLE:
            for (uint32_t i = 0; i < t->as.tuple.elem_count; i++)
                count_type(t->as.tuple.elems[i].type, n);
            break;
        case TYPE_FUNC:
            for (uint32_t i = 0; i < t->as.func.param_count; i++)
                count_type(t->as.func.params[i], n);
            count_type(t->as.func.throws_type, n);
            count_type(t->as.func.ret_type, n);
            break;
        case TYPE_COMPOSITION:
            for (uint32_t i = 0; i < t->as.comp.type_count; i++)
                count_type(t->as.comp.types[i], n);
            break;
        case TYPE_ATTRIBUTED:
            count_type(t->as.attributed.inner, n);
            break;
        case TYPE_METATYPE:
            count_type(t->as.metatype.base, n);
            break;
        default:
            break;
    }
}

static void count_pat(const AstPattern *p, uint32_t *n) {
    if (!p) return;
    (*n)++;
    switch (p->kind) {
        case PAT_VALUE_BINDING:
            count_pat(p->as.binding.inner, n);
            break;
        case PAT_TUPLE:
            for (uint32_t i = 0; i < p->as.tuple.elem_count; i++)
                count_pat(p->as.tuple.elems[i].pat, n);
            break;
        case PAT_ENUM_CASE:
            count_type(p->as.enum_case.type, n);
            count_pat(p->as.enum_case.sub_pat, n);
            break;
        case PAT_OPTIONAL:
            count_pat(p->as.optional.inner, n);
            break;
        case PAT_IS:
            if (p->as.is_pat.sub) count_pat(p->as.is_pat.sub, n);
            count_type(p->as.is_pat.type, n);
            break;
        case PAT_EXPR:
            count_expr(p->as.expr_pat.expr, n);
            break;
        default:
            break;
    }
}

static void count_conds(const AstCondition *conds, uint32_t count, uint32_t *n) {
    for (uint32_t i = 0; i < count; i++) {
        count_pat(conds[i].pattern, n);
        count_type(conds[i].type, n);
        count_expr(conds[i].expr, n);
    }
}

static void count_if_config(const AstIfConfigClause *clauses, uint32_t count, uint32_t *n);

static void count_cases(const AstSwitchCase *cases, uint32_t count, uint32_t *n) {
    for (uint32_t i = 0; i < count; i++) {
        const AstSwitchCase *c = &cases[i];
        for (uint32_t j = 0; j < c->pattern_count; j++) {
            count_pat(c->patterns[j], n);
            count_expr(c->where_clauses[j], n);
        }
        for (uint32_t j = 0; j < c->stmt_count; j++) count_stmt(c->stmts[j], n);
        count_if_config(c->if_config, c->if_config_count, n);
    }
}

static void count_if_config(const AstIfConfigClause *clauses, uint32_t count, uint32_t *n) {
    for (uint32_t i = 0; i < count; i++) {
        count_expr(clauses[i].condition, n);
        for (uint32_t j = 0; j < clauses[i].decl_count; j++)
            count_decl(clauses[i].decls[j], n);
        for (uint32_t j = 0; j < clauses[i].stmt_count; j++)
            count_stmt(clauses[i].stmts[j], n);
        count_cases(clauses[i].cases, clauses[i].case_count, n);
        count_expr(clauses[i].chain, n);
    }
}

static void count_expr(const AstExpr *e, uint32_t *n) {
    while (e) { /* not recursive along the left side: `a + b + c ...` and `a.b.c ...` may be very long */
        (*n)++;
        const AstExpr *left = NULL;
        switch (e->kind) {
            case EXPR_STRING_INTERP:
                for (uint32_t i = 0; i < e->as.interp.part_count; i++)
                    count_expr(e->as.interp.parts[i], n);
                break;
            case EXPR_MEMBER:
                left = e->as.member.base;
                break;
            case EXPR_OPTIONAL_CHAIN:
            case EXPR_FORCE_UNWRAP:
            case EXPR_AWAIT:
            case EXPR_UNSAFE:
            case EXPR_CONSUME:
            case EXPR_COPY:
            case EXPR_EACH:
            case EXPR_REPEAT:
            case EXPR_INOUT:
                left = e->as.unary.inner;
                break;
            case EXPR_CALL:
            case EXPR_SUBSCRIPT:
                left = e->as.call.callee;
                for (uint32_t i = 0; i < e->as.call.arg_count; i++)
                    count_expr(e->as.call.args[i].value, n);
                for (uint32_t i = 0; i < e->as.call.trailer_count; i++)
                    count_expr(e->as.call.trailers[i].closure, n);
                break;
            case EXPR_SPECIALIZE:
                left = e->as.specialize.base;
                for (uint32_t i = 0; i < e->as.specialize.type_arg_count; i++)
                    count_type(e->as.specialize.type_args[i], n);
                break;
            case EXPR_PREFIX:
            case EXPR_POSTFIX:
            case EXPR_BINARY:
            case EXPR_ASSIGN:
                left = e->as.op_expr.lhs;
                count_expr(e->as.op_expr.rhs, n);
                break;
            case EXPR_TERNARY:
                left = e->as.ternary.cond;
                count_expr(e->as.ternary.then_expr, n);
                count_expr(e->as.ternary.else_expr, n);
                break;
            case EXPR_CAST:
                left = e->as.cast.expr;
                count_type(e->as.cast.type, n);
                break;
            case EXPR_TRY:
                left = e->as.try_expr.expr;
                break;
            case EXPR_CLOSURE:
                for (uint32_t i = 0; i < e->as.closure.capture_count; i++)
                    count_expr(e->as.closure.captures[i].init, n);
                for (uint32_t i = 0; i < e->as.closure.param_count; i++)
                    count_type(e->as.closure.params[i].type, n);
                count_type(e->as.closure.throws_type, n);
                count_type(e->as.closure.ret_type, n);
                for (uint32_t i = 0; i < e->as.closure.body_count; i++)
                    count_stmt(e->as.closure.body[i], n);
                break;
            case EXPR_TUPLE:
                for (uint32_t i = 0; i < e->as.tuple.elem_count; i++)
                    count_expr(e->as.tuple.elems[i].value, n);
                break;
            case EXPR_ARRAY:
                for (uint32_t i = 0; i < e->as.array.elem_count; i++)
                    count_expr(e->as.array.elems[i], n);
                break;
            case EXPR_DICT:
                for (uint32_t i = 0; i < e->as.dict.elem_count; i++) {
                    count_expr(e->as.dict.elems[i].key, n);
                    count_expr(e->as.dict.elems[i].value, n);
                }
                break;
            case EXPR_KEYPATH:
                count_type(e->as.keypath.root_type, n);
                for (uint32_t i = 0; i < e->as.keypath.comp_count; i++) {
                    const AstKeyPathComp *c = &e->as.keypath.comps[i];
                    for (uint32_t j = 0; j < c->arg_count; j++) count_expr(c->args[j].value, n);
                    for (uint32_t j = 0; j < c->type_arg_count; j++) count_type(c->type_args[j], n);
                }
                break;
            case EXPR_POUND_EXPR:
                for (uint32_t i = 0; i < e->as.pound.arg_count; i++)
                    count_expr(e->as.pound.args[i].value, n);
                for (uint32_t i = 0; i < e->as.pound.trailer_count; i++)
                    count_expr(e->as.pound.trailers[i].closure, n);
                break;
            case EXPR_IF:
            case EXPR_SWITCH:
            case EXPR_DO:
                count_stmt(e->as.stmt_expr.stmt, n);
                break;
            case EXPR_IF_CONFIG:
                left = e->as.if_config.base;
                count_if_config(e->as.if_config.clauses, e->as.if_config.clause_count, n);
                break;
            case EXPR_TYPE:
                count_type(e->as.type_expr.type, n);
                break;
            default:
                break;
        }
        e = left;
    }
}

static void count_stmt(const AstStmt *s, uint32_t *n) {
    if (!s) return;
    (*n)++;
    switch (s->kind) {
        case STMT_DECL:
            count_decl(s->as.decl, n);
            break;
        case STMT_EXPR:
        case STMT_RETURN:
        case STMT_THROW:
            count_expr(s->as.expr, n);
            break;
        case STMT_DEFER:
            for (uint32_t i = 0; i < s->as.block.body_count; i++)
                count_stmt(s->as.block.body[i], n);
            break;
        case STMT_IF:
        case STMT_GUARD:
            count_conds(s->as.if_stmt.conds, s->as.if_stmt.cond_count, n);
            for (uint32_t i = 0; i < s->as.if_stmt.then_count; i++)
                count_stmt(s->as.if_stmt.then_body[i], n);
            count_stmt(s->as.if_stmt.else_if, n);
            for (uint32_t i = 0; i < s->as.if_stmt.else_count; i++)
                count_stmt(s->as.if_stmt.else_body[i], n);
            break;
        case STMT_SWITCH:
            count_expr(s->as.switch_stmt.subject, n);
            count_cases(s->as.switch_stmt.cases, s->as.switch_stmt.case_count, n);
            break;
        case STMT_FOR_IN:
            count_pat(s->as.for_in.pattern, n);
            count_type(s->as.for_in.type, n);
            count_expr(s->as.for_in.sequence, n);
            count_expr(s->as.for_in.where_expr, n);
            for (uint32_t i = 0; i < s->as.for_in.body_count; i++)
                count_stmt(s->as.for_in.body[i], n);
            break;
        case STMT_WHILE:
            count_conds(s->as.while_stmt.conds, s->as.while_stmt.cond_count, n);
            for (uint32_t i = 0; i < s->as.while_stmt.body_count; i++)
                count_stmt(s->as.while_stmt.body[i], n);
            break;
        case STMT_REPEAT_WHILE:
            for (uint32_t i = 0; i < s->as.repeat_while.body_count; i++)
                count_stmt(s->as.repeat_while.body[i], n);
            count_expr(s->as.repeat_while.cond, n);
            break;
        case STMT_DO:
            count_type(s->as.do_stmt.throws_type, n);
            for (uint32_t i = 0; i < s->as.do_stmt.body_count; i++)
                count_stmt(s->as.do_stmt.body[i], n);
            for (uint32_t i = 0; i < s->as.do_stmt.catch_count; i++) {
                const AstCatchClause *cc = &s->as.do_stmt.catches[i];
                for (uint32_t j = 0; j < cc->pattern_count; j++) {
                    count_pat(cc->patterns[j], n);
                    count_expr(cc->where_clauses[j], n);
                }
                for (uint32_t j = 0; j < cc->body_count; j++)
                    count_stmt(cc->body[j], n);
            }
            break;
        case STMT_LABELED:
            count_stmt(s->as.labeled.stmt, n);
            break;
        case STMT_IF_CONFIG:
            count_if_config(s->as.if_config.clauses, s->as.if_config.clause_count, n);
            break;
        default:
            break;
    }
}

static void count_decl(const AstDecl *d, uint32_t *n) {
    if (!d) return;
    (*n)++;
    switch (d->kind) {
        case DECL_STRUCT:
        case DECL_CLASS:
        case DECL_ACTOR:
        case DECL_ENUM:
        case DECL_PROTOCOL:
        case DECL_EXTENSION:
            count_type(d->as.type_decl.ext_type, n);
            for (uint32_t i = 0; i < d->as.type_decl.inherit_count; i++)
                count_type(d->as.type_decl.inherits[i], n);
            for (uint32_t i = 0; i < d->as.type_decl.generics.param_count; i++)
                count_type(d->as.type_decl.generics.params[i].constraint, n);
            for (uint32_t i = 0; i < d->as.type_decl.where_clause.req_count; i++) {
                count_type(d->as.type_decl.where_clause.reqs[i].lhs, n);
                count_type(d->as.type_decl.where_clause.reqs[i].rhs, n);
            }
            for (uint32_t i = 0; i < d->as.type_decl.member_count; i++)
                count_decl(d->as.type_decl.members[i], n);
            break;
        case DECL_ENUM_CASE:
            for (uint32_t i = 0; i < d->as.enum_case.elem_count; i++) {
                for (uint32_t j = 0; j < d->as.enum_case.elems[i].assoc_count; j++) {
                    count_type(d->as.enum_case.elems[i].assoc_params[j].type, n);
                    count_expr(d->as.enum_case.elems[i].assoc_params[j].default_val, n);
                }
                count_expr(d->as.enum_case.elems[i].raw_value, n);
            }
            break;
        case DECL_FUNC:
        case DECL_INIT:
        case DECL_DEINIT:
        case DECL_SUBSCRIPT:
            for (uint32_t i = 0; i < d->as.func_decl.param_count; i++) {
                count_type(d->as.func_decl.params[i].type, n);
                count_expr(d->as.func_decl.params[i].default_val, n);
            }
            count_type(d->as.func_decl.ret_type, n);
            count_type(d->as.func_decl.throws_type, n);
            for (uint32_t i = 0; i < d->as.func_decl.body_count; i++)
                count_stmt(d->as.func_decl.body[i], n);
            for (uint32_t i = 0; i < d->as.func_decl.accessor_count; i++) {
                for (uint32_t j = 0; j < d->as.func_decl.accessors[i].body_count; j++)
                    count_stmt(d->as.func_decl.accessors[i].body[j], n);
            }
            break;
        case DECL_VAR:
        case DECL_LET:
            for (uint32_t i = 0; i < d->as.var_decl.binding_count; i++) {
                const AstPatternBinding *b = &d->as.var_decl.bindings[i];
                count_pat(b->pattern, n);
                count_type(b->type, n);
                count_expr(b->init, n);
                for (uint32_t j = 0; j < b->accessor_count; j++) {
                    for (uint32_t k = 0; k < b->accessors[j].body_count; k++)
                        count_stmt(b->accessors[j].body[k], n);
                }
            }
            break;
        case DECL_TYPEALIAS:
        case DECL_ASSOCIATEDTYPE:
            count_type(d->as.alias_decl.aliased_type, n);
            break;
        case DECL_MACRO:
            count_type(d->as.macro_decl.ret_type, n);
            count_expr(d->as.macro_decl.init, n);
            break;
        case DECL_POUND_EXPR:
            count_expr(d->as.pound_decl.expr, n);
            break;
        case DECL_IF_CONFIG:
            count_if_config(d->as.if_config.clauses, d->as.if_config.clause_count, n);
            break;
        case DECL_STMT:
            count_stmt(d->as.stmt_decl.stmt, n);
            break;
        default:
            break;
    }
}

uint32_t ast_count_nodes(const SourceFile *sf) {
    if (!sf) return 0;
    uint32_t n = 1;
    for (uint32_t i = 0; i < sf->decl_count; i++) {
        count_decl(sf->decls[i], &n);
    }
    return n;
}
