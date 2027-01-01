/* Tests the SDK image: trees, writer, reader, damaged files.
 *   test_sdk_image                 small inputs, all inside this file
 *   test_sdk_image --work <dir>    every *.swiftinterface in <dir>: all trees there and back, and times
 *   test_sdk_image --check <image>   what a program needs first, every tree, and times
 *   test_sdk_image --damage <image>  the image with bytes changed in every section
 * Links with sdk/sdk_image.c, sdk/sdk_image_ast.c, sdk/sdk_image_write.c, sdk/build_exports.c, sdk/sdk_build.c and
 * compiler/{arena,lexer,ast,parser}.c. */
#include "../compiler/parser.h"
#include "../sdk/build_exports.h"
#include "../sdk/sdk_image_ast.h"
#include "../sdk/sdk_image_format.h"

#include <dirent.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static unsigned checks, failures;

static bool check_at(int line, bool ok, const char *what) {
    checks++;
    if (!ok) { failures++; fprintf(stderr, "line %d: %s\n", line, what); }
    return ok;
}
#define CHECK(c) check_at(__LINE__, (c), #c)

static double now_us(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1e6 + (double)t.tv_nsec / 1e3;
}

/* ---- Comparing trees: every field ---- */

typedef struct Same {
    SdkBuild *build;           /* with `img`: type names must lead to the same declaration */
    const SdkImage *img;
    const SdkMap *mark;        /* names to declarations: record what each type name means */
    bool stripped;             /* the right side has no bodies of declarations */
    uint32_t stmt_depth;
    const AstExpr *bases[64][2];
    uint32_t base_count;
    uint32_t decls[DECL_STMT + 1], types[TYPE_ANY + 1], pats[PAT_EXPR + 1];
    uint32_t stmts[STMT_IF_CONFIG + 1], exprs[EXPR_TYPE + 1], nodes;
} Same;

#define NEED(c) do { if (!(c)) return differs(__LINE__, #c); } while (0)
static int differs_line;
static bool differs(int line, const char *what) {
    if (!differs_line) { differs_line = line; fprintf(stderr, "trees differ at line %d: %s\n", line, what); }
    return false;
}

static bool same_type(Same *s, const AstType *a, const AstType *b);
static bool same_expr(Same *s, const AstExpr *a, const AstExpr *b);
static bool same_pat(Same *s, const AstPattern *a, const AstPattern *b);
static bool same_stmt(Same *s, const AstStmt *a, const AstStmt *b);
static bool same_decl(Same *s, const AstDecl *a, const AstDecl *b);

static bool same_text(StrView a, StrView b) { return sv_eq(a, b) && (a.ptr == NULL) == (b.ptr == NULL); }

static bool same_ident(const AstIdent *a, const AstIdent *b) {
    return same_text(a->name, b->name) && a->backticked == b->backticked && a->is_module == b->is_module &&
           sv_eq(a->module, b->module);
}

#define EACH(items_a, count_a, items_b, count_b, test) do { \
        NEED(((items_a) == NULL) == ((items_b) == NULL)); \
        NEED((count_a) == (count_b)); \
        for (uint32_t i = 0; i < (count_a); i++) NEED(test(s, (items_a)[i], (items_b)[i])); \
    } while (0)
#define EACH_P(items_a, count_a, items_b, count_b, test) do { \
        NEED(((items_a) == NULL) == ((items_b) == NULL)); \
        NEED((count_a) == (count_b)); \
        for (uint32_t i = 0; i < (count_a); i++) NEED(test(s, &(items_a)[i], &(items_b)[i])); \
    } while (0)

static bool same_attr(Same *s, const AstAttr *a, const AstAttr *b) {
    (void)s;
    NEED(same_text(a->name, b->name));
    NEED(same_text(a->raw_args, b->raw_args));
    NEED(a->has_args == b->has_args);
    return true;
}

static bool same_attrs(Same *s, const AstAttrList *a, const AstAttrList *b) {
    EACH_P(a->items, a->count, b->items, b->count, same_attr);
    return true;
}

static bool same_generic(Same *s, const AstGenericParam *a, const AstGenericParam *b) {
    NEED(same_ident(&a->name, &b->name));
    NEED(same_type(s, a->constraint, b->constraint));
    NEED(a->is_pack == b->is_pack);
    NEED(a->is_suppressed == b->is_suppressed);
    NEED(a->is_value == b->is_value);
    NEED(same_attrs(s, &a->attrs, &b->attrs));
    return true;
}

static bool same_req(Same *s, const AstGenericReq *a, const AstGenericReq *b) {
    NEED(a->kind == b->kind);
    NEED(same_type(s, a->lhs, b->lhs));
    NEED(same_type(s, a->rhs, b->rhs));
    return true;
}

static bool same_clauses_of(Same *s, const AstGenericClause *g, const AstGenericClause *h,
                            const AstWhereClause *w, const AstWhereClause *x) {
    EACH_P(g->params, g->param_count, h->params, h->param_count, same_generic);
    EACH_P(g->where.reqs, g->where.req_count, h->where.reqs, h->where.req_count, same_req);
    EACH_P(w->reqs, w->req_count, x->reqs, x->req_count, same_req);
    return true;
}

static bool same_param(Same *s, const AstParam *a, const AstParam *b) {
    NEED(same_attrs(s, &a->attrs, &b->attrs));
    NEED(same_text(a->label, b->label));
    NEED(same_ident(&a->name, &b->name));
    NEED(same_type(s, a->type, b->type));
    NEED(same_expr(s, a->default_val, b->default_val));
    NEED(a->is_variadic == b->is_variadic);
    return true;
}

static bool same_arg(Same *s, const AstCallArg *a, const AstCallArg *b) {
    NEED(same_text(a->label, b->label));
    return same_expr(s, a->value, b->value);
}

static bool same_trailer(Same *s, const AstTrailingClosure *a, const AstTrailingClosure *b) {
    NEED(same_text(a->label, b->label));
    return same_expr(s, a->closure, b->closure);
}

static bool same_body(Same *s, AstStmt **a, uint32_t na, bool ha, AstStmt **b, uint32_t nb, bool hb) {
    if (s->stripped && s->stmt_depth == 0) {
        NEED(!hb && nb == 0 && !b);
        return true;
    }
    NEED(ha == hb);
    EACH(a, na, b, nb, same_stmt);
    return true;
}

static bool same_accessor(Same *s, const AstAccessor *a, const AstAccessor *b) {
    NEED(same_text(a->kind, b->kind));
    NEED(same_ident(&a->param_name, &b->param_name));
    NEED(same_attrs(s, &a->attrs, &b->attrs));
    NEED(a->mods == b->mods);
    NEED(a->is_async == b->is_async);
    NEED(a->is_throws == b->is_throws);
    NEED(same_type(s, a->throws_type, b->throws_type));
    return same_body(s, a->body, a->body_count, a->has_body, b->body, b->body_count, b->has_body);
}

static bool same_binding(Same *s, const AstPatternBinding *a, const AstPatternBinding *b) {
    NEED(same_pat(s, a->pattern, b->pattern));
    NEED(same_type(s, a->type, b->type));
    NEED(same_expr(s, a->init, b->init));
    NEED(a->has_accessor_block == b->has_accessor_block);
    EACH_P(a->accessors, a->accessor_count, b->accessors, b->accessor_count, same_accessor);
    return true;
}

static bool same_elem(Same *s, const AstEnumCaseElem *a, const AstEnumCaseElem *b) {
    NEED(same_ident(&a->name, &b->name));
    NEED(a->has_assoc_params == b->has_assoc_params);
    EACH_P(a->assoc_params, a->assoc_count, b->assoc_params, b->assoc_count, same_param);
    return same_expr(s, a->raw_value, b->raw_value);
}

static bool same_patterns(Same *s, AstPattern **a, AstExpr **wa, uint32_t na, AstPattern **b, AstExpr **wb,
                          uint32_t nb) {
    EACH(a, na, b, nb, same_pat);
    NEED((wa == NULL) == (wb == NULL));
    for (uint32_t i = 0; wa && i < na; i++) NEED(same_expr(s, wa[i], wb[i]));
    return true;
}

static bool same_case(Same *s, const AstSwitchCase *a, const AstSwitchCase *b);

static bool same_clause(Same *s, const AstIfConfigClause *a, const AstIfConfigClause *b) {
    NEED(same_text(a->directive, b->directive));
    NEED(same_expr(s, a->condition, b->condition));
    EACH(a->decls, a->decl_count, b->decls, b->decl_count, same_decl);
    EACH(a->stmts, a->stmt_count, b->stmts, b->stmt_count, same_stmt);
    EACH_P(a->cases, a->case_count, b->cases, b->case_count, same_case);
    NEED(same_expr(s, a->chain_base, b->chain_base));
    NEED(s->base_count < 64);
    s->bases[s->base_count][0] = a->chain_base;
    s->bases[s->base_count++][1] = b->chain_base;
    NEED(same_expr(s, a->chain, b->chain));
    s->base_count--;
    return true;
}

static bool same_case(Same *s, const AstSwitchCase *a, const AstSwitchCase *b) {
    NEED(a->is_default == b->is_default);
    NEED(a->is_unknown == b->is_unknown);
    NEED(same_patterns(s, a->patterns, a->where_clauses, a->pattern_count, b->patterns, b->where_clauses,
                       b->pattern_count));
    EACH(a->stmts, a->stmt_count, b->stmts, b->stmt_count, same_stmt);
    EACH_P(a->if_config, a->if_config_count, b->if_config, b->if_config_count, same_clause);
    return same_expr(s, a->directive, b->directive);
}

static bool same_cond(Same *s, const AstCondition *a, const AstCondition *b) {
    NEED(a->kind == b->kind);
    NEED(a->is_var == b->is_var);
    NEED(same_pat(s, a->pattern, b->pattern));
    NEED(same_type(s, a->type, b->type));
    NEED(same_expr(s, a->expr, b->expr));
    NEED(same_text(a->avail_text, b->avail_text));
    return true;
}

static bool same_catch(Same *s, const AstCatchClause *a, const AstCatchClause *b) {
    NEED(same_patterns(s, a->patterns, a->where_clauses, a->pattern_count, b->patterns, b->where_clauses,
                       b->pattern_count));
    EACH(a->body, a->body_count, b->body, b->body_count, same_stmt);
    return true;
}

static bool same_capture(Same *s, const AstCaptureItem *a, const AstCaptureItem *b) {
    NEED(a->mods == b->mods);
    NEED(same_ident(&a->name, &b->name));
    return same_expr(s, a->init, b->init);
}

static bool same_tuple_elem(Same *s, const AstTupleTypeElem *a, const AstTupleTypeElem *b) {
    NEED(same_text(a->label, b->label));
    return same_type(s, a->type, b->type);
}

static bool same_type_name(Same *s, const AstType *a, const AstType *b) {
    if (s->mark && a->kind == TYPE_NAMED) {
        uint32_t id;
        if (sdk_map_get(s->mark, a->as.named.name.name, &id)) sdk_build_set_type(s->build, a, id);
    }
    if (s->img) NEED(sdk_type_decl(s->img, b) == (a == b ? sdk_type_decl(s->img, a) : sdk_build_type(s->build, a)));
    return true;
}

static bool same_type(Same *s, const AstType *a, const AstType *b) {
    NEED((a == NULL) == (b == NULL));
    if (!a) return true;
    NEED(a->kind == b->kind);
    NEED(a->is_variadic == b->is_variadic);
    s->types[a->kind]++;
    s->nodes++;
    NEED(same_type_name(s, a, b));
    switch (a->kind) {
        case TYPE_ERROR: case TYPE_SELF: case TYPE_ANY: return true;
        case TYPE_NAMED:
            NEED(same_type(s, a->as.named.base, b->as.named.base));
            NEED(same_ident(&a->as.named.name, &b->as.named.name));
            EACH(a->as.named.generic_args, a->as.named.generic_arg_count,
                 b->as.named.generic_args, b->as.named.generic_arg_count, same_type);
            return true;
        case TYPE_OPTIONAL: case TYPE_IUO: case TYPE_ARRAY: case TYPE_OPAQUE: case TYPE_EXISTENTIAL:
        case TYPE_SUPPRESSED: case TYPE_PACK_EXPANSION: case TYPE_PACK_ELEMENT:
            return same_type(s, a->as.unary.inner, b->as.unary.inner);
        case TYPE_DICT:
            NEED(same_type(s, a->as.dict.key, b->as.dict.key));
            return same_type(s, a->as.dict.value, b->as.dict.value);
        case TYPE_INLINE_ARRAY:
            NEED(same_expr(s, a->as.inline_array.count_expr, b->as.inline_array.count_expr));
            return same_type(s, a->as.inline_array.elem_type, b->as.inline_array.elem_type);
        case TYPE_TUPLE:
            EACH_P(a->as.tuple.elems, a->as.tuple.elem_count, b->as.tuple.elems, b->as.tuple.elem_count,
                   same_tuple_elem);
            return true;
        case TYPE_FUNC:
            EACH(a->as.func.params, a->as.func.param_count, b->as.func.params, b->as.func.param_count, same_type);
            NEED((a->as.func.labels == NULL) == (b->as.func.labels == NULL));
            for (uint32_t i = 0; a->as.func.labels && i < a->as.func.param_count; i++)
                NEED(same_text(a->as.func.labels[i], b->as.func.labels[i]));
            NEED(a->as.func.is_async == b->as.func.is_async);
            NEED(a->as.func.is_throws == b->as.func.is_throws);
            NEED(same_type(s, a->as.func.throws_type, b->as.func.throws_type));
            return same_type(s, a->as.func.ret_type, b->as.func.ret_type);
        case TYPE_COMPOSITION:
            EACH(a->as.comp.types, a->as.comp.type_count, b->as.comp.types, b->as.comp.type_count, same_type);
            return true;
        case TYPE_ATTRIBUTED:
            NEED(same_attrs(s, &a->as.attributed.attrs, &b->as.attributed.attrs));
            NEED(sv_eq(a->as.attributed.specifier, b->as.attributed.specifier));
            NEED(a->as.attributed.specifier_count == b->as.attributed.specifier_count);
            for (uint32_t i = 0; i < a->as.attributed.specifier_count; i++)
                NEED(same_text(a->as.attributed.specifiers[i], b->as.attributed.specifiers[i]));
            return same_type(s, a->as.attributed.inner, b->as.attributed.inner);
        case TYPE_METATYPE:
            NEED(a->as.metatype.is_protocol == b->as.metatype.is_protocol);
            return same_type(s, a->as.metatype.base, b->as.metatype.base);
    }
    return differs(__LINE__, "kind of type");
}

static bool same_pat_elem(Same *s, const AstTuplePatElem *a, const AstTuplePatElem *b) {
    NEED(same_text(a->label, b->label));
    return same_pat(s, a->pat, b->pat);
}

static bool same_pat(Same *s, const AstPattern *a, const AstPattern *b) {
    NEED((a == NULL) == (b == NULL));
    if (!a) return true;
    NEED(a->kind == b->kind);
    s->pats[a->kind]++;
    s->nodes++;
    switch (a->kind) {
        case PAT_ERROR: case PAT_WILDCARD: return true;
        case PAT_IDENT: NEED(same_ident(&a->as.ident, &b->as.ident)); return true;
        case PAT_VALUE_BINDING:
            NEED(a->as.binding.is_var == b->as.binding.is_var);
            NEED(a->as.binding.is_inout == b->as.binding.is_inout);
            return same_pat(s, a->as.binding.inner, b->as.binding.inner);
        case PAT_TUPLE:
            EACH_P(a->as.tuple.elems, a->as.tuple.elem_count, b->as.tuple.elems, b->as.tuple.elem_count,
                   same_pat_elem);
            return true;
        case PAT_ENUM_CASE:
            NEED(same_type(s, a->as.enum_case.type, b->as.enum_case.type));
            NEED(same_ident(&a->as.enum_case.case_name, &b->as.enum_case.case_name));
            return same_pat(s, a->as.enum_case.sub_pat, b->as.enum_case.sub_pat);
        case PAT_OPTIONAL: return same_pat(s, a->as.optional.inner, b->as.optional.inner);
        case PAT_IS:
            NEED(same_pat(s, a->as.is_pat.sub, b->as.is_pat.sub));
            return same_type(s, a->as.is_pat.type, b->as.is_pat.type);
        case PAT_EXPR: return same_expr(s, a->as.expr_pat.expr, b->as.expr_pat.expr);
    }
    return differs(__LINE__, "kind of pattern");
}

/* ---- Statements ---- */

static bool same_if(Same *s, const AstStmt *a, const AstStmt *b) {
    for (;; s->stmts[STMT_IF]++, s->nodes++) {
        EACH_P(a->as.if_stmt.conds, a->as.if_stmt.cond_count, b->as.if_stmt.conds, b->as.if_stmt.cond_count, same_cond);
        EACH(a->as.if_stmt.then_body, a->as.if_stmt.then_count, b->as.if_stmt.then_body, b->as.if_stmt.then_count,
             same_stmt);
        EACH(a->as.if_stmt.else_body, a->as.if_stmt.else_count, b->as.if_stmt.else_body, b->as.if_stmt.else_count,
             same_stmt);
        a = a->as.if_stmt.else_if;
        b = b->as.if_stmt.else_if;
        if (!a || !b || a->kind != STMT_IF || b->kind != STMT_IF) return same_stmt(s, a, b);
    }
}

static bool same_for(Same *s, const AstStmt *a, const AstStmt *b) {
    NEED(a->as.for_in.is_case == b->as.for_in.is_case);
    NEED(a->as.for_in.is_try == b->as.for_in.is_try);
    NEED(a->as.for_in.is_await == b->as.for_in.is_await);
    NEED(a->as.for_in.is_unsafe == b->as.for_in.is_unsafe);
    NEED(same_pat(s, a->as.for_in.pattern, b->as.for_in.pattern));
    NEED(same_expr(s, a->as.for_in.sequence, b->as.for_in.sequence));
    NEED(same_expr(s, a->as.for_in.where_expr, b->as.for_in.where_expr));
    NEED(same_type(s, a->as.for_in.type, b->as.for_in.type));
    EACH(a->as.for_in.body, a->as.for_in.body_count, b->as.for_in.body, b->as.for_in.body_count, same_stmt);
    return true;
}

static bool same_stmt_fields(Same *s, const AstStmt *a, const AstStmt *b) {
    switch (a->kind) {
        case STMT_ERROR: case STMT_FALLTHROUGH: return true;
        case STMT_DECL: return same_decl(s, a->as.decl, b->as.decl);
        case STMT_EXPR: case STMT_RETURN: case STMT_THROW: return same_expr(s, a->as.expr, b->as.expr);
        case STMT_BREAK: case STMT_CONTINUE: NEED(same_ident(&a->as.label, &b->as.label)); return true;
        case STMT_DEFER:
            EACH(a->as.block.body, a->as.block.body_count, b->as.block.body, b->as.block.body_count, same_stmt);
            return true;
        case STMT_IF: case STMT_GUARD: return same_if(s, a, b);
        case STMT_SWITCH:
            NEED(same_expr(s, a->as.switch_stmt.subject, b->as.switch_stmt.subject));
            EACH_P(a->as.switch_stmt.cases, a->as.switch_stmt.case_count,
                   b->as.switch_stmt.cases, b->as.switch_stmt.case_count, same_case);
            return true;
        case STMT_FOR_IN: return same_for(s, a, b);
        case STMT_WHILE:
            EACH_P(a->as.while_stmt.conds, a->as.while_stmt.cond_count,
                   b->as.while_stmt.conds, b->as.while_stmt.cond_count, same_cond);
            EACH(a->as.while_stmt.body, a->as.while_stmt.body_count,
                 b->as.while_stmt.body, b->as.while_stmt.body_count, same_stmt);
            return true;
        case STMT_REPEAT_WHILE:
            EACH(a->as.repeat_while.body, a->as.repeat_while.body_count,
                 b->as.repeat_while.body, b->as.repeat_while.body_count, same_stmt);
            return same_expr(s, a->as.repeat_while.cond, b->as.repeat_while.cond);
        case STMT_DO:
            NEED(same_type(s, a->as.do_stmt.throws_type, b->as.do_stmt.throws_type));
            EACH(a->as.do_stmt.body, a->as.do_stmt.body_count, b->as.do_stmt.body, b->as.do_stmt.body_count, same_stmt);
            EACH_P(a->as.do_stmt.catches, a->as.do_stmt.catch_count,
                   b->as.do_stmt.catches, b->as.do_stmt.catch_count, same_catch);
            return true;
        case STMT_LABELED:
            NEED(same_ident(&a->as.labeled.label, &b->as.labeled.label));
            return same_stmt(s, a->as.labeled.stmt, b->as.labeled.stmt);
        case STMT_IF_CONFIG:
            EACH_P(a->as.if_config.clauses, a->as.if_config.clause_count,
                   b->as.if_config.clauses, b->as.if_config.clause_count, same_clause);
            return true;
    }
    return differs(__LINE__, "kind of statement");
}

static bool same_stmt(Same *s, const AstStmt *a, const AstStmt *b) {
    NEED((a == NULL) == (b == NULL));
    if (!a) return true;
    NEED(a->kind == b->kind);
    s->stmts[a->kind]++;
    s->nodes++;
    s->stmt_depth++;
    bool same = same_stmt_fields(s, a, b);
    s->stmt_depth--;
    return same;
}

/* ---- Expressions ---- */

static bool same_closure_param(Same *s, const AstClosureParam *a, const AstClosureParam *b) {
    NEED(same_attrs(s, &a->attrs, &b->attrs));
    NEED(same_ident(&a->first_name, &b->first_name));
    NEED(same_ident(&a->second_name, &b->second_name));
    NEED(a->is_variadic == b->is_variadic);
    return same_type(s, a->type, b->type);
}

static bool same_closure(Same *s, const AstExpr *a, const AstExpr *b) {
    EACH_P(a->as.closure.captures, a->as.closure.capture_count,
           b->as.closure.captures, b->as.closure.capture_count, same_capture);
    EACH_P(a->as.closure.params, a->as.closure.param_count,
           b->as.closure.params, b->as.closure.param_count, same_closure_param);
    NEED(a->as.closure.is_async == b->as.closure.is_async);
    NEED(a->as.closure.is_throws == b->as.closure.is_throws);
    NEED(same_type(s, a->as.closure.throws_type, b->as.closure.throws_type));
    NEED(same_type(s, a->as.closure.ret_type, b->as.closure.ret_type));
    EACH(a->as.closure.body, a->as.closure.body_count, b->as.closure.body, b->as.closure.body_count, same_stmt);
    return same_attrs(s, &a->as.closure.attrs, &b->as.closure.attrs);
}

static bool same_dict_elem(Same *s, const AstDictElem *a, const AstDictElem *b) {
    NEED(same_expr(s, a->key, b->key));
    return same_expr(s, a->value, b->value);
}

static bool same_comp(Same *s, const AstKeyPathComp *a, const AstKeyPathComp *b) {
    NEED(a->kind == b->kind);
    NEED(same_ident(&a->name, &b->name));
    EACH_P(a->args, a->arg_count, b->args, b->arg_count, same_arg);
    EACH(a->type_args, a->type_arg_count, b->type_args, b->type_arg_count, same_type);
    return true;
}

/* All but what stands on the left, which is handed back: such chains can be very long. */
static bool same_expr_fields(Same *s, const AstExpr *a, const AstExpr *b, const AstExpr **la, const AstExpr **lb) {
#define LEFT(field) (*la = a->as.field, *lb = b->as.field)
    switch (a->kind) {
        case EXPR_ERROR: case EXPR_NIL: case EXPR_SELF: case EXPR_SUPER: case EXPR_WILDCARD: return true;
        case EXPR_INT: case EXPR_FLOAT: case EXPR_STRING: case EXPR_REGEX:
            NEED(same_text(a->as.lit, b->as.lit));
            return true;
        case EXPR_STRING_INTERP:
            EACH(a->as.interp.parts, a->as.interp.part_count, b->as.interp.parts, b->as.interp.part_count, same_expr);
            return true;
        case EXPR_BOOL: NEED(a->as.bool_val == b->as.bool_val); return true;
        case EXPR_IDENT: case EXPR_IMPLICIT_MEMBER: NEED(same_ident(&a->as.ident, &b->as.ident)); return true;
        case EXPR_MEMBER:
            LEFT(member.base);
            NEED(same_ident(&a->as.member.member, &b->as.member.member));
            return true;
        case EXPR_OPTIONAL_CHAIN: case EXPR_FORCE_UNWRAP: case EXPR_AWAIT: case EXPR_UNSAFE: case EXPR_CONSUME:
        case EXPR_COPY: case EXPR_EACH: case EXPR_REPEAT: case EXPR_INOUT:
            LEFT(unary.inner);
            return true;
        case EXPR_CALL: case EXPR_SUBSCRIPT:
            LEFT(call.callee);
            EACH_P(a->as.call.args, a->as.call.arg_count, b->as.call.args, b->as.call.arg_count, same_arg);
            EACH_P(a->as.call.trailers, a->as.call.trailer_count, b->as.call.trailers, b->as.call.trailer_count,
                   same_trailer);
            return true;
        case EXPR_SPECIALIZE:
            LEFT(specialize.base);
            EACH(a->as.specialize.type_args, a->as.specialize.type_arg_count,
                 b->as.specialize.type_args, b->as.specialize.type_arg_count, same_type);
            return true;
        case EXPR_PREFIX: case EXPR_POSTFIX: case EXPR_BINARY: case EXPR_ASSIGN:
            LEFT(op_expr.lhs);
            NEED(same_text(a->as.op_expr.op, b->as.op_expr.op));
            return same_expr(s, a->as.op_expr.rhs, b->as.op_expr.rhs);
        case EXPR_TERNARY:
            LEFT(ternary.cond);
            NEED(same_expr(s, a->as.ternary.then_expr, b->as.ternary.then_expr));
            return same_expr(s, a->as.ternary.else_expr, b->as.ternary.else_expr);
        case EXPR_CAST:
            LEFT(cast.expr);
            NEED(same_text(a->as.cast.op, b->as.cast.op));
            return same_type(s, a->as.cast.type, b->as.cast.type);
        case EXPR_TRY:
            LEFT(try_expr.expr);
            NEED(same_text(a->as.try_expr.qualifier, b->as.try_expr.qualifier));
            return true;
        case EXPR_CLOSURE: return same_closure(s, a, b);
        case EXPR_TUPLE:
            EACH_P(a->as.tuple.elems, a->as.tuple.elem_count, b->as.tuple.elems, b->as.tuple.elem_count, same_arg);
            return true;
        case EXPR_ARRAY:
            EACH(a->as.array.elems, a->as.array.elem_count, b->as.array.elems, b->as.array.elem_count, same_expr);
            return true;
        case EXPR_DICT:
            EACH_P(a->as.dict.elems, a->as.dict.elem_count, b->as.dict.elems, b->as.dict.elem_count, same_dict_elem);
            return true;
        case EXPR_KEYPATH:
            NEED(same_type(s, a->as.keypath.root_type, b->as.keypath.root_type));
            NEED(same_text(a->as.keypath.path_raw, b->as.keypath.path_raw));
            EACH_P(a->as.keypath.comps, a->as.keypath.comp_count, b->as.keypath.comps, b->as.keypath.comp_count,
                   same_comp);
            return true;
        case EXPR_POUND_EXPR:
            NEED(same_text(a->as.pound.name, b->as.pound.name));
            EACH_P(a->as.pound.args, a->as.pound.arg_count, b->as.pound.args, b->as.pound.arg_count, same_arg);
            EACH_P(a->as.pound.trailers, a->as.pound.trailer_count, b->as.pound.trailers, b->as.pound.trailer_count,
                   same_trailer);
            return true;
        case EXPR_IF: case EXPR_SWITCH: case EXPR_DO: return same_stmt(s, a->as.stmt_expr.stmt, b->as.stmt_expr.stmt);
        case EXPR_IF_CONFIG:
            LEFT(if_config.base);
            EACH_P(a->as.if_config.clauses, a->as.if_config.clause_count,
                   b->as.if_config.clauses, b->as.if_config.clause_count, same_clause);
            return true;
        case EXPR_TYPE: return same_type(s, a->as.type_expr.type, b->as.type_expr.type);
    }
#undef LEFT
    return differs(__LINE__, "kind of expression");
}

/* 1: the same base on both sides, 0: no base, -1: a base on one side only. */
static int same_base(const Same *s, const AstExpr *a, const AstExpr *b) {
    for (uint32_t i = s->base_count; i-- > 0;)
        if (a == s->bases[i][0] || b == s->bases[i][1])
            return a == s->bases[i][0] && b == s->bases[i][1] ? 1 : -1;
    return 0;
}

static bool same_expr(Same *s, const AstExpr *a, const AstExpr *b) {
    while (a && b) {
        int base = same_base(s, a, b);
        NEED(base >= 0);
        if (base) return true;
        NEED(a->kind == b->kind);
        s->exprs[a->kind]++;
        s->nodes++;
        NEED((a->fold_error == NULL) == (b->fold_error == NULL));
        if (a->fold_error) NEED(strcmp(a->fold_error, b->fold_error) == 0);
        const AstExpr *la = NULL, *lb = NULL;
        if (!same_expr_fields(s, a, b, &la, &lb)) return false;
        a = la;
        b = lb;
    }
    NEED(a == NULL && b == NULL);
    return true;
}

/* ---- Declarations ---- */

static bool same_type_decl(Same *s, const AstDecl *a, const AstDecl *b, bool members) {
    NEED(same_ident(&a->as.type_decl.name, &b->as.type_decl.name));
    NEED(same_clauses_of(s, &a->as.type_decl.generics, &b->as.type_decl.generics,
                         &a->as.type_decl.where_clause, &b->as.type_decl.where_clause));
    EACH(a->as.type_decl.inherits, a->as.type_decl.inherit_count,
         b->as.type_decl.inherits, b->as.type_decl.inherit_count, same_type);
    NEED(same_type(s, a->as.type_decl.ext_type, b->as.type_decl.ext_type));
    if (!members) { NEED(b->as.type_decl.member_count == 0); return true; }
    EACH(a->as.type_decl.members, a->as.type_decl.member_count,
         b->as.type_decl.members, b->as.type_decl.member_count, same_decl);
    return true;
}

static bool same_func(Same *s, const AstDecl *a, const AstDecl *b) {
    NEED(same_ident(&a->as.func_decl.name, &b->as.func_decl.name));
    NEED(same_text(a->as.func_decl.failable, b->as.func_decl.failable));
    NEED(same_clauses_of(s, &a->as.func_decl.generics, &b->as.func_decl.generics,
                         &a->as.func_decl.where_clause, &b->as.func_decl.where_clause));
    EACH_P(a->as.func_decl.params, a->as.func_decl.param_count,
           b->as.func_decl.params, b->as.func_decl.param_count, same_param);
    NEED(same_clauses_of(s, &a->as.func_decl.ret_generics, &b->as.func_decl.ret_generics,
                         &a->as.func_decl.where_clause, &b->as.func_decl.where_clause));
    NEED(same_type(s, a->as.func_decl.ret_type, b->as.func_decl.ret_type));
    NEED(same_type(s, a->as.func_decl.throws_type, b->as.func_decl.throws_type));
    EACH_P(a->as.func_decl.accessors, a->as.func_decl.accessor_count,
           b->as.func_decl.accessors, b->as.func_decl.accessor_count, same_accessor);
    return same_body(s, a->as.func_decl.body, a->as.func_decl.body_count, a->as.func_decl.has_body,
                     b->as.func_decl.body, b->as.func_decl.body_count, b->as.func_decl.has_body);
}

static bool same_alias(Same *s, const AstDecl *a, const AstDecl *b) {
    NEED(same_ident(&a->as.alias_decl.name, &b->as.alias_decl.name));
    NEED(same_clauses_of(s, &a->as.alias_decl.generics, &b->as.alias_decl.generics,
                         &a->as.alias_decl.where_clause, &b->as.alias_decl.where_clause));
    EACH(a->as.alias_decl.inherits, a->as.alias_decl.inherit_count,
         b->as.alias_decl.inherits, b->as.alias_decl.inherit_count, same_type);
    return same_type(s, a->as.alias_decl.aliased_type, b->as.alias_decl.aliased_type);
}

static bool same_name(Same *s, StrView a, StrView b) { (void)s; return same_text(a, b); }

static bool same_precedence(Same *s, const AstDecl *a, const AstDecl *b) {
    NEED(same_ident(&a->as.precedence_decl.name, &b->as.precedence_decl.name));
    NEED(same_text(a->as.precedence_decl.body_raw, b->as.precedence_decl.body_raw));
    NEED(same_text(a->as.precedence_decl.associativity, b->as.precedence_decl.associativity));
    NEED(a->as.precedence_decl.is_assignment == b->as.precedence_decl.is_assignment);
    EACH(a->as.precedence_decl.higher_than, a->as.precedence_decl.higher_count,
         b->as.precedence_decl.higher_than, b->as.precedence_decl.higher_count, same_name);
    EACH(a->as.precedence_decl.lower_than, a->as.precedence_decl.lower_count,
         b->as.precedence_decl.lower_than, b->as.precedence_decl.lower_count, same_name);
    return true;
}

static bool same_macro(Same *s, const AstDecl *a, const AstDecl *b) {
    NEED(same_ident(&a->as.macro_decl.name, &b->as.macro_decl.name));
    NEED(same_clauses_of(s, &a->as.macro_decl.generics, &b->as.macro_decl.generics,
                         &a->as.macro_decl.where_clause, &b->as.macro_decl.where_clause));
    EACH_P(a->as.macro_decl.params, a->as.macro_decl.param_count,
           b->as.macro_decl.params, b->as.macro_decl.param_count, same_param);
    NEED(same_type(s, a->as.macro_decl.ret_type, b->as.macro_decl.ret_type));
    return same_expr(s, a->as.macro_decl.init, b->as.macro_decl.init);
}

/* `one`: b is one element of a and has no members, as sdk_ast gives it. */
static bool same_decl_as(Same *s, const AstDecl *a, const AstDecl *b, bool one, uint32_t element) {
    NEED((a == NULL) == (b == NULL));
    if (!a) return true;
    NEED(a->kind == b->kind);
    s->decls[a->kind]++;
    s->nodes++;
    NEED(a->mods == b->mods);
    NEED(same_attrs(s, &a->attrs, &b->attrs));
    switch (a->kind) {
        case DECL_ERROR: return true;
        case DECL_IMPORT:
            NEED(same_text(a->as.import_decl.import_kind, b->as.import_decl.import_kind));
            NEED(same_text(a->as.import_decl.path, b->as.import_decl.path));
            return true;
        case DECL_STRUCT: case DECL_CLASS: case DECL_ACTOR: case DECL_ENUM: case DECL_PROTOCOL: case DECL_EXTENSION:
            return same_type_decl(s, a, b, !one);
        case DECL_ENUM_CASE:
            NEED(a->as.enum_case.is_indirect == b->as.enum_case.is_indirect);
            if (one) {
                NEED(b->as.enum_case.elem_count == 1);
                return same_elem(s, &a->as.enum_case.elems[element], &b->as.enum_case.elems[0]);
            }
            EACH_P(a->as.enum_case.elems, a->as.enum_case.elem_count,
                   b->as.enum_case.elems, b->as.enum_case.elem_count, same_elem);
            return true;
        case DECL_FUNC: case DECL_INIT: case DECL_DEINIT: case DECL_SUBSCRIPT: return same_func(s, a, b);
        case DECL_VAR: case DECL_LET:
            if (one) {
                NEED(b->as.var_decl.binding_count == 1);
                return same_binding(s, &a->as.var_decl.bindings[element], &b->as.var_decl.bindings[0]);
            }
            EACH_P(a->as.var_decl.bindings, a->as.var_decl.binding_count,
                   b->as.var_decl.bindings, b->as.var_decl.binding_count, same_binding);
            return true;
        case DECL_TYPEALIAS: case DECL_ASSOCIATEDTYPE: return same_alias(s, a, b);
        case DECL_PRECEDENCEGROUP: return same_precedence(s, a, b);
        case DECL_OPERATOR:
            NEED(same_text(a->as.operator_decl.op, b->as.operator_decl.op));
            NEED(same_ident(&a->as.operator_decl.precedence_group, &b->as.operator_decl.precedence_group));
            return true;
        case DECL_MACRO: return same_macro(s, a, b);
        case DECL_POUND_EXPR: return same_expr(s, a->as.pound_decl.expr, b->as.pound_decl.expr);
        case DECL_IF_CONFIG:
            EACH_P(a->as.if_config.clauses, a->as.if_config.clause_count,
                   b->as.if_config.clauses, b->as.if_config.clause_count, same_clause);
            return true;
        case DECL_STMT: return same_stmt(s, a->as.stmt_decl.stmt, b->as.stmt_decl.stmt);
    }
    return differs(__LINE__, "kind of declaration");
}

static bool same_decl(Same *s, const AstDecl *a, const AstDecl *b) { return same_decl_as(s, a, b, false, 0); }

/* ---- A small loader ---- */

static const char *pattern_name(SdkBuild *b, const AstPattern *p) {
    if (!p || p->kind != PAT_IDENT) return "";
    return arena_copy_sv(&b->arena, p->as.ident.name).ptr;
}

static const char *decl_name(SdkBuild *b, const AstDecl *d, uint32_t element) {
    StrView n = sv_empty();
    switch (d->kind) {
        case DECL_STRUCT: case DECL_CLASS: case DECL_ACTOR: case DECL_ENUM: case DECL_PROTOCOL:
            n = d->as.type_decl.name.name; break;
        case DECL_ENUM_CASE: n = d->as.enum_case.elems[element].name.name; break;
        case DECL_FUNC: n = d->as.func_decl.name.name; break;
        case DECL_INIT: return "init";
        case DECL_DEINIT: return "deinit";
        case DECL_SUBSCRIPT: return "subscript";
        case DECL_VAR: case DECL_LET: return pattern_name(b, d->as.var_decl.bindings[element].pattern);
        case DECL_TYPEALIAS: case DECL_ASSOCIATEDTYPE: n = d->as.alias_decl.name.name; break;
        case DECL_PRECEDENCEGROUP: n = d->as.precedence_decl.name.name; break;
        case DECL_OPERATOR: n = d->as.operator_decl.op; break;
        case DECL_MACRO: n = d->as.macro_decl.name.name; break;
        case DECL_ERROR: case DECL_IMPORT: case DECL_EXTENSION: case DECL_POUND_EXPR: case DECL_IF_CONFIG:
        case DECL_STMT: break;
    }
    return arena_copy_sv(&b->arena, n).ptr;
}

static bool is_type_kind(AstDeclKind k) { return k >= DECL_STRUCT && k <= DECL_EXTENSION; }

static SdkDeclId add_one(SdkBuild *b, SdkModuleId m, AstDecl *ast, uint32_t element, SdkDeclId parent) {
    SdkDeclId id = sdk_build_add_decl(b);
    SdkBuildDecl *d = &b->decls[id];
    d->ast = ast;
    d->element = element;
    d->kind = ast->kind;
    d->module = m;
    d->parent = parent;
    d->nominal = !parent ? SDK_NONE : b->decls[parent].kind == DECL_EXTENSION ? b->decls[parent].nominal : parent;
    d->mods = ast->mods;
    d->flags = ast->mods & (MOD_STATIC | MOD_CLASS) ? SDK_DECL_STATIC : 0;
    d->name = d->full_name = decl_name(b, ast, element);
    if (parent) {
        sdk_build_add_member(b, parent, id);
    } else {
        SdkBuildModule *bm = &b->modules[m];
        sdk_build_push(&bm->decls, &bm->decl_count, &bm->decl_cap, id);
    }
    return id;
}

/* Extended types are looked up in `names`, which holds the types met so far. */
static void add_tree(SdkBuild *b, SdkModuleId m, AstDecl *ast, SdkDeclId parent, SdkMap *names) {
    uint32_t n = ast->kind == DECL_VAR || ast->kind == DECL_LET ? ast->as.var_decl.binding_count
               : ast->kind == DECL_ENUM_CASE ? ast->as.enum_case.elem_count : 1;
    SdkDeclId id = SDK_NONE;
    for (uint32_t i = 0; i < n; i++) id = add_one(b, m, ast, i, parent);
    if (!is_type_kind(ast->kind)) return;
    if (ast->kind == DECL_EXTENSION) {
        const AstType *t = ast->as.type_decl.ext_type;
        if (t && t->kind == TYPE_NAMED) sdk_map_get(names, t->as.named.name.name, &b->decls[id].nominal);
    } else if (!sdk_map_get(names, ast->as.type_decl.name.name, NULL)) {
        sdk_map_put(names, ast->as.type_decl.name.name, id);
    }
    for (uint32_t i = 0; i < ast->as.type_decl.member_count; i++) add_tree(b, m, ast->as.type_decl.members[i], id, names);
}

static bool add_source(SdkBuild *b, SdkModuleId m, const char *text, uint32_t len, const OperatorTable *ops,
                       SdkMap *names) {
    ParseResult r;
    SourceFile *f = parse_source_file_with(&b->arena, text, len, ops, &r);
    if (!r.ok) {
        fprintf(stderr, "%s:%u:%u: %s at '%.*s'\n", b->modules[m].info.name, r.first_error.loc.line,
                r.first_error.loc.col, r.first_error.msg, (int)r.first_error.tok_text.len, r.first_error.tok_text.ptr);
        return false;
    }
    for (uint32_t i = 0; i < f->decl_count; i++) add_tree(b, m, f->decls[i], SDK_NONE, names);
    return true;
}

static void mark_types(SdkBuild *b, const SdkMap *names) {
    Same s = { .build = b, .mark = names };
    for (uint32_t i = 1; i < b->decl_count; i++)
        same_decl_as(&s, b->decls[i].ast, b->decls[i].ast, false, 0);
}

/* Reads every tree back in both forms. */
static uint32_t check_trees(SdkBuild *b, SdkImage *img, Same *s) {
    uint32_t bad = 0;
    s->build = b;
    s->img = img;
    for (uint32_t i = 1; i < b->decl_count; i++) {
        const SdkBuildDecl *d = &b->decls[i];
        const AstDecl *t = sdk_ast(img, i), *u = sdk_ast_with_body(img, i);
        differs_line = 0;
        s->stripped = true;
        bool ok = t && same_decl_as(s, d->ast, t, true, d->element) && sdk_decl_of_ast(img, t) == i &&
                  sdk_ast(img, i) == t;
        s->stripped = false;
        if (u) ok = ok && u != t && same_decl_as(s, d->ast, u, true, d->element) && sdk_decl_of_ast(img, u) == i;
        else if (ok) ok = same_decl_as(s, d->ast, t, true, d->element);     /* nothing was left out */
        if (!ok && bad++ < 10) fprintf(stderr, "declaration %u (%s) does not come back\n", i, d->name);
    }
    return bad;
}

/* ---- Source with every kind of node ---- */

/* Functions and accessors without bodies are allowed only in an interface. */
#define INTERFACE "// swift-interface-format-version: 1.0\n"

static const char every_kind[] = INTERFACE
    "@_exported import struct Alpha.Beta\n"
    "import Gamma\n"
    "precedencegroup Pipe { associativity: left\n higherThan: AdditionPrecedence\n lowerThan: MultiplicationPrecedence\n assignment: true }\n"
    "infix operator |> : Pipe\n"
    "postfix operator +++\n"
    "prefix operator ---\n"
    "@available(iOS 17.0, *) @frozen public struct Box<T: Hashable, each U>: Sendable, Swift.Equatable where T: Codable, T.A == Int {\n"
    "  public var a, b: Int\n"
    "  public let c: T? = nil, d = 5\n"
    "  @usableFromInline internal var `class`: Int { get { return 1 } nonmutating set(v) { _ = v } }\n"
    "  public var e: Int { 7 }\n"
    "  public var f: Int { get async throws(Failure) }\n"
    "  public var g: Int = 3 { willSet { print(newValue) } didSet(old) { print(old) } }\n"
    "  public init?(_ x: Int = 4, y z: inout [Int], rest: String...) rethrows { return nil }\n"
    "  public init!() {}\n"
    "  public subscript<V>(i: Int, default d: @autoclosure () -> V) -> V where V: Hashable { get { d() } _modify { yield &q } }\n"
    "  public static func + (l: Self, r: Self) -> Self { l }\n"
    "  public func empty() {}\n"
    "  public mutating func pack(_ x: repeat each U) async throws(Failure) -> (repeat (each U)?) { (repeat each x) }\n"
    "}\n"
    "public final class Thing: NSObject { deinit { }\n weak var owner: AnyObject?\n unowned(unsafe) let o: Thing\n class func make() -> Thing! }\n"
    "public actor Worker { nonisolated func f() {} }\n"
    "indirect public enum Tree: Int { case leaf, node(left: Tree, _ x: Int = 3)\n indirect case raw = 7, other = -1 }\n"
    "public protocol Shape<Element>: AnyObject where Element: Equatable { associatedtype Element: Hashable = Int where Element: Codable\n var v: Int { get set }\n static func make() -> Self }\n"
    "extension Box: @unchecked Sendable where T == Int { public typealias Pair<X> = (first: X, X) where X: Hashable }\n"
    "public typealias Fn = @Sendable @convention(c) (inout Int, borrowing Box<Int, String>) async throws -> Void\n"
    "public typealias Many = [String: [Int]?]\n"
    "public typealias Row = [3 of Int]\n"
    "public typealias Both = any Shape & Sendable\n"
    "public typealias Meta = (Int.Type, Shape.Protocol, Any)\n"
    "public func opaque(_ x: some Shape, _ y: consuming ~Copyable, z: isolated Worker) -> some Shape\n"
    "@freestanding(expression) public macro stringify<T>(_ value: T) -> (T, String) = #externalMacro(module: \"M\", type: \"S\") where T: Hashable\n"
    "#if os(iOS) && !DEBUG\n"
    "public func only() { func inner() { 1 } }\n"
    "#elseif canImport(Zeta)\n"
    "public struct Other { var x = 1; func f() { g() } }\n"
    "#else\n"
    "let z = 1\n"
    "#endif\n"
    "#warning(\"note\")\n"
    "public let table: (Int) -> Int = { [weak self, unowned(safe) q = p, k] (a: Int, _ b: inout Int, c: Int...) async throws(Failure) -> Int in func local() { 1 }; return a }\n"
    "func statements(xs: [Int]) async throws {\n"
    "  let regex = #/a+b/#\n"
    "  var f = 1.5e3, s = \"x\\(xs, radix: 2) y\\(f)\", n = nil as Int?\n"
    "  outer: for case let x? in xs where x > 1 { if x == 2 { continue outer } else if x == 3 { break outer } else { break } }\n"
    "  for try await y: Int in stream { print(y) }\n"
    "  while let q = next(), case .some(let w) = q, #available(iOS 18, *), w { continue }\n"
    "  repeat { f += 1 } while f < 10\n"
    "  guard var h: Int = f, xs.isEmpty else { throw Failure.bad }\n"
    "  defer { cleanup() }\n"
    "  do throws(Failure) { try! go(); try? go(); try go() } catch let e as Failure where e.x { throw e } catch .a, .b(1) { } catch { }\n"
    "  switch (f, s) {\n"
    "  case (let a, _) where a > 1, (is Int, var b): fallthrough\n"
    "  case Tree.node(left: let l, 3): print(l)\n"
    "  case .leaf: break\n"
    "  case 1...3: break\n"
    "  case let c as Int: break\n"
    "  #if DEBUG\n"
    "  case .raw: break\n"
    "  #endif\n"
    "  #warning(\"in a switch\")\n"
    "  @unknown default: break\n"
    "  }\n"
    "  _ = a < b < c\n"
    "  _ = a |> b |> c\n"
    "  let v = if f > 1 { 1 } else { 2 }\n"
    "  let u = switch f { case 1: 2\n default: 3 }\n"
    "  let o = do { 1 } catch { 2 }\n"
    "  let ty = (@Sendable () -> Void).self\n"
    "  if case let q? = n { }\n"
    "  switch n { case (1)?: break\n case nil: break\n case (let q?, _): break\n default: break }\n"
    "  let i = x?.y![0, k: 1]<Int>().z+++\n"
    "  let g = Box<Int, String>(a: 1) { $0 } then: { x, y in x }\n"
    "  let t = cond ? [1, 2] : [\"a\": 1, \"b\": 2]\n"
    "  let e: [Int: Int] = [:], e2 = [Int](), e3 = [Int: Int]()\n"
    "  let k = \\Box<Int>.a?.b[0].c!, k2 = \\.self\n"
    "  let c1 = consume f, c2 = copy s, c3 = unsafe f, c4 = await f, c5 = ---f, c6 = (a: 1, 2)\n"
    "  swap(&f, &s)\n"
    "  super.go()\n"
    "  self.go(true, false)\n"
    "  x = y as? Int; x = y as! Int; x = y is Int; x = .leaf\n"
    "  let p = #stringify(1) { 2 }\n"
    "  let m = base\n"
    "    .first()\n"
    "    #if DEBUG\n"
    "    .second()\n"
    "    #if os(iOS)\n"
    "    .third { 1 }\n"
    "    #endif\n"
    "    .fourth\n"
    "    #else\n"
    "    .fifth\n"
    "    #endif\n"
    "    .last()\n"
    "  #if DEBUG\n"
    "  print(1)\n"
    "  #endif\n"
    "  struct Local { var x: Int { 1 }; func f() { } }\n"
    "}\n"
    "func each<each T>(_ t: repeat each T) { repeat print(each t) }\n"
    "public struct Grid<let N: Int> { public var cells: Swift::Int; var `in`: Swift.Array<Swift::Int> { [] } }\n"
    "func takes(_ f: @escaping @Sendable (_ a: inout Int, _ b: Int) -> Int, x: consuming sending Grid<3>) -> <T: P where T.A == Int> T { f }\n"
    "func casts(x: Any) { switch x { case let (n, _) as (Int, Int): use(n)\n case .some(let y) as Int?: use(y)\n default: break } }\n"
    "print(1)\n";

static void report_unseen(const char *what, const uint32_t *seen, uint32_t n, const char *(*name)(uint32_t)) {
    for (uint32_t i = 1; i < n; i++)
        if (!check_at(__LINE__, seen[i] > 0, "a kind of node is not covered")) fprintf(stderr, "  %s %s\n", what, name(i));
}

static const char *decl_kind(uint32_t k) { return ast_decl_kind_name((AstDeclKind)k); }
static const char *type_kind(uint32_t k) { return ast_type_kind_name((AstTypeKind)k); }
static const char *pat_kind(uint32_t k) { return ast_pattern_kind_name((AstPatternKind)k); }
static const char *stmt_kind(uint32_t k) { return ast_stmt_kind_name((AstStmtKind)k); }
static const char *expr_kind(uint32_t k) { return ast_expr_kind_name((AstExprKind)k); }

static void check_all_kinds(const Same *s) {
    report_unseen("declaration", s->decls, DECL_STMT + 1, decl_kind);
    report_unseen("type", s->types, TYPE_ANY + 1, type_kind);
    report_unseen("pattern", s->pats, PAT_EXPR + 1, pat_kind);
    report_unseen("statement", s->stmts, STMT_IF_CONFIG + 1, stmt_kind);
    report_unseen("expression", s->exprs, EXPR_TYPE + 1, expr_kind);
}

static char dir[1024], image_path[1100];

static void test_every_kind(void) {
    SdkBuild b;
    SdkMap names = {0};
    char err[256] = "";
    sdk_build_init(&b, "", "arm64-apple-ios27.3-simulator", NULL);
    b.sdk_build = "24C60";
    SdkModuleId m = sdk_build_add_module(&b, "All");
    CHECK(add_source(&b, m, every_kind, sizeof(every_kind) - 1, NULL, &names));
    mark_types(&b, &names);
    CHECK(b.type_ref_count > 5);
    if (!CHECK(sdk_image_write(&b, image_path))) fprintf(stderr, "%s\n", b.error);
    SdkImage *img = sdk_image_open(image_path, err, sizeof(err));
    if (CHECK(img != NULL)) {
        Same s = {0};
        CHECK(check_trees(&b, img, &s) == 0);
        check_all_kinds(&s);
        CHECK(sdk_decl_count(img) == b.decl_count - 1);
        sdk_image_close(img);
    } else fprintf(stderr, "%s\n", err);
    sdk_map_free(&names);
    sdk_build_free(&b);
}

/* ---- Random trees: every field gets every kind of value ---- */

typedef struct Gen { SdkBuild *b; uint64_t state; int budget; AstExpr *base; } Gen;

static uint32_t rnd(Gen *g, uint32_t n) {
    g->state ^= g->state << 13;
    g->state ^= g->state >> 7;
    g->state ^= g->state << 17;
    return (uint32_t)((g->state >> 16) % n);
}

static bool coin(Gen *g) { return rnd(g, 2); }
static void *new_(Gen *g, size_t n) { return arena_alloc_zero(&g->b->arena, n, 8); }

static StrView g_str(Gen *g) {
    static const char *const words[] = { "", "x", "value", "longer name with spaces", "\xc3\xa9t\xc3\xa9", "=>" };
    uint32_t k = rnd(g, 9);
    if (k == 8) return (StrView){ NULL, 0 };
    if (k < 6) return sv_from_cstr(words[k]);
    char text[16];
    int n = snprintf(text, sizeof(text), "s%u", rnd(g, 500));
    return arena_copy_sv(&g->b->arena, sv_make(text, (uint32_t)n));
}

static AstIdent g_ident(Gen *g) {
    AstIdent id = { .name = g_str(g), .backticked = coin(g), .is_module = coin(g) };
    if (coin(g)) id.module = g_str(g);
    return id;
}
/* An empty list is NULL half of the time. */
static uint32_t g_count(Gen *g) { return g->budget <= 0 ? 0 : rnd(g, 4); }

static AstType *g_type(Gen *g);
static AstExpr *g_expr(Gen *g);
static AstPattern *g_pat(Gen *g);
static AstStmt *g_stmt(Gen *g);
static AstDecl *g_decl(Gen *g);

/* No node now and then, and always once the budget is used up. */
static bool stop(Gen *g) { return --g->budget < 0 || rnd(g, 8) == 0; }

#define G_LIST(g, items, count, make) do { \
        (count) = g_count(g); \
        (items) = (count) || coin(g) ? new_(g, (count) * sizeof(*(items))) : NULL; \
        for (uint32_t j_ = 0; j_ < (count); j_++) (items)[j_] = make(g); \
    } while (0)

static AstAttr g_attr(Gen *g) { return (AstAttr){ .name = g_str(g), .raw_args = g_str(g), .has_args = coin(g) }; }
static AstAttrList g_attrs(Gen *g) { AstAttrList l; G_LIST(g, l.items, l.count, g_attr); return l; }

static AstGenericParam g_generic(Gen *g) {
    AstGenericParam p = { .name = g_ident(g), .is_pack = coin(g), .is_suppressed = coin(g), .is_value = coin(g) };
    p.constraint = g_type(g);
    p.attrs = g_attrs(g);
    return p;
}
static AstGenericReq g_req(Gen *g) {
    AstGenericReq r = { .kind = (AstGenericReqKind)rnd(g, 2) };
    r.lhs = g_type(g);
    r.rhs = g_type(g);
    return r;
}
static AstWhereClause g_where(Gen *g) { AstWhereClause w; G_LIST(g, w.reqs, w.req_count, g_req); return w; }
static AstGenericClause g_generics(Gen *g) {
    AstGenericClause c = {0};
    G_LIST(g, c.params, c.param_count, g_generic);
    if (c.param_count && coin(g)) c.where = g_where(g);
    return c;
}

static AstParam g_param(Gen *g) {
    AstParam p = { .label = g_str(g), .name = g_ident(g), .is_variadic = coin(g) };
    p.attrs = g_attrs(g);
    p.type = g_type(g);
    p.default_val = g_expr(g);
    return p;
}

static AstCallArg g_arg(Gen *g) { AstCallArg a = { .label = g_str(g) }; a.value = g_expr(g); return a; }
static AstTrailingClosure g_trailer(Gen *g) { AstTrailingClosure t = { .label = g_str(g) }; t.closure = g_expr(g); return t; }

static AstAccessor g_accessor(Gen *g) {
    AstAccessor a = { .kind = g_str(g), .param_name = g_ident(g), .mods = (uint64_t)rnd(g, 1u << 31) << rnd(g, 20),
                      .is_async = coin(g), .is_throws = coin(g), .has_body = coin(g) };
    a.attrs = g_attrs(g);
    a.throws_type = g_type(g);
    if (coin(g)) G_LIST(g, a.body, a.body_count, g_stmt);
    return a;
}

static AstPatternBinding g_binding(Gen *g) {
    AstPatternBinding b = { .has_accessor_block = coin(g) };
    b.pattern = g_pat(g);
    b.type = g_type(g);
    b.init = g_expr(g);
    G_LIST(g, b.accessors, b.accessor_count, g_accessor);
    return b;
}

static AstEnumCaseElem g_elem(Gen *g) {
    AstEnumCaseElem e = { .name = g_ident(g), .has_assoc_params = coin(g) };
    G_LIST(g, e.assoc_params, e.assoc_count, g_param);
    e.raw_value = g_expr(g);
    return e;
}

static AstSwitchCase g_case(Gen *g);

/* `chain` starts at `chain_base`, or at the base of a `#if` further out, or has none. */
static AstIfConfigClause g_clause(Gen *g) {
    AstIfConfigClause c = { .directive = g_str(g) };
    c.condition = g_expr(g);
    G_LIST(g, c.decls, c.decl_count, g_decl);
    G_LIST(g, c.stmts, c.stmt_count, g_stmt);
    G_LIST(g, c.cases, c.case_count, g_case);
    AstExpr *outer = g->base;
    if (coin(g)) {
        c.chain_base = new_(g, sizeof(AstExpr));
        g->base = c.chain_base;
    }
    c.chain = g_expr(g);
    g->base = outer;
    return c;
}

static AstSwitchCase g_case(Gen *g) {
    AstSwitchCase c = { .is_default = coin(g), .is_unknown = coin(g) };
    G_LIST(g, c.patterns, c.pattern_count, g_pat);
    if (coin(g)) {
        c.where_clauses = new_(g, c.pattern_count * sizeof(AstExpr *));
        for (uint32_t i = 0; i < c.pattern_count; i++) c.where_clauses[i] = g_expr(g);
    }
    G_LIST(g, c.stmts, c.stmt_count, g_stmt);
    if (rnd(g, 4) == 0) G_LIST(g, c.if_config, c.if_config_count, g_clause);
    c.directive = g_expr(g);
    return c;
}

static AstCondition g_cond(Gen *g) {
    AstCondition c = { .is_var = coin(g), .avail_text = g_str(g) };
    c.kind = rnd(g, COND_AVAILABILITY + 1);
    c.pattern = g_pat(g);
    c.type = g_type(g);
    c.expr = g_expr(g);
    return c;
}

static AstCatchClause g_catch(Gen *g) {
    AstCatchClause c = {0};
    G_LIST(g, c.patterns, c.pattern_count, g_pat);
    c.where_clauses = new_(g, c.pattern_count * sizeof(AstExpr *));
    for (uint32_t i = 0; i < c.pattern_count; i++) c.where_clauses[i] = g_expr(g);
    G_LIST(g, c.body, c.body_count, g_stmt);
    return c;
}

static AstTupleTypeElem g_type_elem(Gen *g) { AstTupleTypeElem e = { .label = g_str(g) }; e.type = g_type(g); return e; }

static AstType *g_type(Gen *g) {
    if (stop(g)) return NULL;
    AstType *t = new_(g, sizeof(*t));
    t->kind = (AstTypeKind)rnd(g, TYPE_ANY + 1);
    t->is_variadic = coin(g);
    if (coin(g)) sdk_build_set_type(g->b, t, 1 + rnd(g, 300));
    switch (t->kind) {
        case TYPE_ERROR: case TYPE_SELF: case TYPE_ANY: break;
        case TYPE_NAMED:
            t->as.named.base = g_type(g);
            t->as.named.name = g_ident(g);
            G_LIST(g, t->as.named.generic_args, t->as.named.generic_arg_count, g_type);
            break;
        case TYPE_OPTIONAL: case TYPE_IUO: case TYPE_ARRAY: case TYPE_OPAQUE: case TYPE_EXISTENTIAL:
        case TYPE_SUPPRESSED: case TYPE_PACK_EXPANSION: case TYPE_PACK_ELEMENT:
            t->as.unary.inner = g_type(g);
            break;
        case TYPE_DICT: t->as.dict.key = g_type(g); t->as.dict.value = g_type(g); break;
        case TYPE_INLINE_ARRAY:
            t->as.inline_array.count_expr = g_expr(g);
            t->as.inline_array.elem_type = g_type(g);
            break;
        case TYPE_TUPLE: G_LIST(g, t->as.tuple.elems, t->as.tuple.elem_count, g_type_elem); break;
        case TYPE_FUNC:
            G_LIST(g, t->as.func.params, t->as.func.param_count, g_type);
            if (coin(g)) {
                t->as.func.labels = new_(g, t->as.func.param_count * sizeof(StrView));
                for (uint32_t i = 0; i < t->as.func.param_count; i++) t->as.func.labels[i] = g_str(g);
            }
            t->as.func.is_async = coin(g);
            t->as.func.is_throws = coin(g);
            t->as.func.throws_type = g_type(g);
            t->as.func.ret_type = g_type(g);
            break;
        case TYPE_COMPOSITION: G_LIST(g, t->as.comp.types, t->as.comp.type_count, g_type); break;
        case TYPE_ATTRIBUTED:
            t->as.attributed.attrs = g_attrs(g);
            for (uint32_t n = rnd(g, 4); n > 1; n--) ast_add_specifier(&g->b->arena, t, n == 2 ? "consuming" : "sending");
            t->as.attributed.inner = g_type(g);
            break;
        case TYPE_METATYPE: t->as.metatype.base = g_type(g); t->as.metatype.is_protocol = coin(g); break;
    }
    return t;
}

static AstTuplePatElem g_pat_elem(Gen *g) { AstTuplePatElem e = { .label = g_str(g) }; e.pat = g_pat(g); return e; }

static AstPattern *g_pat(Gen *g) {
    if (stop(g)) return NULL;
    AstPattern *p = new_(g, sizeof(*p));
    p->kind = (AstPatternKind)rnd(g, PAT_EXPR + 1);
    switch (p->kind) {
        case PAT_ERROR: case PAT_WILDCARD: break;
        case PAT_IDENT: p->as.ident = g_ident(g); break;
        case PAT_VALUE_BINDING:
            p->as.binding.is_var = coin(g);
            p->as.binding.is_inout = coin(g);
            p->as.binding.inner = g_pat(g);
            break;
        case PAT_TUPLE: G_LIST(g, p->as.tuple.elems, p->as.tuple.elem_count, g_pat_elem); break;
        case PAT_ENUM_CASE:
            p->as.enum_case.type = g_type(g);
            p->as.enum_case.case_name = g_ident(g);
            p->as.enum_case.sub_pat = g_pat(g);
            break;
        case PAT_OPTIONAL: p->as.optional.inner = g_pat(g); break;
        case PAT_IS: p->as.is_pat.sub = g_pat(g); p->as.is_pat.type = g_type(g); break;
        case PAT_EXPR: p->as.expr_pat.expr = g_expr(g); break;
    }
    return p;
}

static AstStmt *g_stmt(Gen *g) {
    if (stop(g)) return NULL;
    AstStmt *s = new_(g, sizeof(*s));
    s->kind = (AstStmtKind)rnd(g, STMT_IF_CONFIG + 1);
    switch (s->kind) {
        case STMT_ERROR: case STMT_FALLTHROUGH: break;
        case STMT_DECL: s->as.decl = g_decl(g); break;
        case STMT_EXPR: case STMT_RETURN: case STMT_THROW: s->as.expr = g_expr(g); break;
        case STMT_BREAK: case STMT_CONTINUE: s->as.label = g_ident(g); break;
        case STMT_DEFER: G_LIST(g, s->as.block.body, s->as.block.body_count, g_stmt); break;
        case STMT_IF: case STMT_GUARD:
            G_LIST(g, s->as.if_stmt.conds, s->as.if_stmt.cond_count, g_cond);
            G_LIST(g, s->as.if_stmt.then_body, s->as.if_stmt.then_count, g_stmt);
            s->as.if_stmt.else_if = g_stmt(g);
            G_LIST(g, s->as.if_stmt.else_body, s->as.if_stmt.else_count, g_stmt);
            break;
        case STMT_SWITCH:
            s->as.switch_stmt.subject = g_expr(g);
            G_LIST(g, s->as.switch_stmt.cases, s->as.switch_stmt.case_count, g_case);
            break;
        case STMT_FOR_IN:
            s->as.for_in.is_case = coin(g);
            s->as.for_in.is_try = coin(g);
            s->as.for_in.is_await = coin(g);
            s->as.for_in.is_unsafe = coin(g);
            s->as.for_in.pattern = g_pat(g);
            s->as.for_in.sequence = g_expr(g);
            s->as.for_in.where_expr = g_expr(g);
            s->as.for_in.type = g_type(g);
            G_LIST(g, s->as.for_in.body, s->as.for_in.body_count, g_stmt);
            break;
        case STMT_WHILE:
            G_LIST(g, s->as.while_stmt.conds, s->as.while_stmt.cond_count, g_cond);
            G_LIST(g, s->as.while_stmt.body, s->as.while_stmt.body_count, g_stmt);
            break;
        case STMT_REPEAT_WHILE:
            G_LIST(g, s->as.repeat_while.body, s->as.repeat_while.body_count, g_stmt);
            s->as.repeat_while.cond = g_expr(g);
            break;
        case STMT_DO:
            s->as.do_stmt.throws_type = g_type(g);
            G_LIST(g, s->as.do_stmt.body, s->as.do_stmt.body_count, g_stmt);
            G_LIST(g, s->as.do_stmt.catches, s->as.do_stmt.catch_count, g_catch);
            break;
        case STMT_LABELED: s->as.labeled.label = g_ident(g); s->as.labeled.stmt = g_stmt(g); break;
        case STMT_IF_CONFIG: G_LIST(g, s->as.if_config.clauses, s->as.if_config.clause_count, g_clause); break;
    }
    return s;
}

static AstCaptureItem g_capture(Gen *g) {
    AstCaptureItem c = { .mods = rnd(g, 1u << 30), .name = g_ident(g) };
    c.init = g_expr(g);
    return c;
}

static AstClosureParam g_closure_param(Gen *g) {
    AstClosureParam p = { .first_name = g_ident(g), .second_name = g_ident(g), .is_variadic = coin(g) };
    p.attrs = g_attrs(g);
    p.type = g_type(g);
    return p;
}

static AstDictElem g_dict_elem(Gen *g) { AstDictElem d; d.key = g_expr(g); d.value = g_expr(g); return d; }

static AstKeyPathComp g_comp(Gen *g) {
    AstKeyPathComp c = { .kind = (AstKeyPathCompKind)rnd(g, KEYPATH_FORCE_UNWRAP + 1), .name = g_ident(g) };
    G_LIST(g, c.args, c.arg_count, g_arg);
    G_LIST(g, c.type_args, c.type_arg_count, g_type);
    return c;
}

static void g_expr_fields(Gen *g, AstExpr *e) {
    switch (e->kind) {
        case EXPR_ERROR: case EXPR_NIL: case EXPR_SELF: case EXPR_SUPER: case EXPR_WILDCARD: break;
        case EXPR_INT: case EXPR_FLOAT: case EXPR_STRING: case EXPR_REGEX: e->as.lit = g_str(g); break;
        case EXPR_STRING_INTERP: G_LIST(g, e->as.interp.parts, e->as.interp.part_count, g_expr); break;
        case EXPR_BOOL: e->as.bool_val = coin(g); break;
        case EXPR_IDENT: case EXPR_IMPLICIT_MEMBER: e->as.ident = g_ident(g); break;
        case EXPR_MEMBER: e->as.member.base = g_expr(g); e->as.member.member = g_ident(g); break;
        case EXPR_OPTIONAL_CHAIN: case EXPR_FORCE_UNWRAP: case EXPR_AWAIT: case EXPR_UNSAFE: case EXPR_CONSUME:
        case EXPR_COPY: case EXPR_EACH: case EXPR_REPEAT: case EXPR_INOUT:
            e->as.unary.inner = g_expr(g);
            break;
        case EXPR_CALL: case EXPR_SUBSCRIPT:
            e->as.call.callee = g_expr(g);
            G_LIST(g, e->as.call.args, e->as.call.arg_count, g_arg);
            G_LIST(g, e->as.call.trailers, e->as.call.trailer_count, g_trailer);
            break;
        case EXPR_SPECIALIZE:
            e->as.specialize.base = g_expr(g);
            G_LIST(g, e->as.specialize.type_args, e->as.specialize.type_arg_count, g_type);
            break;
        case EXPR_PREFIX: case EXPR_POSTFIX: case EXPR_BINARY: case EXPR_ASSIGN:
            e->as.op_expr.op = g_str(g);
            e->as.op_expr.lhs = g_expr(g);
            e->as.op_expr.rhs = g_expr(g);
            break;
        case EXPR_TERNARY:
            e->as.ternary.cond = g_expr(g);
            e->as.ternary.then_expr = g_expr(g);
            e->as.ternary.else_expr = g_expr(g);
            break;
        case EXPR_CAST: e->as.cast.op = g_str(g); e->as.cast.expr = g_expr(g); e->as.cast.type = g_type(g); break;
        case EXPR_TRY: e->as.try_expr.qualifier = g_str(g); e->as.try_expr.expr = g_expr(g); break;
        case EXPR_CLOSURE:
            G_LIST(g, e->as.closure.captures, e->as.closure.capture_count, g_capture);
            G_LIST(g, e->as.closure.params, e->as.closure.param_count, g_closure_param);
            e->as.closure.is_async = coin(g);
            e->as.closure.is_throws = coin(g);
            e->as.closure.throws_type = g_type(g);
            e->as.closure.ret_type = g_type(g);
            G_LIST(g, e->as.closure.body, e->as.closure.body_count, g_stmt);
            e->as.closure.attrs = g_attrs(g);
            break;
        case EXPR_TUPLE: G_LIST(g, e->as.tuple.elems, e->as.tuple.elem_count, g_arg); break;
        case EXPR_ARRAY: G_LIST(g, e->as.array.elems, e->as.array.elem_count, g_expr); break;
        case EXPR_DICT: G_LIST(g, e->as.dict.elems, e->as.dict.elem_count, g_dict_elem); break;
        case EXPR_KEYPATH:
            e->as.keypath.root_type = g_type(g);
            e->as.keypath.path_raw = g_str(g);
            G_LIST(g, e->as.keypath.comps, e->as.keypath.comp_count, g_comp);
            break;
        case EXPR_POUND_EXPR:
            e->as.pound.name = g_str(g);
            G_LIST(g, e->as.pound.args, e->as.pound.arg_count, g_arg);
            G_LIST(g, e->as.pound.trailers, e->as.pound.trailer_count, g_trailer);
            break;
        case EXPR_IF: case EXPR_SWITCH: case EXPR_DO: e->as.stmt_expr.stmt = g_stmt(g); break;
        case EXPR_IF_CONFIG:
            e->as.if_config.base = g_expr(g);
            G_LIST(g, e->as.if_config.clauses, e->as.if_config.clause_count, g_clause);
            break;
        case EXPR_TYPE: e->as.type_expr.type = g_type(g); break;
    }
}

static AstExpr *g_expr(Gen *g) {
    if (g->base && rnd(g, 6) == 0) return g->base;
    if (stop(g)) return NULL;
    AstExpr *e = new_(g, sizeof(*e));
    e->kind = (AstExprKind)rnd(g, EXPR_TYPE + 1);
    if (rnd(g, 5) == 0) e->fold_error = coin(g) ? "adjacent operators" : "";
    g_expr_fields(g, e);
    return e;
}

static AstDecl *g_decl(Gen *g) {
    if (stop(g)) return NULL;
    AstDecl *d = new_(g, sizeof(*d));
    d->kind = (AstDeclKind)rnd(g, DECL_STMT + 1);
    d->mods = (uint64_t)rnd(g, 1u << 31) << rnd(g, 11);
    d->attrs = g_attrs(g);
    switch (d->kind) {
        case DECL_ERROR: break;
        case DECL_IMPORT: d->as.import_decl.import_kind = g_str(g); d->as.import_decl.path = g_str(g); break;
        case DECL_STRUCT: case DECL_CLASS: case DECL_ACTOR: case DECL_ENUM: case DECL_PROTOCOL: case DECL_EXTENSION:
            d->as.type_decl.name = g_ident(g);
            d->as.type_decl.generics = g_generics(g);
            G_LIST(g, d->as.type_decl.inherits, d->as.type_decl.inherit_count, g_type);
            d->as.type_decl.where_clause = g_where(g);
            G_LIST(g, d->as.type_decl.members, d->as.type_decl.member_count, g_decl);
            d->as.type_decl.ext_type = g_type(g);
            break;
        case DECL_ENUM_CASE:
            d->as.enum_case.is_indirect = coin(g);
            G_LIST(g, d->as.enum_case.elems, d->as.enum_case.elem_count, g_elem);
            break;
        case DECL_FUNC: case DECL_INIT: case DECL_DEINIT: case DECL_SUBSCRIPT:
            d->as.func_decl.name = g_ident(g);
            d->as.func_decl.failable = g_str(g);
            d->as.func_decl.generics = g_generics(g);
            G_LIST(g, d->as.func_decl.params, d->as.func_decl.param_count, g_param);
            d->as.func_decl.ret_generics = g_generics(g);
            d->as.func_decl.ret_type = g_type(g);
            d->as.func_decl.throws_type = g_type(g);
            d->as.func_decl.where_clause = g_where(g);
            d->as.func_decl.has_body = coin(g);
            if (d->as.func_decl.has_body) G_LIST(g, d->as.func_decl.body, d->as.func_decl.body_count, g_stmt);
            G_LIST(g, d->as.func_decl.accessors, d->as.func_decl.accessor_count, g_accessor);
            break;
        case DECL_VAR: case DECL_LET:
            G_LIST(g, d->as.var_decl.bindings, d->as.var_decl.binding_count, g_binding);
            break;
        case DECL_TYPEALIAS: case DECL_ASSOCIATEDTYPE:
            d->as.alias_decl.name = g_ident(g);
            d->as.alias_decl.generics = g_generics(g);
            G_LIST(g, d->as.alias_decl.inherits, d->as.alias_decl.inherit_count, g_type);
            d->as.alias_decl.where_clause = g_where(g);
            d->as.alias_decl.aliased_type = g_type(g);
            break;
        case DECL_PRECEDENCEGROUP:
            d->as.precedence_decl.name = g_ident(g);
            d->as.precedence_decl.body_raw = g_str(g);
            d->as.precedence_decl.associativity = g_str(g);
            d->as.precedence_decl.is_assignment = coin(g);
            G_LIST(g, d->as.precedence_decl.higher_than, d->as.precedence_decl.higher_count, g_str);
            G_LIST(g, d->as.precedence_decl.lower_than, d->as.precedence_decl.lower_count, g_str);
            break;
        case DECL_OPERATOR: d->as.operator_decl.op = g_str(g); d->as.operator_decl.precedence_group = g_ident(g); break;
        case DECL_MACRO:
            d->as.macro_decl.name = g_ident(g);
            d->as.macro_decl.generics = g_generics(g);
            G_LIST(g, d->as.macro_decl.params, d->as.macro_decl.param_count, g_param);
            d->as.macro_decl.ret_type = g_type(g);
            d->as.macro_decl.init = g_expr(g);
            d->as.macro_decl.where_clause = g_where(g);
            break;
        case DECL_POUND_EXPR: d->as.pound_decl.expr = g_expr(g); break;
        case DECL_IF_CONFIG: G_LIST(g, d->as.if_config.clauses, d->as.if_config.clause_count, g_clause); break;
        case DECL_STMT: d->as.stmt_decl.stmt = g_stmt(g); break;
    }
    return d;
}

static uint32_t element_count(const AstDecl *d) {
    return d->kind == DECL_VAR || d->kind == DECL_LET ? d->as.var_decl.binding_count
         : d->kind == DECL_ENUM_CASE ? d->as.enum_case.elem_count : 1;
}

/* A declaration that stands for at least one name. */
static AstDecl *g_whole_decl(Gen *g) {
    for (;;) {
        g->budget = 200;
        AstDecl *d = g_decl(g);
        if (d && element_count(d)) return d;
    }
}

/* Every kind of node in random trees that do not depend on the parser. */
static void add_random(Gen *g, SdkModuleId m, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        AstDecl *d = g_whole_decl(g);
        SdkDeclId id = add_one(g->b, m, d, 0, SDK_NONE);
        g->b->decls[id].element = rnd(g, element_count(d));
    }
}

enum { CHANGE_CUT = 1, CHANGE_CONTENT = 2, CHANGE_FILE = 4 };

static bool change_file(int change) {
    char junk[4096], other[1100];
    memset(junk, 0x5a, sizeof(junk));
    snprintf(other, sizeof(other), "%s.new", image_path);
    FILE *f = fopen(change & CHANGE_FILE ? other : image_path, change & CHANGE_FILE ? "wb" : "r+b");
    struct stat st;
    bool ok = f && stat(image_path, &st) == 0;
    for (off_t at = 0; ok && change != CHANGE_CUT && at < st.st_size; at += (off_t)sizeof(junk))
        ok = fwrite(junk, 1, sizeof(junk), f) == sizeof(junk);
    ok = ok && fflush(f) == 0 && (!(change & CHANGE_CUT) || ftruncate(fileno(f), 100) == 0);
    if (f) fclose(f);
    return ok && (!(change & CHANGE_FILE) || rename(other, image_path) == 0);
}

static bool one_process;         /* `leaks -atExit` never ends when the program it watches makes another one */

/* An open image stays as it is when its file is cut short, overwritten, both, or replaced. In a
 * process of its own, as the wrong mapping would end it. */
static void test_changed_file(SdkBuild *b) {
    if (one_process) return;
    static const int changes[] = { CHANGE_CUT, CHANGE_CONTENT, CHANGE_CUT | CHANGE_CONTENT, CHANGE_FILE };
    for (size_t i = 0; i < sizeof(changes) / sizeof(changes[0]); i++) {
        if (!CHECK(sdk_image_write(b, image_path))) return;
        fflush(NULL);
        pid_t child = fork();
        if (child == 0) {
            Same s = {0};
            SdkImage *img = sdk_image_open(image_path, NULL, 0);
            _exit(img && change_file(changes[i]) && check_trees(b, img, &s) == 0 ? 0 : 1);
        }
        int status = -1;
        CHECK(child > 0 && waitpid(child, &status, 0) == child && status == 0);
    }
}

static void test_random(uint32_t count) {
    SdkBuild b;
    char err[256] = "";
    sdk_build_init(&b, "", "t", NULL);
    b.sdk_build = "1A1";
    SdkModuleId m = sdk_build_add_module(&b, "Random");
    Gen g = { .b = &b, .state = 0x2545f4914f6cdd1dull };
    add_random(&g, m, count);
    if (!CHECK(sdk_image_write(&b, image_path))) fprintf(stderr, "%s\n", b.error);
    SdkImage *img = sdk_image_open(image_path, err, sizeof(err));
    if (CHECK(img != NULL)) {
        Same s = {0};
        CHECK(check_trees(&b, img, &s) == 0);
        check_all_kinds(&s);
        CHECK(s.decls[0] && s.types[0] && s.pats[0] && s.stmts[0] && s.exprs[0]);
        printf("random: %u declarations, %u nodes compared\n", b.decl_count - 1, s.nodes);
    }
    sdk_image_close(img);
    test_changed_file(&b);
    sdk_build_free(&b);
}

/* ---- Long and deep trees ---- */

static char *repeated(const char *head, const char *part, uint32_t n, const char *tail) {
    size_t h = strlen(head), p = strlen(part), t = strlen(tail);
    char *s = malloc(h + p * n + t + 1);
    if (!s) exit(2);
    memcpy(s, head, h);
    for (uint32_t i = 0; i < n; i++) memcpy(s + h + p * i, part, p);
    memcpy(s + h + p * n, tail, t + 1);
    return s;
}

static bool there_and_back(const char *text, const char *want_error) {
    SdkBuild b;
    SdkMap names = {0};
    sdk_build_init(&b, "", "t", NULL);
    b.sdk_build = "1A1";
    SdkModuleId m = sdk_build_add_module(&b, "M");
    bool ok = add_source(&b, m, text, (uint32_t)strlen(text), NULL, &names);
    if (ok && want_error) {
        ok = !sdk_image_write(&b, image_path) && strstr(b.error, want_error);
    } else if (ok) {
        Same s = {0};
        SdkImage *img = sdk_image_write(&b, image_path) ? sdk_image_open(image_path, NULL, 0) : NULL;
        ok = img && check_trees(&b, img, &s) == 0;
        sdk_image_close(img);
    }
    sdk_map_free(&names);
    sdk_build_free(&b);
    return ok;
}

/* The `if` in the body of the first declaration. */
static const AstStmt *first_if(SdkImage *img) {
    const AstDecl *d = sdk_ast_with_body(img, 1);
    return d && d->as.func_decl.body_count == 1 ? d->as.func_decl.body[0] : NULL;
}

static void check_else(const char *text, bool has_else) {
    CHECK(there_and_back(text, NULL));
    SdkImage *img = sdk_image_open(image_path, NULL, 0);
    if (!CHECK(img != NULL)) return;
    const AstStmt *s = first_if(img);
    if (CHECK(s && s->kind == STMT_IF)) {
        while (s->as.if_stmt.else_if) s = s->as.if_stmt.else_if;
        CHECK((s->as.if_stmt.else_body != NULL) == has_else && s->as.if_stmt.else_count == 0);
    }
    sdk_image_close(img);
}

static void test_empty_else(void) {
    check_else("func f() { if a { } }\n", false);
    check_else("func f() { if a { } else { } }\n", true);
    check_else("func f() { if a { } else if b { } }\n", false);
    check_else("func f() { if a { } else if b { } else { } }\n", true);
}

/* Deeper than a reader may recurse, and than the parser gets. */
static void test_too_deep(void) {
    SdkBuild b;
    SdkMap names = {0};
    sdk_build_init(&b, "", "t", NULL);
    b.sdk_build = "1A1";
    if (CHECK(add_source(&b, sdk_build_add_module(&b, "M"), "let x = 0\n", 10, NULL, &names))) {
        AstExpr **init = &b.decls[1].ast->as.var_decl.bindings[0].init;
        for (int i = 0; i < 600; i++) {
            AstExpr *array = ARENA_ALLOC(&b.arena, AstExpr);
            array->kind = EXPR_ARRAY;
            array->as.array.elems = ARENA_ALLOC_N(&b.arena, AstExpr *, 1);
            array->as.array.elems[0] = *init;
            array->as.array.elem_count = 1;
            *init = array;
        }
        CHECK(!sdk_image_write(&b, image_path) && strstr(b.error, "nested too deeply"));
    }
    sdk_map_free(&names);
    sdk_build_free(&b);
}

static void test_long(void) {
    char *sum = repeated("let x = a", " + a.b", 20000, "\n");
    char *ifs = repeated("func f() { if a { }", " else if b { c() }", 5000, " }\n");
    char *opt = repeated("var x: Int", "?", 300, "\n");
    CHECK(there_and_back(sum, NULL));
    CHECK(there_and_back(ifs, NULL));
    CHECK(there_and_back(opt, NULL));
    CHECK(there_and_back("let x = 0\n", NULL));
    free(sum); free(ifs); free(opt);
}

/* ---- A small SDK: lookups ---- */

static const char swift_text[] = INTERFACE
    "infix operator + : AdditionPrecedence\n"
    "precedencegroup AdditionPrecedence { associativity: left }\n"
    "public struct Int { public init() {}\n public static func + (l: Int, r: Int) -> Int { l } }\n"
    "public protocol Equatable { static func == (l: Self, r: Self) -> Bool }\n"
    "public protocol Hashable: Equatable { var hashValue: Int { get } }\n"
    "extension Int: Hashable { public var hashValue: Int { 1 } }\n"
    "public func print(_ x: Int)\n";
static const char core_text[] = INTERFACE
    "public struct Text { public struct Storage { public struct Deep {} }\n public init(_ x: Int)\n public func bold() -> Text }\n"
    "extension Text { public func bold(_ on: Int) -> Text\n public enum Style { case plain, loud } }\n"
    "public func print(_ x: Text)\n"
    "public func hidden()\n";
static const char kit_text[] = INTERFACE
    "open class Object { public init() }\n"
    "open class View: Object { open var frame: Int\n open func layout() }\n"
    "extension Int { public func scaled() -> Int\n public func hidden() }\n";
static const char over_text[] = INTERFACE "public func bridge()\n";

typedef struct Model {
    SdkBuild b;
    SdkMap names;
    SdkForeign view, object, frame, layout, tag, alias, inline_only;
    const char *layout_symbols[SDK_SYM_KIND_COUNT], *int_symbols[SDK_SYM_KIND_COUNT];
    uint32_t swift, conc, core, ui, kit, over, chained;
    SdkParam params[2];
    SdkBuildSignature signature;
    SdkGenericParam generic_params[2];
    SdkRequirement requirements[2];
    SdkBuildGenerics generics;
    AstType subject, element, other;
    SdkDeclId attributes[2];
} Model;

static SdkDeclId named(const SdkBuild *b, const char *name, uint32_t nth) {
    for (uint32_t i = 1; i < b->decl_count; i++)
        if (strcmp(b->decls[i].name, name) == 0 && nth-- == 0) return i;
    return SDK_NONE;
}

static void re_export(SdkBuild *b, SdkModuleId m, SdkModuleId what) {
    sdk_build_push(&b->modules[m].exports, &b->modules[m].export_count, &b->modules[m].export_cap, what);
}

static void import(SdkBuild *b, SdkModuleId m, SdkModuleId what) {
    SdkBuildModule *bm = &b->modules[m];
    sdk_build_push(&bm->swift_imports, &bm->swift_import_count, &bm->swift_import_cap, what);
}

static void conform(SdkBuild *b, const char *type, const char *protocol, SdkDeclId decl, SdkConformance c) {
    c.nominal = named(b, type, 0);
    c.protocol = named(b, protocol, 0);
    c.decl = decl;
    sdk_build_add_conformance(b, &c);
}

static void make_modules(Model *m) {
    SdkBuild *b = &m->b;
    m->swift = sdk_build_add_module(b, "Swift");
    m->conc = sdk_build_add_module(b, "_Concurrency");
    m->ui = sdk_build_add_module(b, "UI");
    m->core = sdk_build_add_module(b, "UICore");
    m->kit = sdk_build_add_module(b, "Kit");
    m->over = sdk_build_add_module(b, "_Kit_UI");
    m->chained = sdk_build_add_module(b, "_Kit_UI_More");
    re_export(b, m->ui, m->core);
    re_export(b, m->core, m->ui);                       /* a cycle */
    import(b, m->ui, m->swift);
    import(b, m->ui, m->kit);
    import(b, m->ui, m->core);
    b->modules[m->ui].info = (SdkModule){ .name = "UI", .abi_name = "UIx", .link_name = "UILink",
        .install_name = "/System/UI", .is_framework = true, .flags = SDK_MOD_SWIFT | SDK_MOD_RESILIENT };
    b->modules[m->ui].links = "framework:UILink,library:swiftUI,library:z,library:form:part,framework:Core:as:Kit";
    b->modules[m->ui].forced_link = "swiftUI";
    b->modules[m->over].info.flags = b->modules[m->chained].info.flags = SDK_MOD_SWIFT | SDK_MOD_OVERLAY;
    b->modules[m->over].overlay_a = "Kit";
    b->modules[m->over].overlay_b = "UICore";
    b->modules[m->chained].overlay_a = "_Kit_UI";       /* listed so that one pass is not enough */
    b->modules[m->chained].overlay_b = "UI";
}

static void make_facts(Model *m) {
    SdkBuild *b = &m->b;
    SdkDeclId view = named(b, "View", 0), layout = named(b, "layout", 0), number = named(b, "Int", 0);
    m->view = (SdkForeign){ .kind = SDK_FOREIGN_OBJC_CLASS, .c_name = "KTView", .size = 8, .align = 8 };
    m->object = (SdkForeign){ .kind = SDK_FOREIGN_OBJC_CLASS, .c_name = "KTObject" };
    m->frame = (SdkForeign){ .kind = SDK_FOREIGN_OBJC_PROPERTY, .selector = "frame", .setter = "setFrame:",
                             .encoding = "q16@0:8", .setter_encoding = "v24@0:8q16" };
    m->layout = (SdkForeign){ .kind = SDK_FOREIGN_OBJC_METHOD, .flags = SDK_FOREIGN_RETAINED | SDK_FOREIGN_FACTORY,
        .c_name = "c", .selector = "layout", .encoding = "e", .c_type = "void", .offset = 3, .bits = 4,
        .int_value = INT64_MIN, .float_value = -0.5, .str_value = "text", .value_kind = 3, .error_param = 6,
        .handler_param = 7, .size = 8, .align = 4 };
    m->tag = (SdkForeign){ .kind = SDK_FOREIGN_STRUCT, .c_name = "struct CRect" };
    m->alias = (SdkForeign){ .kind = SDK_FOREIGN_TYPEDEF, .c_name = "CRect" };
    m->inline_only = (SdkForeign){ .kind = SDK_FOREIGN_FUNCTION, .flags = SDK_FOREIGN_INLINE_ONLY, .c_name = "CMake",
                                   .c_body = "{ return a + b; }", .c_params = "a,b" };
    b->decls[number].foreign = &m->tag;
    b->decls[named(b, "Text", 0)].foreign = &m->alias;
    b->decls[named(b, "bold", 1)].foreign = &m->inline_only;
    b->decls[view].foreign = &m->view;
    b->decls[view].superclass = named(b, "Object", 0);
    b->decls[view].flags |= SDK_DECL_FROM_CLANG;
    b->decls[named(b, "Object", 0)].foreign = &m->object;
    b->decls[named(b, "frame", 0)].foreign = &m->frame;
    b->decls[layout].foreign = &m->layout;
    m->layout_symbols[SDK_SYM_ENTITY] = "_$s3Kit4ViewC6layoutyyF";
    m->layout_symbols[SDK_SYM_VALUE_WITNESSES] = "_last";
    b->decls[layout].symbols = m->layout_symbols;
    b->decls[layout].mangled = "$s3Kit4ViewC6layoutyyF";
    b->decls[layout].introduced = 17u << 16;
    b->decls[layout].deprecated = 18u << 16 | 2u << 8;
    m->int_symbols[SDK_SYM_METADATA] = "_$sSiN";
    b->decls[number].symbols = m->int_symbols;
    b->decls[number].mangled = "$sSi";
    b->decls[named(b, "hidden", 0)].flags |= SDK_DECL_SPI;
}

static void make_signatures(Model *m) {
    SdkBuild *b = &m->b;
    SdkDeclId text = named(b, "Text", 0), number = named(b, "Int", 0), bold = named(b, "bold", 1);
    m->params[0] = (SdkParam){ .label = "on", .nominal = number, .builder = text, .optionals = 2,
        .flags = SDK_PARAM_HAS_DEFAULT | SDK_PARAM_SELF, .default_symbol = "_default" };
    m->params[1] = (SdkParam){ .flags = SDK_PARAM_FUNCTION | SDK_PARAM_ESCAPING, .function_params = 255 };
    m->signature = (SdkBuildSignature){ m->params, 2, { .label = "", .nominal = text } };
    m->generic_params[0] = (SdkGenericParam){ .name = "T", .depth = 0, .index = 1 };
    m->generic_params[1] = (SdkGenericParam){ .name = "U", .depth = 1, .index = 65535, .is_pack = true };
    m->subject = (AstType){ .kind = TYPE_NAMED, .as.named.name.name = sv_from_cstr("T") };
    m->element = (AstType){ .kind = TYPE_NAMED, .as.named = { .base = &m->subject, .name.name = sv_from_cstr("Element") } };
    m->other = (AstType){ .kind = TYPE_NAMED, .as.named.name.name = sv_from_cstr("Int") };
    sdk_build_set_type(b, &m->other, number);
    m->requirements[0] = (SdkRequirement){ SDK_REQ_CONFORMS, &m->subject, NULL, named(b, "Hashable", 0), "_$sTn" };
    m->requirements[1] = (SdkRequirement){ SDK_REQ_SAME_TYPE, &m->element, &m->other, SDK_NONE, NULL };
    m->generics = (SdkBuildGenerics){ m->generic_params, 2, m->requirements, 2 };
    m->attributes[0] = text;
    m->attributes[1] = number;
    b->decls[bold].signature = &m->signature;
    b->decls[bold].generics = b->decls[text].generics = b->decls[number].generics = &m->generics;
    b->decls[bold].attribute_types = (SdkIds){ m->attributes, 2 };
    b->decls[bold].alias_target = number;
    b->decls[bold].back_deployed_before = 26u << 16 | 1u << 8;
    b->decls[number].flags |= SDK_DECL_GENERICS_UNKNOWN;
}

enum { MANY = 100 };
static const char *many_name(int i) {                  /* not in order, and most share their start */
    static char names[MANY][32];
    snprintf(names[i], sizeof(names[i]), "_$s4Kit%s%dV", i % 3 ? "Many" : "", (i * 37) % MANY);
    return names[i];
}

static void make_exports(Model *m) {
    SdkBuild *b = &m->b;
    for (int i = 0; i < MANY; i++) sdk_build_add_export(b, sv_from_cstr(many_name(i)), m->kit);
    sdk_build_add_export(b, sv_from_cstr("_both"), m->kit);
    sdk_build_add_export(b, sv_from_cstr("_both"), m->core);
    sdk_build_add_export(b, sv_from_cstr("_both"), m->core);
    sdk_build_add_export(b, sv_from_cstr("_$s3Kit4ViewC6layoutyyF"), m->kit);
    sdk_build_add_export(b, sv_from_cstr("_$sSiSHsMc"), m->swift);
    b->modules[m->kit].info.flags |= SDK_MOD_EXPORTS;
}

static bool make_model(Model *m) {

    memset(m, 0, sizeof(*m));
    SdkBuild *b = &m->b;
    sdk_build_init(b, "", "arm64-apple-ios27.3-simulator", NULL);
    b->sdk_build = "24C60";
    make_modules(m);
    /* The last module goes first, so that the order of ids is not the order of modules. */
    if (!add_source(b, m->swift, swift_text, sizeof(swift_text) - 1, NULL, &m->names) ||
        !add_source(b, m->kit, kit_text, sizeof(kit_text) - 1, NULL, &m->names) ||
        !add_source(b, m->core, core_text, sizeof(core_text) - 1, NULL, &m->names) ||
        !add_source(b, m->over, over_text, sizeof(over_text) - 1, NULL, &m->names)) return false;
    make_facts(m);
    make_signatures(m);
    SdkDeclId ext = b->modules[m->swift].decls[5];
    conform(b, "Int", "Hashable", ext, (SdkConformance){ .witness_table = "_$sSiSHsWP", .descriptor = "_$sSiSHsMc" });
    conform(b, "Hashable", "Equatable", named(b, "Hashable", 0), (SdkConformance){0});
    conform(b, "View", "Equatable", named(b, "View", 0), (SdkConformance){ .is_unavailable = true });
    conform(b, "View", "Equatable", named(b, "View", 0), (SdkConformance){ .is_conditional = true, .witness_table = "w" });
    conform(b, "Int", "Equatable", ext, (SdkConformance){ .is_implied = true });
    SdkBuildDecl *layout = &b->decls[named(b, "layout", 0)];
    layout->flags |= SDK_DECL_MODE_NAME;
    layout->name_6 = "__layout";
    layout->full_name_6 = "__layout()";
    mark_types(b, &m->names);
    make_exports(m);
    return true;
}

static void free_model(Model *m) {
    sdk_map_free(&m->names);
    sdk_build_free(&m->b);
}

static bool ids_are(SdkIds got, const SdkDeclId *want, uint32_t n) {
    if (got.count == n && (n == 0 || memcmp(got.ids, want, n * sizeof(*want)) == 0)) return true;
    fprintf(stderr, "  got %u ids:", got.count);
    for (uint32_t i = 0; i < got.count; i++) fprintf(stderr, " %u", got.ids[i]);
    fprintf(stderr, ", want %u:", n);
    for (uint32_t i = 0; i < n; i++) fprintf(stderr, " %u", want[i]);
    fprintf(stderr, "\n");
    return false;
}
#define IDS(got, ...) CHECK(ids_are(got, (const SdkDeclId[]){ __VA_ARGS__ }, \
                                    sizeof((const SdkDeclId[]){ __VA_ARGS__ }) / sizeof(SdkDeclId)))
#define SV(text) sv_from_cstr(text)

static void test_modules(const Model *m, SdkImage *img) {
    SdkModule mod;
    CHECK(sdk_module_count(img) == 7);
    CHECK(sdk_find_module(img, SV("UI")) == m->ui && sdk_find_module(img, SV("Nope")) == SDK_NONE);
    CHECK(!sdk_module(img, 0, &mod) && !sdk_module(img, 8, &mod));
    CHECK(sdk_module(img, m->ui, &mod));
    CHECK(!strcmp(mod.name, "UI") && !strcmp(mod.abi_name, "UIx") && !strcmp(mod.link_name, "UILink"));
    CHECK(!strcmp(mod.install_name, "/System/UI") && mod.is_framework);
    CHECK(mod.flags == (SDK_MOD_SWIFT | SDK_MOD_RESILIENT) && mod.decls.count == 0);
    const SdkLink links[] = { { "UILink", SDK_LINK_FRAMEWORK, 0 }, { "swiftUI", SDK_LINK_FORCED, 0 }, { "z", 0, 0 },
                              { "form", SDK_LINK_PART, 0 }, { "Core", SDK_LINK_FRAMEWORK, m->kit } };
    SdkLink link;
    CHECK(mod.link_count == 5 && !sdk_module_link(img, m->ui, 5, &link) && !sdk_module_link(img, 8, 0, &link));
    for (uint32_t i = 0; i < 5; i++)
        CHECK(sdk_module_link(img, m->ui, i, &link) && !strcmp(link.name, links[i].name) &&
              link.flags == links[i].flags && link.through == links[i].through);
    CHECK(!sdk_module_link(img, m->kit, 0, &link));
    IDS(mod.exports, m->core);
    IDS(mod.imports, m->swift, m->kit, m->core);
    CHECK(sdk_module(img, m->swift, &mod) && mod.exports.count == 0 && mod.imports.count == 0 && mod.decls.count == 7);
    CHECK(ids_are(mod.decls, m->b.modules[m->swift].decls, m->b.modules[m->swift].decl_count));
}

static void test_scopes(const Model *m, SdkImage *img) {
    SdkScope *s = sdk_scope_create(img, NULL, 0);
    CHECK(sdk_scope_has(s, m->swift) && sdk_scope_has(s, m->conc) && !sdk_scope_has(s, m->core));
    CHECK(!sdk_scope_has(s, 0) && !sdk_scope_has(s, 99));
    sdk_scope_free(s);
    s = sdk_scope_create(img, &m->ui, 1);
    CHECK(sdk_scope_has(s, m->ui) && sdk_scope_has(s, m->core) && !sdk_scope_has(s, m->over));
    sdk_scope_free(s);
    s = sdk_scope_create(img, (const SdkModuleId[]){ m->ui, m->kit, 77 }, 3);
    CHECK(sdk_scope_has(s, m->over) && sdk_scope_has(s, m->chained));
    sdk_scope_free(s);
    s = sdk_scope_create(img, &m->kit, 1);
    CHECK(sdk_scope_has(s, m->kit) && !sdk_scope_has(s, m->over) && !sdk_scope_has(s, m->chained));
    sdk_scope_free(s);
}

static void test_lookups(const Model *m, SdkImage *img) {
    const SdkBuild *b = &m->b;
    SdkDeclId text = named(b, "Text", 0), number = named(b, "Int", 0);
    CHECK(b->decls[named(b, "print", 0)].module == m->swift);
    IDS(sdk_lookup(img, SV("print")), named(b, "print", 0), named(b, "print", 1));
    IDS(sdk_lookup_in(img, m->core, SV("print")), named(b, "print", 1));
    CHECK(sdk_lookup(img, SV("bold")).count == 0 && sdk_lookup(img, SV("")).count == 0);
    /* `hidden` in Kit is SPI, the one in UICore is not. */
    CHECK(b->decls[named(b, "hidden", 0)].module == m->kit);
    CHECK(sdk_members_anywhere(img, SV("hidden")).count == 0 && sdk_lookup(img, SV("hidden")).count == 1);
    IDS(sdk_members(img, text, SV("bold")), named(b, "bold", 0), named(b, "bold", 1));
    IDS(sdk_members(img, number, SV("scaled")), named(b, "scaled", 0));
    IDS(sdk_members(img, number, SV("hashValue")), named(b, "hashValue", 1));
    IDS(sdk_members_anywhere(img, SV("hashValue")), named(b, "hashValue", 0), named(b, "hashValue", 1));
    IDS(sdk_members(img, named(b, "Style", 0), SV("loud")), named(b, "loud", 0));
    CHECK(sdk_members(img, 0, SV("bold")).count == 0 && sdk_members(img, 9999, SV("bold")).count == 0);
    CHECK(sdk_extensions(img, number).count == 2 && sdk_extensions(img, text).count == 1);
    CHECK(sdk_find_nominal(img, SV("UI"), SV("Text")) == text);
    CHECK(sdk_find_nominal(img, SV("UI"), SV("Text.Storage.Deep")) == named(b, "Deep", 0));
    CHECK(sdk_find_nominal(img, SV("UICore"), SV("Text.Style")) == named(b, "Style", 0));
    CHECK(sdk_find_nominal(img, SV("Kit"), SV("Text")) == SDK_NONE);
    CHECK(sdk_find_nominal(img, SV("UI"), SV("Text.Nope")) == SDK_NONE);
    CHECK(sdk_find_nominal(img, SV("UI"), SV("print")) == SDK_NONE);
    CHECK(sdk_superclass(img, named(b, "View", 0)) == named(b, "Object", 0));
    CHECK(sdk_superclass(img, named(b, "Object", 0)) == SDK_NONE);
    IDS(sdk_operators(img), 1, 2);
}

static void test_decls(const Model *m, SdkImage *img) {
    const SdkBuild *b = &m->b;
    SdkDecl d;
    CHECK(!sdk_decl(img, 0, &d) && !sdk_decl(img, b->decl_count, &d) && !sdk_ast(img, 0) && !sdk_ast(img, b->decl_count));
    for (uint32_t i = 1; i < b->decl_count; i++) {
        const SdkBuildDecl *w = &b->decls[i];
        bool ok = sdk_decl(img, i, &d) && d.kind == w->kind && !strcmp(d.name, w->name) &&
                  !strcmp(d.full_name, w->full_name) && d.module == w->module && d.parent == w->parent &&
                  d.nominal == w->nominal && d.flags == w->flags && d.mods == w->mods &&
                  d.introduced == w->introduced && d.deprecated == w->deprecated &&
                  d.back_deployed_before == w->back_deployed_before &&
                  ids_are(d.members, w->members, w->member_count);
        CHECK(ok);
    }
    CHECK(sdk_ast_with_body(img, named(b, "bold", 0)) == NULL);
    CHECK(sdk_ast_with_body(img, named(b, "hashValue", 1)) != NULL);
    AstDecl own = {0};
    AstType own_type = {0};
    CHECK(sdk_decl_of_ast(img, &own) == SDK_NONE && sdk_decl_of_ast(img, NULL) == SDK_NONE);
    CHECK(sdk_type_decl(img, &own_type) == SDK_NONE && sdk_type_decl(img, NULL) == SDK_NONE);
    CHECK(!sdk_type_in_image(img, &own_type) && !sdk_type_in_image(img, NULL));
    const AstDecl *print = sdk_ast(img, named(b, "print", 1));
    CHECK(sdk_type_in_image(img, print->as.func_decl.params[0].type));
    CHECK(sdk_type_decl(img, print->as.func_decl.params[0].type) == named(b, "Text", 0));
    Same s = {0};
    CHECK(check_trees((SdkBuild *)(uintptr_t)b, img, &s) == 0);
}

static void test_signatures(const Model *m, SdkImage *img) {
    const SdkBuild *b = &m->b;
    SdkDeclId text = named(b, "Text", 0), number = named(b, "Int", 0), bold = named(b, "bold", 1);
    SdkSignature s, again;
    CHECK(!sdk_signature(img, 0, &s) && !sdk_signature(img, text, &s));
    if (!CHECK(sdk_signature(img, bold, &s) && s.param_count == 2)) return;
    CHECK(sdk_signature(img, bold, &again) && again.params == s.params);
    CHECK(s.result.nominal == text && !strcmp(s.result.label, "") && !s.result.default_symbol);
    CHECK(!strcmp(s.params[0].label, "on") && s.params[0].nominal == number && s.params[0].builder == text);
    CHECK(s.params[0].flags == m->params[0].flags && s.params[0].optionals == 2 && s.params[0].function_params == 0);
    CHECK(s.params[0].default_symbol && !strcmp(s.params[0].default_symbol, "_default"));
    CHECK(s.params[1].flags == m->params[1].flags && s.params[1].function_params == 255 && !s.params[1].default_symbol);
    CHECK(!strcmp(s.params[1].label, "") && s.params[1].nominal == SDK_NONE);
    IDS(sdk_attribute_types(img, bold), text, number);
    CHECK(sdk_attribute_types(img, text).count == 0);
    CHECK(sdk_alias_target(img, bold) == number && sdk_alias_target(img, text) == SDK_NONE);
    IDS(sdk_operator_functions(img, SV("+")), named(b, "+", 1));
    IDS(sdk_operator_functions(img, SV("==")), named(b, "==", 0));
    CHECK(sdk_operator_functions(img, SV("print")).count == 0);
}

static void test_generics(const Model *m, SdkImage *img) {
    const SdkBuild *b = &m->b;
    SdkDeclId text = named(b, "Text", 0), number = named(b, "Int", 0);
    SdkGenerics g, again;
    CHECK(!sdk_generics(img, 0, &g) && !sdk_generics(img, number, &g) && !sdk_generics(img, named(b, "View", 0), &g));
    if (!CHECK(sdk_generics(img, text, &g) && g.param_count == 2 && g.requirement_count == 2)) return;
    CHECK(sdk_generics(img, text, &again) && again.requirements == g.requirements);
    CHECK(!strcmp(g.params[0].name, "T") && g.params[0].index == 1 && !g.params[0].is_pack);
    CHECK(!strcmp(g.params[1].name, "U") && g.params[1].depth == 1 && g.params[1].index == 65535 && g.params[1].is_pack);
    CHECK(g.requirements[0].kind == SDK_REQ_CONFORMS && g.requirements[0].decl == named(b, "Hashable", 0));
    CHECK(g.requirements[1].kind == SDK_REQ_SAME_TYPE && g.requirements[1].decl == SDK_NONE && !g.requirements[0].other);
    const char *symbol = g.requirements[0].symbol;
    CHECK(symbol && !strcmp(symbol, "_$sTn") && !g.requirements[1].symbol);
    Same s = {0};
    CHECK(same_type(&s, &m->subject, g.requirements[0].subject) && same_type(&s, &m->element, g.requirements[1].subject));
    CHECK(same_type(&s, &m->other, g.requirements[1].other));
    CHECK(sdk_type_decl(img, g.requirements[1].other) == number && !sdk_type_decl(img, g.requirements[1].subject));
    CHECK(sdk_type_in_image(img, g.requirements[1].subject));
}

static void test_transitive(const Model *m, SdkImage *img) {
    const SdkBuild *b = &m->b;
    SdkDeclId hash = named(b, "Hashable", 0), eq = named(b, "Equatable", 0), object = named(b, "Object", 0);
    IDS(sdk_all_protocols(img, named(b, "Int", 0)), hash, eq);
    IDS(sdk_all_protocols(img, hash), eq);
    CHECK(sdk_all_protocols(img, eq).count == 0);
    IDS(sdk_superclasses(img, named(b, "View", 0)), object);
    CHECK(sdk_superclasses(img, object).count == 0);
}

static void test_conformances(const Model *m, SdkImage *img) {
    const SdkBuild *b = &m->b;
    SdkDeclId number = named(b, "Int", 0), hash = named(b, "Hashable", 0), eq = named(b, "Equatable", 0);
    SdkDeclId view = named(b, "View", 0);
    SdkConformance c;
    CHECK(sdk_conformance_count(img, number) == 2 && sdk_conformance_count(img, eq) == 0);
    CHECK(sdk_conformance_at(img, number, 0, &c) && c.protocol == hash && !strcmp(c.witness_table, "_$sSiSHsWP") &&
          !strcmp(c.descriptor, "_$sSiSHsMc") && !c.is_implied && !c.is_conditional && !c.is_unavailable);
    CHECK(sdk_conformance_at(img, number, 1, &c) && c.protocol == eq && c.is_implied && !strcmp(c.witness_table, ""));
    CHECK(!sdk_conformance_at(img, number, 2, &c));
    CHECK(sdk_find_conformance(img, view, eq, &c) && c.is_conditional && !c.is_unavailable && c.nominal == view);
    CHECK(sdk_find_conformance(img, hash, eq, &c) && c.decl == hash);
    CHECK(!sdk_find_conformance(img, view, hash, &c) && !sdk_find_conformance(img, 0, 0, &c));
    IDS(sdk_conforming_types(img, eq), number, view);
    CHECK(sdk_conforming_types(img, number).count == 0);
}

static void test_symbols(const Model *m, SdkImage *img) {
    const SdkBuild *b = &m->b;
    SdkDeclId layout = named(b, "layout", 0), view = named(b, "View", 0), frame = named(b, "frame", 0);
    SdkForeign f;
    CHECK(!strcmp(sdk_symbol(img, layout, SDK_SYM_ENTITY), "_$s3Kit4ViewC6layoutyyF"));
    CHECK(!strcmp(sdk_symbol(img, layout, SDK_SYM_VALUE_WITNESSES), "_last"));
    CHECK(!sdk_symbol(img, layout, SDK_SYM_GETTER) && !sdk_symbol(img, view, SDK_SYM_ENTITY));
    CHECK(!strcmp(sdk_mangled(img, layout), "$s3Kit4ViewC6layoutyyF") && !sdk_mangled(img, view));
    CHECK(sdk_decl_by_mangled(img, SV("$sSi")) == named(b, "Int", 0) && !sdk_decl_by_mangled(img, SV("$sSa")));
    CHECK(sdk_objc_class(img, SV("KTView")) == view && !sdk_objc_class(img, SV("View")));
    IDS(sdk_by_selector(img, SV("setFrame:")), frame);
    IDS(sdk_by_selector(img, SV("frame")), frame);
    IDS(sdk_by_c_name(img, SV("CRect")), named(b, "Int", 0), named(b, "Text", 0));
    IDS(sdk_by_c_name(img, SV("CMake")), named(b, "bold", 1));
    IDS(sdk_by_c_name(img, SV("KTView")), view);
    CHECK(sdk_by_c_name(img, SV("c")).count == 0 && sdk_by_c_name(img, SV("struct CRect")).count == 0);
    CHECK(!sdk_foreign(img, named(b, "Hashable", 0), &f));
    CHECK(sdk_foreign(img, named(b, "bold", 1), &f) && f.c_body && !strcmp(f.c_body, "{ return a + b; }"));
    CHECK(!strcmp(f.c_params, "a,b") && sdk_foreign(img, view, &f) && !f.c_body);
    CHECK(sdk_foreign(img, layout, &f) && f.kind == SDK_FOREIGN_OBJC_METHOD && f.flags == m->layout.flags);
    CHECK(!strcmp(f.c_name, "c") && !strcmp(f.selector, "layout") && !strcmp(f.setter, "") && !strcmp(f.encoding, "e"));
    CHECK(!strcmp(f.c_type, "void") && f.size == 8 && f.align == 4 && f.offset == 3 && f.bits == 4);
    CHECK(f.int_value == INT64_MIN && f.float_value == -0.5 && !strcmp(f.str_value, "text") && f.value_kind == 3);
    CHECK(f.error_param == 6 && f.handler_param == 7);
    CHECK(sdk_foreign(img, frame, &f) && !strcmp(f.setter, "setFrame:") && !strcmp(f.setter_encoding, "v24@0:8q16"));
}

/* Every name is found; one that is shorter, longer or has another byte is not. */
static void test_exports(const Model *m, SdkImage *img) {
    SdkExport e;
    SdkModule mod;
    for (int i = 0; i < MANY; i++) {
        char other[40];
        const char *name = many_name(i);
        const size_t len = strlen(name);
        if (!CHECK(sdk_export(img, SV(name), &e) == SDK_EXPORT_YES)) fprintf(stderr, "  %s\n", name);
        CHECK(!e.is_version_known && e.modules.count == 1 && e.modules.ids[0] == m->kit);
        CHECK(sdk_export(img, sv_make(name, len - 1), &e) == SDK_EXPORT_NO);
        snprintf(other, sizeof(other), "%s_", name);
        CHECK(sdk_export(img, SV(other), &e) == SDK_EXPORT_NO);
        for (size_t k = 0; k < len; k++) {
            snprintf(other, sizeof(other), "%s", name);
            other[k] = '~';
            CHECK(sdk_export(img, SV(other), &e) == SDK_EXPORT_NO);
        }
    }
    CHECK(sdk_export(img, SV("_both"), &e) == SDK_EXPORT_YES);
    IDS(e.modules, m->core, m->kit);
    CHECK(sdk_export(img, SV("_$s3Kit4ViewC6layoutyyF"), &e) == SDK_EXPORT_YES);
    CHECK(e.is_version_known && e.introduced == 17u << 16);
    CHECK(sdk_export(img, SV("_$sSiSHsMc"), &e) == SDK_EXPORT_YES && e.is_version_known && e.introduced == 0);
    CHECK(sdk_export(img, SV(""), &e) == SDK_EXPORT_NO && sdk_export(img, SV("_$sSiSHsWP"), &e) == SDK_EXPORT_NO);
    CHECK(sdk_module(img, m->kit, &mod) && (mod.flags & SDK_MOD_EXPORTS));
    CHECK(sdk_module(img, m->core, &mod) && !(mod.flags & SDK_MOD_EXPORTS));
}

/* ---- The SDK an image belongs to ---- */

static void write_text(const char *path, const void *text, size_t len) {
    FILE *f = fopen(path, "wb");
    if (!CHECK(f != NULL)) return;
    CHECK(fwrite(text, 1, len, f) == len);
    CHECK(fclose(f) == 0);
}

static void remove_tree(const char *base, const char *const *parts, int n) {
    char path[2048];
    for (int i = n; i > 0; i--) {
        size_t at = (size_t)snprintf(path, sizeof(path), "%s", base);
        for (int k = 0; k < i; k++) at += (size_t)snprintf(path + at, sizeof(path) - at, "/%s", parts[k]);
        if (i == n) { strcat(path, "/SystemVersion.plist"); unlink(path); *strrchr(path, '/') = 0; }
        rmdir(path);
    }
}

static bool matches_text(const SdkImage *img, const char *sdk, const char *plist, const char *text, char *err, size_t cap) {
    write_text(plist, text, strlen(text));
    err[0] = 0;
    return sdk_image_matches(img, sdk, err, cap);
}

#define PLIST(key, build) "<?xml version=\"1.0\"?>\n<plist version=\"1.0\">\n<dict>\n\t<key>BuildID</key>\n" \
    "\t<string>3AC7</string>\n\t<key>" key "</key>\n\t<string>" build "</string>\n</dict>\n</plist>\n"

static void test_sdk_build(SdkImage *img) {
    static const char *const parts[] = { "Test.sdk", "System", "Library", "CoreServices" };
    char sdk[1100], path[1400], err[512] = "";
    snprintf(sdk, sizeof(sdk), "%s/Test.sdk", dir);
    CHECK(!strcmp(sdk_image_sdk_build(img), "24C60") && !strcmp(sdk_image_target(img), "arm64-apple-ios27.3-simulator"));
    CHECK(!sdk_image_matches(img, sdk, err, sizeof(err)) && strstr(err, "24C60") && strstr(err, "cannot be read"));
    size_t at = (size_t)snprintf(path, sizeof(path), "%s", dir);
    for (int i = 0; i < 4; i++) {
        at += (size_t)snprintf(path + at, sizeof(path) - at, "/%s", parts[i]);
        CHECK(mkdir(path, 0755) == 0);
    }
    snprintf(path + at, sizeof(path) - at, "/SystemVersion.plist");
    CHECK(matches_text(img, sdk, path, PLIST("ProductBuildVersion", "24C60"), err, sizeof(err)) && !err[0]);
    CHECK(!matches_text(img, sdk, path, PLIST("ProductBuildVersion", "24C61"), err, sizeof(err)));
    CHECK(strstr(err, "24C60") && strstr(err, "24C61"));
    CHECK(!matches_text(img, sdk, path, PLIST("ProductBuildVersion", "24C6"), err, sizeof(err)));
    CHECK(!matches_text(img, sdk, path, PLIST("ProductVersion", "24C60"), err, sizeof(err)) && strstr(err, "24C60"));
    CHECK(!matches_text(img, sdk, path, "bplist00", err, sizeof(err)) && strstr(err, "binary"));
    CHECK(!matches_text(img, sdk, path, "", err, sizeof(err)));
    CHECK(!sdk_image_matches(img, sdk, NULL, 0));
    remove_tree(dir, parts, 4);
}

static void test_refusals(Model *m) {
    char other[1100];
    snprintf(other, sizeof(other), "%s/none.img", dir);
    const char *build = m->b.sdk_build;
    m->b.sdk_build = NULL;
    CHECK(!sdk_image_write(&m->b, other) && strstr(m->b.error, "build number") && access(other, F_OK) != 0);
    m->b.sdk_build = "";
    CHECK(!sdk_image_write(&m->b, other) && access(other, F_OK) != 0);
    m->b.sdk_build = build;
    AstDecl *ast = m->b.decls[3].ast;
    m->b.decls[3].ast = NULL;
    CHECK(!sdk_image_write(&m->b, other) && strstr(m->b.error, "no tree"));
    AstDecl bad = { .kind = (AstDeclKind)99 };
    m->b.decls[3].ast = &bad;
    CHECK(!sdk_image_write(&m->b, other) && strstr(m->b.error, "unknown kind"));
    m->b.decls[3].ast = ast;
    m->b.decls[3].parent = 5000;
    CHECK(!sdk_image_write(&m->b, other) && strstr(m->b.error, "does not exist"));
    m->b.decls[3].parent = SDK_NONE;
}

/* ---- Damaged files ---- */

static uint64_t used;           /* keeps every result alive */

static void use_ids(const SdkImage *img, SdkIds l) {
    for (uint32_t i = 0; i < l.count; i++) used += l.ids[i];
    (void)img;
}

static void use_module(SdkImage *img, SdkModuleId id) {
    SdkModule m;
    if (!sdk_module(img, id, &m)) return;
    SdkLink link;
    for (uint32_t i = 0; sdk_module_link(img, id, i, &link); i++) used += strlen(link.name) + link.flags + link.through;
    used += strlen(m.name) + strlen(m.abi_name) + strlen(m.link_name) + strlen(m.install_name) + m.flags;
    use_ids(img, m.exports);
    use_ids(img, m.imports);
    use_ids(img, m.decls);
    used += sdk_find_module(img, sv_from_cstr(m.name));
    used += sdk_find_nominal(img, sv_from_cstr(m.name), SV("Text.Storage"));
    used += sdk_find_nominal_in_mode(img, sv_from_cstr(m.name), SV("Text.Storage"), 6);
    SdkScope *s = sdk_scope_create(img, &id, 1);
    for (uint32_t i = 0; i <= sdk_module_count(img); i++) used += sdk_scope_has(s, i);
    sdk_scope_free(s);
}

static void use_symbols(const SdkImage *img, SdkDeclId id) {
    SdkForeign f;
    for (int k = 0; k < SDK_SYM_KIND_COUNT; k++) {
        const char *y = sdk_symbol(img, id, (SdkSymbolKind)k);
        if (y) used += strlen(y);
    }
    const char *mangled = sdk_mangled(img, id);
    if (mangled) used += sdk_decl_by_mangled(img, sv_from_cstr(mangled));
    if (!sdk_foreign(img, id, &f)) return;
    used += strlen(f.encoding) + strlen(f.setter_encoding) + strlen(f.c_type) + strlen(f.str_value) + f.flags;
    used += strlen(f.c_params) + (f.c_body ? strlen(f.c_body) : 0);
    use_ids(img, sdk_by_c_name(img, sv_from_cstr(f.c_name)));
    used += sdk_objc_class(img, sv_from_cstr(f.c_name));
    use_ids(img, sdk_by_selector(img, sv_from_cstr(f.selector)));
    use_ids(img, sdk_by_selector(img, sv_from_cstr(f.setter)));
}

static void use_signature(SdkImage *img, SdkDeclId id) {
    SdkSignature s;
    SdkGenerics g;
    if (sdk_signature(img, id, &s))
        for (uint32_t i = 0; i < s.param_count; i++)
            used += strlen(s.params[i].label) + (s.params[i].default_symbol ? strlen(s.params[i].default_symbol) : 0);
    use_ids(img, sdk_attribute_types(img, id));
    use_ids(img, sdk_all_protocols(img, id));
    use_ids(img, sdk_superclasses(img, id));
    used += sdk_alias_target(img, id);
    if (!sdk_generics(img, id, &g)) return;
    for (uint32_t i = 0; i < g.param_count; i++) used += strlen(g.params[i].name);
    for (uint32_t i = 0; i < g.requirement_count; i++) {
        Same same = { .img = img };
        used += same_type(&same, g.requirements[i].subject, g.requirements[i].subject);
        used += g.requirements[i].symbol ? strlen(g.requirements[i].symbol) : 0;
        used += same_type(&same, g.requirements[i].other, g.requirements[i].other);
    }
}

static void use_decl(SdkImage *img, SdkDeclId id) {
    SdkDecl d;
    if (sdk_decl(img, id, &d)) {
        StrView name = sv_from_cstr(d.name);
        used += strlen(d.full_name) + d.flags + d.mods;
        const char *name_6 = sdk_name_in_mode(img, id, 6), *full_name_6 = sdk_full_name_in_mode(img, id, 6);
        used += (name_6 ? strlen(name_6) : 0) + (full_name_6 ? strlen(full_name_6) : 0);
        use_ids(img, d.members);
        use_ids(img, sdk_lookup(img, name));
        use_ids(img, sdk_lookup_in(img, d.module, name));
        use_ids(img, sdk_members(img, d.nominal, name));
        use_ids(img, sdk_members_anywhere(img, name));
        use_ids(img, sdk_operator_functions(img, name));
    }
    use_ids(img, sdk_extensions(img, id));
    use_ids(img, sdk_conforming_types(img, id));
    used += sdk_superclass(img, id);
    for (uint32_t i = 0, n = sdk_conformance_count(img, id); i < n; i++) {
        SdkConformance c;
        if (!sdk_conformance_at(img, id, i, &c)) continue;
        used += strlen(c.witness_table) + strlen(c.descriptor);
        used += sdk_find_conformance(img, c.nominal, c.protocol, &c);
    }
    use_symbols(img, id);
    use_signature(img, id);
    const AstDecl *trees[] = { sdk_ast(img, id), sdk_ast_with_body(img, id) };
    for (int i = 0; i < 2; i++) {
        Same s = { .img = img };
        if (trees[i]) used += same_decl(&s, trees[i], trees[i]) + sdk_decl_of_ast(img, trees[i]);
    }
}

/* The whole interface. True when the file opened. */
static bool use_image(const char *path) {
    char err[256] = "";
    SdkImage *img = sdk_image_open(path, err, sizeof(err));
    if (!img) return CHECK(err[0] != 0), false;
    used += strlen(sdk_image_target(img)) + strlen(sdk_image_sdk_build(img));
    used += sdk_image_matches(img, dir, err, sizeof(err));
    for (uint32_t i = 0; i <= sdk_module_count(img) + 1; i++) use_module(img, i);
    for (uint32_t i = 0; i <= sdk_decl_count(img) + 1; i++) use_decl(img, i);
    use_ids(img, sdk_operators(img));
    sdk_image_close(img);
    return true;
}

static uint8_t *read_all(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    *len = (size_t)ftell(f);
    rewind(f);
    uint8_t *data = malloc(*len + 1);
    if (data && fread(data, 1, *len, f) != *len) { free(data); data = NULL; }
    if (data) data[*len] = 0;
    fclose(f);
    return data;
}

/* The checksum is made good again, so that damage in the header gets past it. */
static void write_damaged(const char *path, uint8_t *data, size_t len, bool repair) {
    SdkImgHeader h;
    if (repair && len >= sizeof(h)) {
        memcpy(&h, data, sizeof(h));
        h.checksum = sdk_img_checksum(&h);
        memcpy(data, &h, sizeof(h));
    }
    FILE *f = fopen(path, "wb");
    if (!f) exit(2);
    fwrite(data, 1, len, f);
    fclose(f);
}

static uint32_t flip_bytes(const char *path, uint8_t *data, size_t len, Gen *g, uint32_t rounds) {
    uint32_t opened = 0;
    size_t header = sizeof(SdkImgHeader);
    uint8_t *copy = malloc(len);
    if (!copy) exit(2);
    for (uint32_t r = 0; r < rounds; r++) {
        memcpy(copy, data, len);
        bool in_header = r % 4 == 0;
        uint32_t n = 1 + rnd(g, r % 3 == 0 ? 40 : 3);
        for (uint32_t i = 0; i < n; i++) {
            size_t at = in_header ? rnd(g, (uint32_t)header) : header + rnd(g, (uint32_t)(len - header));
            copy[at] = r % 2 ? (uint8_t)(copy[at] ^ (1u << rnd(g, 8))) : (uint8_t)rnd(g, 256);
        }
        write_damaged(path, copy, len, in_header && r % 8 == 0);
        opened += use_image(path);
    }
    free(copy);
    return opened;
}

/* Bytes changed in one section after the other. */
static uint32_t flip_sections(const char *path, uint8_t *data, size_t len, Gen *g, uint32_t rounds, uint32_t bytes) {
    SdkImgHeader h;
    uint32_t opened = 0;
    uint8_t *copy = malloc(len);
    if (!copy) exit(2);
    memcpy(&h, data, sizeof(h));
    for (uint32_t k = 0; k < SDK_SEC_COUNT; k++) {
        const SdkImgSection *s = &h.sections[k];
        for (uint32_t r = 0; s->size && r < rounds; r++) {
            memcpy(copy, data, len);
            for (uint32_t i = 0, n = 1 + rnd(g, bytes); i < n; i++)
                copy[s->offset + rnd(g, (uint32_t)s->size)] = (uint8_t)rnd(g, 256);
            write_damaged(path, copy, len, false);
            opened += use_image(path);
        }
    }
    free(copy);
    return opened;
}

/* One section with fewer entries than the others refer to, behind a good checksum. */
static uint32_t shorten_sections(const char *path, uint8_t *data, size_t len, uint32_t cuts) {
    SdkImgHeader h, good;
    uint32_t opened = 0;
    memcpy(&good, data, sizeof(good));
    for (uint32_t k = 0; k < SDK_SEC_COUNT; k++) {
        uint64_t n = good.sections[k].size / good.sections[k].elem_size;
        for (uint32_t c = 1; c <= cuts && n >> 1; c++) {
            h = good;
            uint64_t left = k >= SDK_SEC_H_TOP ? n >> c : n * (c - 1) / cuts;
            h.sections[k].size = left * h.sections[k].elem_size;
            memcpy(data, &h, sizeof(h));
            write_damaged(path, data, len, true);
            opened += use_image(path);
        }
    }
    memcpy(data, &good, sizeof(good));
    return opened;
}

/* Every length, first as it is and then with a header that says the file is that long. */
static uint32_t cut_file(const char *path, uint8_t *data, size_t len) {
    uint32_t opened = 0;
    SdkImgHeader h, good;
    write_damaged(path, data, len, false);
    for (size_t n = len; n-- > 0;) {
        if (truncate(path, (off_t)n) != 0) exit(2);
        opened += use_image(path);
    }
    memcpy(&good, data, sizeof(good));
    for (size_t n = sizeof(h); n < len; n += 8) {
        h = good;
        h.file_size = n;
        memcpy(data, &h, sizeof(h));
        write_damaged(path, data, n, true);
        opened += use_image(path);
    }
    memcpy(data, &good, sizeof(good));
    return opened;
}

static void test_damaged_sections(const char *path, uint8_t *data, size_t len, Gen *g) {
    SdkImgHeader h;
    memcpy(&h, data, sizeof(h));
    for (int k = 0; k < SDK_SEC_COUNT; k++) CHECK(h.sections[k].size > 0);   /* the sample has some of everything */
    uint32_t flipped = flip_sections(path, data, len, g, 60, 8);
    CHECK(flipped > 0);
    uint32_t shortened = shorten_sections(path, data, len, 8);
    CHECK(shortened > 0);
    CHECK(cut_file(path, data, len) == 0);
    printf("damage: %d sections with 60 damaged files each, %u opened; %u files with a shortened section opened; "
           "cut at every length up to %zu\n", SDK_SEC_COUNT, flipped, shortened, len);
}

/* Any image: a thousand bytes at a time in every section. */
static void damage_image(const char *image, uint32_t rounds) {
    char path[1100];
    size_t len = 0;
    snprintf(path, sizeof(path), "%s/damaged.img", dir);
    uint8_t *data = read_all(image, &len);
    if (!CHECK(data != NULL)) return;
    Gen g = { .state = 0x2545f4914f6cdd1dull };
    CHECK(use_image(image));
    uint32_t flipped = flip_sections(path, data, len, &g, rounds, 1000);
    uint32_t shortened = shorten_sections(path, data, len, 2);
    printf("damage: %zu bytes, %u opened with bytes changed, %u with a shortened section\n", len, flipped, shortened);
    unlink(path);
    free(data);
}

static void test_damage(uint32_t rounds) {
    char path[1100];
    size_t len = 0;
    snprintf(path, sizeof(path), "%s/damaged.img", dir);
    uint8_t *data = read_all(image_path, &len);
    if (!CHECK(data != NULL)) return;
    Gen g = { .state = 0x9e3779b97f4a7c15ull };
    CHECK(use_image(image_path));
    uint32_t opened = flip_bytes(path, data, len, &g, rounds);
    test_damaged_sections(path, data, len, &g);
    CHECK(opened > rounds / 2);
    SdkImgHeader h;
    memcpy(&h, data, sizeof(h));
    h.version++;
    memcpy(data, &h, sizeof(h));
    write_damaged(path, data, len, true);
    char err[256] = "";
    CHECK(!sdk_image_open(path, err, sizeof(err)) && strstr(err, "version"));
    CHECK(!sdk_image_open("/nonexistent.img", err, sizeof(err)) && err[0]);
    CHECK(!sdk_image_open(dir, err, sizeof(err)) && err[0]);
    unlink(path);
    free(data);
    printf("damage: %u damaged files of %zu bytes, %u opened and were read whole\n", rounds, len, opened);
}

/* The bytes of one fixed image, by format version. For a new version add a row, do not change one. */
static const struct { uint32_t version; uint64_t sum; } formats[] = {
    { 2, 0x897092100013288full },
    { 3, 0x972023eac4296a61ull },
    { 4, 0xa2585f9633ee730cull },
    { 5, 0xd6d3beaaf7b58ea1ull },
    { 6, 0x9473196e58cf13acull },
};

/* The trees are made here and not by the parser, so that only a change of the format changes the bytes. */
static bool is_text(const char *got, const char *want) { return got && want ? !strcmp(got, want) : got == want; }

/* A class of Old that is called `__Endpoint` in Swift 6 mode, where `Endpoint` is the enum that Old
 * re-exports from New; and a class whose name in that mode is not known. */
static void test_mode_names(void) {
    static const char old_text[] = INTERFACE "open class Endpoint { public struct Part {}\n open func send() }\nopen class Path {}\n";
    static const char new_text[] = INTERFACE "public enum Endpoint { case host\n public struct Part {} }\n";
    SdkBuild b;
    SdkMap names = {0};
    sdk_build_init(&b, "", "arm64-apple-ios27.3-simulator", NULL);
    b.sdk_build = "24C60";
    SdkModuleId old = sdk_build_add_module(&b, "Old"), new = sdk_build_add_module(&b, "New");
    re_export(&b, old, new);
    if (!CHECK(add_source(&b, old, old_text, sizeof(old_text) - 1, NULL, &names) &&
               add_source(&b, new, new_text, sizeof(new_text) - 1, NULL, &names))) return;
    SdkDeclId class = named(&b, "Endpoint", 0), sum = named(&b, "Endpoint", 1), send = named(&b, "send", 0), path = named(&b, "Path", 0);
    b.decls[class].flags |= SDK_DECL_MODE_NAME;
    b.decls[class].name_6 = b.decls[class].full_name_6 = "__Endpoint";
    CHECK(b.decls[class].module == old && b.decls[sum].module == new);
    b.decls[send].full_name = "send()";
    b.decls[send].name_6 = "__send";
    CHECK(!sdk_image_write(&b, image_path) && strstr(b.error, "half of a name"));
    b.decls[send].full_name_6 = "__send()";
    b.decls[send].flags |= SDK_DECL_MODE_NAME;
    b.decls[path].flags |= SDK_DECL_MODE_NAME;
    CHECK(sdk_image_write(&b, image_path));
    SdkImage *img = sdk_image_open(image_path, NULL, 0);
    if (!CHECK(img != NULL)) return;
    CHECK(sdk_find_nominal_in_mode(img, SV("Old"), SV("Endpoint"), 5) == class);
    CHECK(sdk_find_nominal_in_mode(img, SV("Old"), SV("Endpoint"), 6) == sum);
    CHECK(sdk_find_nominal_in_mode(img, SV("Old"), SV("__Endpoint"), 5) == SDK_NONE);
    CHECK(sdk_find_nominal_in_mode(img, SV("Old"), SV("__Endpoint"), 6) == class);
    CHECK(sdk_find_nominal_in_mode(img, SV("Old"), SV("__Endpoint.Part"), 6) == named(&b, "Part", 0));
    CHECK(sdk_find_nominal_in_mode(img, SV("Old"), SV("Endpoint.Part"), 6) == named(&b, "Part", 1));
    CHECK(sdk_find_nominal_in_mode(img, SV("Old"), SV("Path"), 5) == path);
    CHECK(sdk_find_nominal_in_mode(img, SV("Old"), SV("Path"), 6) == SDK_NONE);
    IDS(sdk_lookup(img, SV("Endpoint")), class, sum);
    IDS(sdk_lookup_in(img, old, SV("__Endpoint")), class);
    IDS(sdk_members(img, class, SV("__send")), send);
    IDS(sdk_members_anywhere(img, SV("send")), send);
    CHECK(is_text(sdk_name_in_mode(img, class, 5), "Endpoint") && is_text(sdk_name_in_mode(img, class, 6), "__Endpoint"));
    CHECK(is_text(sdk_name_in_mode(img, sum, 6), "Endpoint") && is_text(sdk_full_name_in_mode(img, send, 6), "__send()"));
    CHECK(is_text(sdk_full_name_in_mode(img, send, 5), "send()"));
    CHECK(is_text(sdk_name_in_mode(img, path, 5), "Path") && !sdk_name_in_mode(img, path, 6) && !sdk_name_in_mode(img, 0, 6));
    sdk_image_close(img);
    sdk_map_free(&names);
    sdk_build_free(&b);
}

static void test_format(void) {
    Model m;
    size_t len = 0;
    if (!CHECK(make_model(&m))) return;
    Gen g = { .b = &m.b, .state = 0x2545f4914f6cdd1dull };
    for (uint32_t i = 1; i < m.b.decl_count; i++) {
        m.b.decls[i].ast = g_whole_decl(&g);
        m.b.decls[i].element = 0;
    }
    add_random(&g, m.kit, 300);              /* g_type refers to the first 300 */
    unlink(image_path);
    if (!CHECK(sdk_image_write(&m.b, image_path))) fprintf(stderr, "%s\n", m.b.error);
    SdkImage *img = sdk_image_open(image_path, NULL, 0);
    Same s = {0};
    if (CHECK(img != NULL)) { CHECK(check_trees(&m.b, img, &s) == 0); check_all_kinds(&s); }
    sdk_image_close(img);
    uint8_t *data = read_all(image_path, &len);
    uint32_t last = sizeof(formats) / sizeof(formats[0]) - 1;
    uint64_t sum = data ? sdk_img_hash64(data, len) : 0;
    if (!CHECK(formats[last].version == SDK_IMG_VERSION && formats[last].sum == sum))
        fprintf(stderr, "format changed: raise SDK_IMG_VERSION and store the new value\n"
                        "  version %u, %zu bytes, value 0x%016llx\n", SDK_IMG_VERSION, len, (unsigned long long)sum);
    free(data);
    free_model(&m);
}

static void test_model(uint32_t damage_rounds) {
    Model m;
    char err[256] = "";
    if (!CHECK(make_model(&m))) return;
    if (!CHECK(sdk_image_write(&m.b, image_path))) fprintf(stderr, "%s\n", m.b.error);
    SdkImage *img = sdk_image_open(image_path, err, sizeof(err));
    if (CHECK(img != NULL)) {
        test_modules(&m, img);
        test_scopes(&m, img);
        test_lookups(&m, img);
        test_decls(&m, img);
        test_signatures(&m, img);
        test_generics(&m, img);
        test_transitive(&m, img);
        test_conformances(&m, img);
        test_symbols(&m, img);
        test_exports(&m, img);
        test_sdk_build(img);
        sdk_image_close(img);
        test_damage(damage_rounds);
    } else fprintf(stderr, "%s\n", err);
    test_refusals(&m);
    free_model(&m);
}

/* ---- Real interfaces ---- */

typedef struct Files { char **names; uint32_t count, cap; } Files;

static void list_interfaces(const char *work, Files *f) {
    DIR *d = opendir(work);
    if (!CHECK(d != NULL)) return;
    for (struct dirent *e; (e = readdir(d));) {
        size_t n = strlen(e->d_name);
        if (n < 16 || strcmp(e->d_name + n - 15, ".swiftinterface") != 0) continue;
        if (f->count == f->cap) {
            f->cap = f->cap ? f->cap * 2 : 64;
            f->names = realloc(f->names, f->cap * sizeof(char *));
            if (!f->names) exit(2);
        }
        f->names[f->count++] = strndup(e->d_name, n - 15);
    }
    closedir(d);
}

static int by_name(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static uint32_t load_interfaces(SdkBuild *b, const char *work, Files *f, SdkTsv *texts, SdkMap *names) {
    StrView *sources = calloc(f->count ? f->count : 1, sizeof(*sources));
    uint32_t parsed = 0;
    for (uint32_t i = 0; sources && i < f->count; i++) {
        char path[2048];
        snprintf(path, sizeof(path), "%s/%s.swiftinterface", work, f->names[i]);
        if (CHECK(sdk_tsv_open(&texts[i], path))) sources[i] = sv_make(texts[i].text, (uint32_t)texts[i].size);
        sdk_build_add_module(b, f->names[i]);
    }
    const OperatorTable *ops = parse_operator_table(&b->arena, sources, f->count);
    for (uint32_t i = 0; sources && i < f->count; i++)
        parsed += CHECK(add_source(b, i + 1, sources[i].ptr, sources[i].len, ops, names));
    free(sources);
    return parsed;
}

static void time_reading(const SdkBuild *b, const char *path) {
    double t0 = now_us();
    SdkImage *img = sdk_image_open(path, NULL, 0);
    double t1 = now_us();
    if (!CHECK(img != NULL)) return;
    CHECK(t1 - t0 < 1000);                              /* opening costs less than 1 ms */
    SdkIds ids = sdk_lookup(img, SV("print"));
    double t2 = now_us();
    uint32_t step = b->decl_count > 1000 ? b->decl_count / 1000 : 1, n = 0;
    for (uint32_t i = 1; i < b->decl_count && n < 1000; i += step, n++) used += sdk_ast(img, i) != NULL;
    double t3 = now_us();
    uint32_t found = 0;
    for (uint32_t i = 1; i < b->decl_count; i++) found += sdk_members_anywhere(img, sv_from_cstr(b->decls[i].name)).count > 0;
    double t4 = now_us();
    printf("open %.1f us, first lookup %.1f us (%u found), %u trees spread over the file %.1f us, "
           "%u lookups %.1f ns each (%u with members)\n", t1 - t0, t2 - t1, ids.count, n, t3 - t2, b->decl_count - 1,
           (t4 - t3) * 1e3 / (b->decl_count - 1), found);
    sdk_image_close(img);
}

static void print_sections(const char *path) {
    static const char *const names[SDK_SEC_COUNT] = { "strings", "modules", "decls", "types", "ids", "trees", "bodies",
        "foreign", "symbols", "conformances", "overlays", "params", "generics", "mode_names",
        "exports", "export_blocks", "export_slots", "places", "h_top", "h_module_top", "h_member",
        "h_any_member", "h_operator", "h_selector", "h_c_name", "h_module", "h_mangled", "h_objc_class", "h_conforms" };
    FILE *f = fopen(path, "rb");
    SdkImgHeader h;
    if (f && fread(&h, sizeof(h), 1, f) == 1) {
        printf("file %llu bytes:", (unsigned long long)h.file_size);
        for (int k = 0; k < SDK_SEC_COUNT; k++) printf(" %s %llu", names[k], (unsigned long long)h.sections[k].size);
        printf("\n");
    }
    if (f) fclose(f);
}

static void test_work(const char *work) {
    SdkBuild b;
    SdkMap names = {0};
    Files files = {0};
    sdk_build_init(&b, work, "arm64-apple-ios27.3-simulator", NULL);
    b.sdk_build = "test";
    list_interfaces(work, &files);
    qsort(files.names, files.count, sizeof(char *), by_name);
    SdkTsv *texts = calloc(files.count ? files.count : 1, sizeof(*texts));
    if (!texts) exit(2);
    double t0 = now_us();
    uint32_t parsed = load_interfaces(&b, work, &files, texts, &names);
    double t1 = now_us();
    mark_types(&b, &names);
    double t2 = now_us();
    if (!CHECK(sdk_image_write(&b, image_path))) fprintf(stderr, "%s\n", b.error);
    double t3 = now_us();
    printf("%u of %u interfaces, %u declarations, %u type names; parse %.0f ms, write %.0f ms\n", parsed, files.count,
           b.decl_count - 1, b.type_ref_count, (t1 - t0) / 1e3, (t3 - t2) / 1e3);
    print_sections(image_path);
    time_reading(&b, image_path);
    SdkImage *img = sdk_image_open(image_path, NULL, 0);
    if (CHECK(img != NULL)) {
        Same s = {0};
        double t4 = now_us();
        uint32_t bad = check_trees(&b, img, &s);
        CHECK(bad == 0);
        printf("%u trees compared in both forms, %u differ, %u nodes, %.0f ms\n", b.decl_count - 1, bad, s.nodes,
               (now_us() - t4) / 1e3);
    }
    sdk_image_close(img);
    for (uint32_t i = 0; i < files.count; i++) { sdk_tsv_close(&texts[i]); free(files.names[i]); }
    free(files.names);
    free(texts);
    sdk_map_free(&names);
    sdk_build_free(&b);
}

static void count_facts(SdkImage *img) {
    uint32_t n = sdk_decl_count(img), trees = 0, bodies = 0, symbols = 0, mangled = 0, signatures = 0, generics = 0, unknown = 0;
    double t = now_us();
    for (uint32_t i = 1; i <= n; i++) trees += sdk_ast(img, i) != NULL;
    t = now_us() - t;
    for (uint32_t i = 1; i <= n; i++) {
        SdkSignature s;
        SdkGenerics g;
        SdkDecl d;
        symbols += sdk_symbol(img, i, SDK_SYM_ENTITY) != NULL;
        mangled += sdk_mangled(img, i) != NULL;
        signatures += sdk_signature(img, i, &s);
        generics += sdk_generics(img, i, &g);
        if (!CHECK(sdk_decl(img, i, &d))) continue;
        unknown += (d.flags & SDK_DECL_GENERICS_UNKNOWN) != 0;
        bodies += sdk_ast_with_body(img, i) != NULL;
    }
    printf("%u declarations: %u trees in %.1f ms, %u bodies, %u with a symbol, %u mangled, %u signatures, %u generic, "
           "%u with unknown generics\n", n, trees, t / 1e3, bodies, symbols, mangled, signatures, generics, unknown);
    CHECK(trees == n);
}

/* With one lookup, as the pages that it needs are read only then. */
static void time_opening(const char *path) {
    double best = 1e9, total = 0;
    for (int i = 0; i < 20; i++) {
        double t = now_us();
        SdkImage *img = sdk_image_open(path, NULL, 0);
        used += img ? sdk_lookup(img, SV("print")).count : 0;
        t = now_us() - t;
        sdk_image_close(img);
        total += t;
        if (t < best) best = t;
    }
    printf("open and one lookup, 20 times: best %.1f us, average %.1f us\n", best, total / 20);
}

static void check_image(const char *path) {
    static const char *const names[] = { "print", "Int", "String", "Array", "Equatable", "View", "UIView", "CGRect" };
    char err[256] = "";
    double t0 = now_us();
    SdkImage *img = sdk_image_open(path, err, sizeof(err));
    double t1 = now_us();
    if (!CHECK(img != NULL)) { fprintf(stderr, "%s\n", err); return; }
    printf("open %.1f us, SDK %s, target %s, %u modules\n", t1 - t0, sdk_image_sdk_build(img), sdk_image_target(img),
           sdk_module_count(img));
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++)
        printf("%s %u  ", names[i], sdk_lookup(img, sv_from_cstr(names[i])).count);
    SdkModuleId swift = sdk_find_module(img, SV("Swift"));
    SdkIds number = sdk_lookup_in(img, swift, SV("Int")), show = sdk_lookup_in(img, swift, SV("print"));
    printf("\n+ %u functions, Swift.print %u, Swift.Int %u\n", sdk_operator_functions(img, SV("+")).count, show.count,
           number.count);
    if (CHECK(number.count > 0 && show.count > 0))
        printf("Int: %u conformances, %u protocols, %u extensions; print: %s\n", sdk_conformance_count(img, number.ids[0]),
               sdk_all_protocols(img, number.ids[0]).count, sdk_extensions(img, number.ids[0]).count,
               sdk_symbol(img, show.ids[0], SDK_SYM_ENTITY) ? sdk_symbol(img, show.ids[0], SDK_SYM_ENTITY) : "no symbol");
    count_facts(img);
    sdk_image_close(img);
    time_opening(path);
}

int main(int argc, char **argv) {
    const char *tmp = getenv("TMPDIR");
    snprintf(dir, sizeof(dir), "%s/sdkimageXXXXXX", tmp && strlen(tmp) < 900 ? tmp : ".");
    if (!mkdtemp(dir)) { perror(dir); return 2; }
    snprintf(image_path, sizeof(image_path), "%s/test.img", dir);
    one_process = argc == 2 && strcmp(argv[1], "--one-process") == 0;
    if (argc == 3 && strcmp(argv[1], "--work") == 0) {
        test_work(argv[2]);
    } else if (argc == 3 && strcmp(argv[1], "--check") == 0) {
        check_image(argv[2]);
    } else if (argc == 3 && strcmp(argv[1], "--damage") == 0) {
        damage_image(argv[2], 1);
    } else {
        test_every_kind();
        test_random(3000);
        test_empty_else();
        test_long();
        test_too_deep();
        test_model(3000);
        test_mode_names();
        test_format();
    }
    unlink(image_path);
    if (rmdir(dir) != 0) { failures++; perror(dir); }
    printf("test_sdk_image: %u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}
