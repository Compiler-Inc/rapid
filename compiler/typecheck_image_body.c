#include "typecheck_image.h"

/* Bodies of library functions, which a program compiles for itself. See typecheck.h. */

static bool check_symbol(TcContext *ctx, SdkDeclId id, const AstDecl *tree) {
    const TcSymbol *f = tc_image_symbol(ctx, id);
    if (!f || f->not_known || f->kind != TC_SYM_FUNC) return false;
    tc_check_func_body(ctx, tree, f->ret_type, f->params, f->param_count, f->gen_params, f->gen_param_count, NULL,
                       TC_NO_INDEX, false, false);
    return true;
}

/* A computed variable outside a type. */
static bool check_variable(TcContext *ctx, SdkDeclId id, const AstDecl *tree) {
    const TcSymbol *v = tc_image_symbol(ctx, id);
    if (!v || v->not_known || tree->as.var_decl.binding_count != 1u) return false;
    const AstPatternBinding *b = &tree->as.var_decl.bindings[0];
    for (uint32_t i = 0; i < b->accessor_count; ++i) tc_check_accessor_body(ctx, tree, &b->accessors[i], v->name, v->type);
    return b->accessor_count != 0;
}

/* A stored property, of which the interface shows what every init sets it to first. */
static bool has_initial_value(const AstDecl *tree) {
    const bool stores = tree->kind == DECL_VAR || tree->kind == DECL_LET;
    return stores && tree->as.var_decl.binding_count == 1u && tree->as.var_decl.bindings[0].init;
}

static bool check_member(TcContext *ctx, SdkDeclId id, const AstDecl *tree) {
    const TcMemberDef *known = tc_image_member(ctx, id);
    if (!known || known->not_known || known->owner_type_idx == TC_NO_INDEX) return false;
    TcMemberDef m = *known;
    m.ast_decl = tree;
    if (has_initial_value(tree)) m.has_init_expr = true, m.init_checked = false;
    tc_check_member_body(ctx, &m);
    return true;
}

/* What the declaration demands holds in its body. */
static bool check_under(TcContext *ctx, const TcImageRules *rules, SdkDeclId id, const AstDecl *tree, bool member) {
    const TcImageRules *saved = ctx->body_rules;
    ctx->body_rules = rules;
    bool known = member ? check_member(ctx, id, tree)
                        : tree->kind == DECL_VAR ? check_variable(ctx, id, tree) : check_symbol(ctx, id, tree);
    ctx->body_rules = saved;
    return known;
}

static bool check_deinit(TcContext *ctx, const SdkDecl *d, const AstDecl *tree) {
    if (d->nominal == SDK_NONE) return false;
    uint32_t tid = tc_image_typedef(ctx, d->nominal);
    if (tid == TC_NO_INDEX) return false;
    TcType *self = tc_build_owner_self_type(ctx, &ctx->typedefs[tid], tid);
    uint32_t sg = tc_push_gen_params(ctx, ctx->typedefs[tid].gen_params, ctx->typedefs[tid].gen_param_count);
    tc_check_func_body(ctx, tree, tc_mk_void(ctx), NULL, 0, NULL, 0, self, tid, false, false);
    tc_pop_gen_params(ctx, sg);
    return true;
}

static bool check_tree(TcContext *ctx, SdkDeclId id, const AstDecl *tree) {
    SdkDecl d;
    if (!tree || !ctx->opts.inside || !sdk_decl(ctx->opts.image, id, &d)) return false;
    uint32_t reported = ctx->error_count, around = ctx->inside_decl;
    /* This tree is checked after the file-wide literal pass. Resolve its own
     * deferred arguments before the caller reads the generic substitutions. */
    const uint32_t first = ctx->deferred_count;
    ctx->inside_decl = id;
    if (tree->kind == DECL_DEINIT) {
        const TcImageRules *saved = ctx->body_rules;
        uint32_t tid = d.nominal != SDK_NONE ? tc_image_typedef(ctx, d.nominal) : TC_NO_INDEX;
        ctx->body_rules = tid != TC_NO_INDEX ? tc_image_rules(ctx, id, tid, NULL, 0) : NULL;
        bool known = check_deinit(ctx, &d, tree);
        if (known) tc_finish_literals(ctx, first);
        ctx->body_rules = saved;
        ctx->inside_decl = around;
        return known && ctx->error_count == reported;
    }
    bool member = d.nominal != SDK_NONE;
    const TcMemberDef *m = member ? tc_image_member(ctx, id) : NULL;
    const TcSymbol *f = member ? NULL : tc_image_symbol(ctx, id);
    bool known = check_under(ctx, m ? m->rules : f ? f->rules : NULL, id, tree, member);
    if (known) tc_finish_literals(ctx, first);
    ctx->inside_decl = around;
    return known && ctx->error_count == reported;
}

bool tc_check_image_body(TcContext *ctx, SdkDeclId id) {
    return ctx->opts.image && check_tree(ctx, id, sdk_ast_with_body(ctx->opts.image, id));
}

bool tc_check_image_defaults(TcContext *ctx, SdkDeclId id) {
    const AstDecl *tree = ctx->opts.image ? sdk_ast(ctx->opts.image, id) : NULL;
    return tree && (tree->kind == DECL_FUNC || tree->kind == DECL_INIT || tree->kind == DECL_SUBSCRIPT ||
                    tree->kind == DECL_ENUM_CASE || has_initial_value(tree)) &&
           check_tree(ctx, id, tree);
}
