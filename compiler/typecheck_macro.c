/*
 * typecheck_macro.c: `#name(...)` where a plugin has expanded the macro (pound.macro). The use is checked as the call that
 * it looks like: the macro is a function `#name` with the parameters and the result that its declaration states. That gives
 * the type. The arguments never run; what runs is the expansion, which is checked where the statement has settled that type,
 * as a value for a place of that type.
 */
#include "typecheck_internal.h"

/* No name in a source text begins with `#`, so nothing else can find it. */
static StrView function_name(TcContext *ctx, const AstDecl *macro) {
    const StrView name = macro->as.macro_decl.name.name;
    char *text = arena_alloc(&ctx->arena, (size_t)name.len + 1u, 1);
    text[0] = '#';
    memcpy(text + 1, name.ptr, name.len);
    return sv_make(text, name.len + 1u);
}

const AstDecl *tc_macro_function(TcContext *ctx, const AstDecl *d) {
    AstDecl *f = ARENA_ALLOC(&ctx->arena, AstDecl);
    f->kind = DECL_FUNC;
    f->loc = d->loc;
    f->mods = d->mods;
    f->as.func_decl.name = d->as.macro_decl.name;
    f->as.func_decl.name.name = function_name(ctx, d);
    f->as.func_decl.generics = d->as.macro_decl.generics;
    f->as.func_decl.params = d->as.macro_decl.params;
    f->as.func_decl.param_count = d->as.macro_decl.param_count;
    f->as.func_decl.ret_type = d->as.macro_decl.ret_type;
    f->as.func_decl.where_clause = d->as.macro_decl.where_clause;
    return f;
}

void tc_hoist_macro(TcContext *ctx, const AstDecl *d) {
    (void)tc_hoist_function(ctx, &ctx->global_scope, tc_macro_function(ctx, d));
}

static AstExpr *call_of(TcContext *ctx, const AstExpr *e, const AstDecl *macro) {
    AstExpr *callee = ARENA_ALLOC(&ctx->arena, AstExpr);
    callee->kind = EXPR_IDENT;
    callee->loc = e->loc;
    callee->as.ident.loc = e->loc;
    callee->as.ident.name = function_name(ctx, macro);
    if (e->as.pound.generic_arg_count) {
        AstExpr *special = ARENA_ALLOC(&ctx->arena, AstExpr);
        special->kind = EXPR_SPECIALIZE;
        special->loc = e->loc;
        special->as.specialize.base = callee;
        special->as.specialize.type_args = e->as.pound.generic_args;
        special->as.specialize.type_arg_count = e->as.pound.generic_arg_count;
        callee = special;
    }
    AstExpr *call = ARENA_ALLOC(&ctx->arena, AstExpr);
    call->kind = EXPR_CALL;
    call->loc = e->loc;
    call->as.call.callee = callee;
    call->as.call.args = e->as.pound.args;
    call->as.call.arg_count = e->as.pound.arg_count;
    call->as.call.trailers = e->as.pound.trailers;
    call->as.call.trailer_count = e->as.pound.trailer_count;
    return call;
}

TcType *tc_check_macro(TcContext *ctx, const AstExpr *e, TcType *expected) {
    TcType *type = tc_check_expr(ctx, call_of(ctx, e, e->as.pound.macro), expected, false);
    if (!ctx->silent && e->as.pound.expansion) tc_check_after_statement(ctx, e, type);
    return type;
}

/* All macros of the name take part, as the functions they look like. What they have made was checked on its own. */
void tc_check_macro_decl(TcContext *ctx, AstExpr *use) {
    const AstMacroChoice *choices = use->as.pound.choices;
    AstExpr *call = call_of(ctx, use, choices[0].macro);
    AstStmt statement = {.kind = STMT_EXPR, .loc = use->loc, .as.expr = call};
    AstStmt *kept = ARENA_ALLOC(&ctx->arena, AstStmt);
    *kept = statement;
    tc_check_stmt(ctx, kept);
    const TcDeclRef *ref = tc_expr_decl(ctx, call);
    const AstDecl *meant = ref ? ref->declaration : NULL;
    for (uint32_t i = 0; meant && meant->kind == DECL_FUNC && i < use->as.pound.choice_count; ++i) {
        if (choices[i].macro->as.macro_decl.params == meant->as.func_decl.params) use->as.pound.macro = choices[i].macro;
    }
}

typedef struct Names {
    TcContext *ctx;
    bool open;
} Names;

static bool find_open(void *data, const AstExpr *e) {
    Names *n = data;
    const TcSymbol *s = e->kind == EXPR_IDENT ? tc_lookup_var_only(n->ctx, e->as.ident.name) : NULL;
    n->open = n->open || (s && s->type && tc_type_has_variable(n->ctx, s->type, 0));
    return !n->open;
}

bool tc_finish_macro(TcContext *ctx, const AstExpr *e, TcType *type) {
    const AstExpr *made = e->as.pound.expansion;
    Names n = {ctx, tc_type_has_variable(ctx, type, 0)};
    const TcWalker w = {.data = &n, .enter_expr = find_open};
    if (!n.open) tc_walk_expr(&w, made);
    if (n.open) return false;
    TcExprMapSlot *slot = tc_ensure_expr_slot(ctx, e);
    slot->replaced = NULL;
    slot->replaced_why = "the type of a macro is not known";
    if (tc_type_has_unknown(ctx, type, 0)) return true;
    TcAround around = tc_set_aside(ctx);
    const uint32_t first = ctx->deferred_count;
    TcType *have = tc_check_expr(ctx, made, type, false);
    tc_finish_literals(ctx, first);
    tc_record_wanted(ctx, made, type);
    int32_t cost = 0;
    if (!tc_assignable(ctx, have, type, &cost)) {
        tc_diag_emit(ctx, TC_DIAG_ERROR, e->loc, "cannot convert value of type '%s' to specified type '%s'",
                     tc_ty_str(ctx, have), tc_ty_str(ctx, type));
    }
    tc_take_back(ctx, &around);
    slot = tc_ensure_expr_slot(ctx, e);
    slot->replaced = made;
    slot->replaced_why = NULL;
    return true;
}

/* ---- #colorLiteral, #imageLiteral, #fileLiteral ---- */

typedef struct ObjectLiteral {
    const char *name, *what;
    const char *protocol, *by_default;      /* the alias that a framework, or the module, declares for the default type */
    const char *label, *init_label;         /* of the first argument, as written and as the init of the protocol has it */
} ObjectLiteral;

static const ObjectLiteral *object_literal(StrView name) {
    static const ObjectLiteral all[] = {
        {"#colorLiteral", "color", "_ExpressibleByColorLiteral", "_ColorLiteralType", "red", "_colorLiteralRed"},
        {"#imageLiteral", "image", "_ExpressibleByImageLiteral", "_ImageLiteralType", "resourceName", "imageLiteralResourceName"},
        {"#fileLiteral", "file reference", "_ExpressibleByFileReferenceLiteral", "_FileReferenceLiteralType", "resourceName",
         "fileReferenceLiteralResourceName"},
    };
    for (size_t i = 0; i < sizeof all / sizeof *all; ++i)
        if (sv_eq_cstr(name, all[i].name)) return &all[i];
    return NULL;
}

/* What the place wants if a literal like this can be one, else the default. NULL: there is none. */
static TcType *object_type(TcContext *ctx, const ObjectLiteral *o, TcType *expected) {
    TcType *own = expected ? tc_unwrap_alias(ctx, tc_resolve(ctx, expected)) : NULL;
    while (own && own->kind == TC_TY_OPTIONAL) own = tc_unwrap_alias(ctx, tc_resolve(ctx, own->as.inner));
    if (own && own->kind == TC_TY_GEN_PARAM && tc_gen_param_satisfies_proto(ctx, own, o->protocol)) return own;
    const uint32_t tid = own && own->kind == TC_TY_NOMINAL ? tc_get_type_def_for_type(ctx, own) : TC_NO_INDEX;
    if (tid != TC_NO_INDEX && ctx->typedefs[tid].kind != TC_NOM_PROTOCOL &&
        tc_check_type_conforms(ctx, own, sv_from_cstr(o->protocol), 0)) return own;
    TcNameRef found;
    if (!tc_lookup_type(ctx, sv_from_cstr(o->by_default), &found)) return NULL;
    AstType *written = ARENA_ALLOC(&ctx->arena, AstType);
    *written = (AstType){.kind = TYPE_NAMED};
    written->as.named.name.name = sv_from_cstr(o->by_default);
    return tc_unwrap_alias(ctx, tc_resolve(ctx, tc_resolve_ast_type(ctx, written)));
}

TcType *tc_check_object_literal(TcContext *ctx, const AstExpr *e, TcType *expected) {
    const ObjectLiteral *o = object_literal(e->as.pound.name);
    TcType *type = object_type(ctx, o, expected);
    if (!type) {
        tc_diag_emit(ctx, TC_DIAG_ERROR, e->loc, "could not infer type of %s literal", o->what);
        return tc_mk_error(ctx);
    }
    if (ctx->silent) return type;           /* the arguments say nothing about the type */
    TcExprMapSlot *slot = tc_ensure_expr_slot(ctx, e);
    slot->replaced = NULL;
    slot->replaced_why = "the type of a color, image or file literal is not known";
    if (tc_type_has_unknown(ctx, type, 0) || tc_type_has_variable(ctx, type, 0)) return tc_mk_unknown(ctx);
    const uint32_t count = e->as.pound.arg_count;
    AstExpr *call = ARENA_ALLOC(&ctx->arena, AstExpr);
    call->kind = EXPR_CALL;
    call->loc = e->loc;
    call->as.call.callee = tc_type_callee(ctx, e, type);
    call->as.call.args = ARENA_ALLOC_N(&ctx->arena, AstCallArg, count + 1u);
    call->as.call.arg_count = count;
    for (uint32_t i = 0; i < count; ++i) call->as.call.args[i] = e->as.pound.args[i];
    if (count && sv_eq_cstr(call->as.call.args[0].label, o->label)) call->as.call.args[0].label = sv_from_cstr(o->init_label);
    TcAround around = tc_set_aside(ctx);
    TcType *made = tc_check_expr(ctx, call, NULL, false);
    tc_take_back(ctx, &around);
    if (tc_resolve(ctx, made)->kind == TC_TY_ERROR) return made;
    tc_ensure_expr_slot(ctx, e)->replaced = call;
    return type;
}
