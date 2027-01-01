#define _POSIX_C_SOURCE 200809L

#include "typecheck_internal.h"

/* Assignment targets and delayed initialization. */

TcInitFlow tc_init_enter(TcContext *ctx, const void *owner) {
    TcInitFlow saved = ctx->init_flow;
    ctx->init_flow = (TcInitFlow){ .owner = owner };
    return saved;
}

TcInitPath tc_init_fork(TcContext *ctx) {
    TcInitPath path = { .entered = !ctx->init_flow.dead };
    if (ctx->silent) return path;
    for (TcSymbol *v = ctx->init_flow.active; v; v = v->init_prev) {
        /* A fully initialized binding never returns to a pending state. */
        if (v->init_state == TC_INIT_INITIALIZED) continue;
        TcInitSlot *slot = ARENA_ALLOC(&ctx->arena, TcInitSlot);
        slot->symbol = v;
        slot->entry = v->init_state;
        slot->next = path.slots;
        path.slots = slot;
    }
    return path;
}

void tc_init_join(TcContext *ctx, TcInitPath *path) {
    if (!path || ctx->init_flow.dead) return;
    for (TcInitSlot *p = path->slots; p; p = p->next) {
        TcInitState now = p->symbol->init_state;
        p->exit = (!path->arrived || p->exit == now) ? now : TC_INIT_MAYBE;
    }
    path->arrived = true;
}

void tc_init_restore(TcContext *ctx, const TcInitPath *path) {
    for (TcInitSlot *p = path->slots; p; p = p->next)
        p->symbol->init_state = p->entry;
    ctx->init_flow.dead = !path->entered;
}

void tc_init_commit(TcContext *ctx, const TcInitPath *path) {
    for (TcInitSlot *p = path->slots; p; p = p->next)
        p->symbol->init_state = path->arrived ? p->exit : p->entry;
    ctx->init_flow.dead = !path->arrived;
}

/* Only a direct assignment to the entire binding can initialize it.
 * A subscript, member, compound assignment or inout access first reads it. */
static bool init_target(const AstExpr *target, const AstExpr *expr) {
    if (!target || !expr) return false;
    if (target == expr) return true;
    if (target->kind == EXPR_TUPLE) {
        for (uint32_t i = 0; i < target->as.tuple.elem_count; ++i)
            if (init_target(target->as.tuple.elems[i].value, expr)) return true;
    }
    return false;
}

void tc_init_read(TcContext *ctx, TcSymbol *v, SrcLoc loc) {
    if (ctx->silent || ctx->opts.flow_elsewhere || ctx->init_flow.dead || v->init_state == TC_INIT_UNKNOWN ||
        v->init_state == TC_INIT_INITIALIZED) return;
    tc_diag_emit(ctx, TC_DIAG_ERROR, loc,
                 v->init_owner == ctx->init_flow.owner
                     ? "variable '%.*s' used before being initialized"
                     : "variable '%.*s' captured before being initialized",
                 (int)v->name.len, v->name.ptr);
}

void tc_init_reference(TcContext *ctx, TcSymbol *v, const AstExpr *expr) {
    tc_record_init_state(ctx, expr, v->init_state == TC_INIT_UNKNOWN
                                  ? TC_INIT_INITIALIZED : v->init_state);
    if (v->init_owner != ctx->init_flow.owner || !init_target(ctx->init_flow.target, expr))
        tc_init_read(ctx, v, expr->loc);
}

void tc_init_write(TcContext *ctx, const AstExpr *expr) {
    if (!expr || ctx->silent || ctx->init_flow.dead) return;
    if (expr->kind == EXPR_TUPLE) {
        for (uint32_t i = 0; i < expr->as.tuple.elem_count; ++i)
            tc_init_write(ctx, expr->as.tuple.elems[i].value);
    } else if (expr->kind == EXPR_IDENT) {
        TcSymbol *v = tc_lookup_var_only(ctx, expr->as.ident.name);
        if (!v || v->init_state == TC_INIT_UNKNOWN || v->init_owner != ctx->init_flow.owner)
            return;
        if (!v->is_mutable && v->init_state != TC_INIT_UNINITIALIZED && !ctx->opts.flow_elsewhere)
            tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc,
                         "immutable value '%.*s' may only be initialized once",
                         (int)v->name.len, v->name.ptr);
        v->init_state = TC_INIT_INITIALIZED;
    }
}

/* Only use the standard collection model when there is no concrete
 * declaration to look up. A Sequence alone need not support indexing. */
bool tc_indexed_collection(TcContext *ctx, TcType *base, const char *protocol) {
    if (base->kind == TC_TY_GEN_PARAM) return tc_gen_param_satisfies_proto(ctx, base, protocol);
    if (base->kind == TC_TY_ARRAY || base->kind == TC_TY_PRIM)
        return tc_check_type_conforms(ctx, base, sv_from_cstr(protocol), 0);
    return base->kind == TC_TY_NOMINAL && base->as.nominal.type_def_idx < ctx->typedef_count &&
           ctx->typedefs[base->as.nominal.type_def_idx].is_builtin &&
           tc_check_type_conforms(ctx, base, sv_from_cstr(protocol), 0);
}

bool tc_sets_object(TcContext *ctx, uint32_t owner) {
    const uint32_t tid = owner - 1u;
    if (!owner || tid >= ctx->typedef_count) return false;
    const TcTypeDef *td = &ctx->typedefs[tid];
    if (td->kind != TC_NOM_PROTOCOL) return td->kind == TC_NOM_CLASS || td->kind == TC_NOM_ACTOR;
    if (!ctx->opts.image) return tc_source_class_protocol(ctx, tid);
    return tc_image_holds_object(ctx, tc_mk_nominal(ctx, td->module, td->name, NULL, 0, tid));
}

TcIndexAccess tc_subscript_access(TcContext *ctx, TcType *base, const AstDecl *decl, uint32_t owner) {
    if (decl && decl->kind == DECL_SUBSCRIPT) {
        if (!tc_subscript_writes(decl)) return TC_INDEX_GET;
        const uint32_t tid = tc_get_type_def_for_type(ctx, base);
        if (tc_sets_object(ctx, owner) || (tid < ctx->typedef_count && ctx->typedefs[tid].kind == TC_NOM_CLASS)) return TC_INDEX_REF_SET;
        for (uint32_t i = 0; i < decl->as.func_decl.accessor_count; ++i) {
            const AstAccessor *accessor = &decl->as.func_decl.accessors[i];
            if (tc_accessor_writes(accessor)) return accessor->mods & MOD_NONMUTATING ? TC_INDEX_REF_SET : TC_INDEX_SET;
        }
        return TC_INDEX_SET;
    }
    return base->kind == TC_TY_DICT || tc_indexed_collection(ctx, base, "MutableCollection")
         ? TC_INDEX_SET : TC_INDEX_GET;
}
