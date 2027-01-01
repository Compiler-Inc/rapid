#define _POSIX_C_SOURCE 200809L

#include "typecheck_internal.h"

/* Property wrappers.
 *
 * `@A @B var x: T` stores one value of type A<B<T>> named `_x`. Reading x goes
 * through wrappedValue once for each wrapper, and `$x` is the projectedValue of
 * the outermost one. Everything known about one such declaration is kept in a
 * TcWrapping, which is opened after all types and their members are known. */

/* The tree keeps an attribute as text. Parse it as an expression or a type in
 * the checker's arena, padded so that positions match the original file. */
static const AstDecl *parse_attribute(TcContext *ctx, const AstAttr *attr, const char *before,
                                      StrView args) {
    StrView name = attr->name;
    if (name.len && name.ptr[0] == '@') name = sv_make(name.ptr + 1, name.len - 1);
    uint32_t lead = (uint32_t)strlen(before);
    uint32_t lines = attr->loc.line > 1 ? attr->loc.line - 1 : 0, columns = attr->loc.col;
    if (lead) lines = columns = 0;
    size_t len = (size_t)lines + columns + lead + name.len + args.len;
    if (!name.len || len > UINT32_MAX) return NULL;
    char *src = ARENA_ALLOC_N(&ctx->arena, char, len + 1u), *p = src;
    memset(p, '\n', lines);
    memset(p += lines, ' ', columns);
    memcpy(p += columns, before, lead);
    memcpy(p += lead, name.ptr, name.len);
    if (args.len) memcpy(p + name.len, args.ptr, args.len);
    ParseResult parse = {0};
    SourceFile *file = parse_source_file(&ctx->arena, src, len, &parse);
    return parse.ok && file && file->decl_count == 1 ? file->decls[0] : NULL;
}

static AstExpr *attribute_call(TcContext *ctx, const AstAttr *attr) {
    const AstDecl *d = parse_attribute(ctx, attr, "", attr->has_args ? attr->raw_args : sv_from_cstr("()"));
    const AstStmt *s = d && d->kind == DECL_STMT ? d->as.stmt_decl.stmt : NULL;
    AstExpr *e = s && s->kind == STMT_EXPR ? s->as.expr : NULL;
    return e && e->kind == EXPR_CALL && e->as.call.arg_count < TC_MAX_ARGS ? e : NULL;
}

/* The wrapper type named by an attribute. Arguments that are not written are
 * open: until something fixes them their value is unknown, not an error. */
static TcType *attribute_type(TcContext *ctx, const AstAttr *attr, uint32_t tid) {
    if (memchr(attr->name.ptr, '<', attr->name.len)) {
        const AstDecl *d = parse_attribute(ctx, attr, "let x: ", sv_empty());
        if (d && d->kind == DECL_LET && d->as.var_decl.binding_count && d->as.var_decl.bindings[0].type) {
            TcType *type = tc_unwrap_alias(ctx, tc_resolve(ctx,
                tc_resolve_ast_type(ctx, d->as.var_decl.bindings[0].type)));
            if (type->kind == TC_TY_NOMINAL) return type;
        }
    }
    uint32_t count = ctx->typedefs[tid].gen_param_count;
    TcType **args = count ? ARENA_ALLOC_N(&ctx->arena, TcType *, count) : NULL;
    for (uint32_t i = 0; i < count; ++i) {
        /* A wrapper declared next to the property has the parameters of the type around both. */
        const TcGenParamInfo *param = &ctx->typedefs[tid].gen_params[i];
        if (ctx->opts.image && i < ctx->typedefs[tid].outer_gens && tc_gen_is_active(ctx, param->id)) {
            args[i] = tc_mk_gen(ctx, param->name, param->id);
            continue;
        }
        args[i] = tc_mk_tvar(ctx, TC_LIT_NONE, false);
        ctx->tvars[args[i]->as.var.id].open = true;
    }
    return tc_mk_nominal(ctx, ctx->typedefs[tid].module, ctx->typedefs[tid].name, args, count, tid);
}

/* A property of the wrapper as seen on one instance of it. */
static bool wrapper_property(TcContext *ctx, TcType *wrapper, uint32_t tid, const char *name,
                             TcMemberDef *out) {
    TcMemberDef ms[8];
    uint32_t n = tc_collect_members_rec(ctx, tid, sv_from_cstr(name), false, true, ms, 8, 0);
    for (uint32_t i = 0; i < n; ++i) {
        if ((ms[i].kind != TC_MEM_VAR && ms[i].kind != TC_MEM_LET) || !ms[i].type) continue;
        TcSubst sub = {.self_type = wrapper};
        const TcTypeDef *td = &ctx->typedefs[tid];
        for (uint32_t g = 0; g < td->gen_param_count && g < wrapper->as.nominal.type_arg_count; ++g)
            tc_subst_add(&sub, td->gen_params[g].id, wrapper->as.nominal.type_args[g]);
        *out = ms[i];
        out->type = out->ret_type = tc_subst(ctx, ms[i].type, &sub, 0);
        return true;
    }
    return false;
}

/* An attribute such as @Name that no declaration explains. It can be a
 * wrapper with a value of its own, or a macro. */
bool tc_has_unread_attribute(TcContext *ctx, const AstAttrList *attrs) {
    for (uint32_t i = 0; attrs && i < attrs->count; ++i) {
        StrView name = attrs->items[i].name;
        TcNameRef ref;
        if (name.len > 1u && isupper((unsigned char)name.ptr[1]) && !sv_eq_cstr(name, "@MainActor") &&
            !memchr(name.ptr, '.', name.len) &&
            !tc_lookup_type(ctx, sv_make(name.ptr + 1, name.len - 1u), &ref)) return true;
    }
    return false;
}

/* What an assignment to a property needs: nothing can assign it, a mutable
 * base, or only a readable one. The library tables often do not say whether
 * there is a setter, nor whether it mutates; that never proves an error. */
TcIndexAccess tc_property_access(TcContext *ctx, const TcMemberDef *m, uint32_t tid) {
    if (m->wrapping) return m->wrapping->access;
    for (uint32_t i = 0; m->ast_decl && i < m->ast_decl->attrs.count; ++i) {
        /* A wrapper or macro that could not be read may supply any setter. */
        StrView name = m->ast_decl->attrs.items[i].name;
        if (name.len > 1u && isupper((unsigned char)name.ptr[1]) && !sv_eq_cstr(name, "@MainActor") &&
            m->is_mutable && tc_find_typedef_idx(ctx, sv_make(name.ptr + 1, name.len - 1u)) == TC_NO_INDEX)
            return TC_INDEX_REF_SET;
    }
    if (m->setter_unknown) return TC_INDEX_REF_SET;
    TcNomKind kind = tid < ctx->typedef_count ? ctx->typedefs[tid].kind : TC_NOM_STRUCT;
    bool reference = m->is_static || kind == TC_NOM_CLASS || kind == TC_NOM_ACTOR;
    const AstDecl *d = m->ast_decl;
    for (uint32_t b = 0; d && d->kind == DECL_VAR && b < d->as.var_decl.binding_count; ++b) {
        const AstPatternBinding *pb = &d->as.var_decl.bindings[b];
        if (!pb->pattern || pb->pattern->kind != PAT_IDENT || !sv_eq(pb->pattern->as.ident.name, m->name))
            continue;
        for (uint32_t i = 0; i < pb->accessor_count; ++i) {
            const AstAccessor *a = &pb->accessors[i];
            if (tc_accessor_writes(a) && (a->mods & MOD_NONMUTATING)) reference = true;
        }
    }
    if (!m->is_mutable) return TC_INDEX_GET;
    return reference ? TC_INDEX_REF_SET : TC_INDEX_SET;
}

/* A wrapper can replace wrappedValue by a static subscript that receives the
 * enclosing object. Then the setter of that subscript decides. */
static bool enclosing_access(TcContext *ctx, uint32_t tid, TcIndexAccess *access) {
    TcMemberDef ms[8];
    uint32_t n = tc_collect_members_rec(ctx, tid, sv_from_cstr("subscript"), true, false, ms, 8, 0);
    for (uint32_t i = 0; i < n; ++i) {
        if (!ms[i].param_count || !sv_eq_cstr(ms[i].params[0].label, "_enclosingInstance")) continue;
        *access = TC_INDEX_REF_SET;
        if (ms[i].ast_decl && tc_subscript_access(ctx, tc_mk_any(ctx), ms[i].ast_decl, 0) == TC_INDEX_GET)
            *access = TC_INDEX_GET;
        return true;
    }
    return false;
}

/* Setting x reads every wrapper but the innermost, whose setter runs. If that
 * setter mutates, the changed wrapper is stored back one level out. */
static TcIndexAccess wrapping_access(TcContext *ctx, const TcWrapping *w) {
    TcIndexAccess access;
    if (w->count == 1 && enclosing_access(ctx, w->levels[0].tid, &access)) return access;
    access = TC_INDEX_SET;
    for (uint32_t i = w->count; i-- && access == TC_INDEX_SET;)
        access = tc_property_access(ctx, &w->levels[i].property, w->levels[i].tid);
    return access;
}

TcWrapping *tc_open_wrapping(TcContext *ctx, const AstAttrList *attrs, TcType *value) {
    TcWrapLevel levels[8];
    uint32_t count = 0;
    for (uint32_t i = 0; i < attrs->count && count < 8u; ++i) {
        uint32_t tid;
        if (!tc_attribute_is_wrapper(ctx, &attrs->items[i], &tid)) continue;
        TcWrapLevel *l = &levels[count];
        *l = (TcWrapLevel){.attr = &attrs->items[i], .tid = tid};
        l->type = attribute_type(ctx, l->attr, tid);
        l->tid = l->type->as.nominal.type_def_idx;
        if (l->tid >= ctx->typedef_count || !wrapper_property(ctx, l->type, l->tid, "wrappedValue", &l->property))
            return NULL;
        ++count;
    }
    if (!count) return NULL;
    TcWrapping *w = ARENA_ALLOC(&ctx->arena, TcWrapping);
    memset(w, 0, sizeof(*w));
    w->count = count;
    w->levels = ARENA_ALLOC_N(&ctx->arena, TcWrapLevel, count);
    memcpy(w->levels, levels, count * sizeof(*levels));
    w->value = value;
    w->matches = true;
    for (uint32_t i = 0; i < count; ++i) {
        TcType *held = i + 1u < count ? w->levels[i + 1u].type : value;
        if (!tc_unify(ctx, w->levels[i].property.type, held, NULL)) w->matches = false;
        w->from_source |= ctx->typedefs[w->levels[i].tid].ast_decl != NULL;
        w->from_library |= ctx->typedefs[w->levels[i].tid].ast_decl == NULL;
        w->is_generic |= ctx->typedefs[w->levels[i].tid].gen_param_count != 0;
    }
    w->access = wrapping_access(ctx, w);
    if (wrapper_property(ctx, w->levels[0].type, w->levels[0].tid, "projectedValue", &w->projection))
        w->projected = w->projection.type;
    return w;
}

/* The parameters of an initializer other than `skip` must all have defaults. */
static bool wrapper_init(TcContext *ctx, uint32_t tid, const char *label) {
    TcMemberDef ms[TC_MAX_OVERLOAD_CANDS];
    uint32_t n = tc_collect_members_rec(ctx, tid, sv_from_cstr("init"), true, true, ms, TC_MAX_OVERLOAD_CANDS, 0);
    for (uint32_t i = 0; i < n; ++i) {
        if (ms[i].kind != TC_MEM_INIT) continue;
        bool usable = true, found = label == NULL;
        for (uint32_t p = 0; p < ms[i].param_count; ++p) {
            const TcFuncParamInfo *param = &ms[i].params[p];
            if (label && sv_eq_cstr(param->label, label)) found = true;
            else if (!param->has_default && !param->is_sdk_optional_default) usable = false;
        }
        if (usable && found) return true;
    }
    return false;
}

/* Is there a value without an assignment: an initial value, arguments of the
 * attribute, or an initializer of the wrapper without parameters? */
bool tc_wrapping_has_default(TcContext *ctx, const TcWrapping *w, bool has_init) {
    if (has_init || w->levels[0].attr->has_args) return true;
    for (uint32_t i = 0; i < w->count; ++i)
        if (w->levels[i].attr->has_args || wrapper_init(ctx, w->levels[i].tid, NULL)) return true;
    return false;
}

/* A memberwise initializer takes the wrapped value when it alone can make the
 * wrapper, and otherwise the wrapper itself. */
static bool memberwise_takes_value(TcContext *ctx, const TcWrapping *w, bool has_init) {
    if (has_init) return true;
    if (w->levels[0].attr->has_args || wrapper_init(ctx, w->levels[0].tid, NULL)) return false;
    for (uint32_t i = 0; i < w->count; ++i)
        if (!wrapper_init(ctx, w->levels[i].tid, "wrappedValue")) return false;
    return true;
}

/* Open the wrappers of all properties of one type and give the synthesized
 * memberwise initializer the parameters that follow from them. */
void tc_open_type_wrappers(TcContext *ctx, uint32_t tid) {
    if (ctx->typedefs[tid].is_builtin || ctx->typedefs[tid].is_from_sdk || ctx->typedefs[tid].is_from_rmod) return;
    if (tc_module_of_file(ctx, ctx->typedefs[tid].file) != ctx->reading) return;
    uint32_t saved = tc_push_gen_params(ctx, ctx->typedefs[tid].gen_params, ctx->typedefs[tid].gen_param_count);
    TcType *self = ctx->cur_self_type;
    ctx->cur_self_type = tc_build_owner_self_type(ctx, &ctx->typedefs[tid], tid);
    for (uint32_t i = 0; i < ctx->typedefs[tid].member_count; ++i) {
        TcMemberDef m = ctx->typedefs[tid].members[i];
        if (m.kind != TC_MEM_VAR || m.is_computed || m.wrapping || !m.ast_decl || !m.ast_decl->attrs.count) continue;
        ctx->cur_file = m.file;
        TcWrapping *w = tc_open_wrapping(ctx, &m.ast_decl->attrs, m.type);
        if (!w) continue;
        if (!w->matches && !w->from_library && !w->is_generic)
            tc_diag_emit(ctx, TC_DIAG_ERROR, m.ast_decl->loc,
                         "property type '%s' does not match 'wrappedValue' type '%s'",
                         tc_ty_str(ctx, m.type), tc_ty_str(ctx, w->levels[w->count - 1u].property.type));
        TcTypeDef *td = &ctx->typedefs[tid];
        td->members[i].wrapping = w;
        td->members[i].is_mutable = w->access != TC_INDEX_GET;
        for (uint32_t k = 0; k < td->member_count; ++k) {
            TcMemberDef *init = &td->members[k];
            if (init->kind != TC_MEM_INIT || init->ast_decl || m.is_static) continue;
            for (uint32_t p = 0; p < init->param_count; ++p) {
                if (!sv_eq(init->params[p].label, m.name)) continue;
                bool takes_value = memberwise_takes_value(ctx, w, m.has_init_expr);
                init = &ctx->typedefs[tid].members[k];
                if (!takes_value) init->params[p].type = w->levels[0].type;
                bool defaulted = tc_wrapping_has_default(ctx, w, m.has_init_expr);
                init = &ctx->typedefs[tid].members[k];
                init->params[p].has_default = defaulted;
            }
            td = &ctx->typedefs[tid];
        }
    }
    ctx->cur_self_type = self;
    tc_pop_gen_params(ctx, saved);
}

/* `A(wrappedValue: B(wrappedValue: value, b), a)`, or NULL if one of the
 * wrappers gets neither a value nor arguments. */
static AstExpr *initial_storage(TcContext *ctx, const TcWrapping *w, const AstExpr *value) {
    AstExpr *inner = (AstExpr *)(uintptr_t)value;
    for (uint32_t i = w->count; i--;) {
        const TcWrapLevel *l = &w->levels[i];
        if (!inner && !l->attr->has_args) {
            if (i && !wrapper_init(ctx, l->tid, NULL)) continue;
            if (!i) return NULL;
        }
        AstExpr *call = attribute_call(ctx, l->attr);
        if (!call) return NULL;
        if (inner) {
            AstCallArg *args = ARENA_ALLOC_N(&ctx->arena, AstCallArg, call->as.call.arg_count + 1u);
            args[0] = (AstCallArg){sv_from_cstr("wrappedValue"), inner, inner->loc};
            if (call->as.call.arg_count)
                memcpy(args + 1, call->as.call.args, call->as.call.arg_count * sizeof(*args));
            call->as.call.args = args;
            ++call->as.call.arg_count;
        }
        inner = call;
    }
    return inner;
}

/* Literals of a type found by a trial take their default types, because the
 * trial does not queue them for the end of the check. */
void tc_default_type_literals(TcContext *ctx, TcType *type, SrcLoc loc, unsigned depth) {
    type = tc_resolve(ctx, type);
    if (depth > 16u) return;
    for (uint32_t i = 0; type->opaque && i < type->opaque->arg_count; ++i)
        tc_default_type_literals(ctx, type->opaque->args[i], loc, depth + 1u);
    switch (type->kind) {
        case TC_TY_VAR: tc_default_literal(ctx, type->as.var.id, loc); break;
        case TC_TY_OPTIONAL: case TC_TY_ARRAY: case TC_TY_SET: case TC_TY_METATYPE:
            tc_default_type_literals(ctx, type->as.inner, loc, depth + 1u);
            break;
        case TC_TY_DICT:
            tc_default_type_literals(ctx, type->as.dict.key, loc, depth + 1u);
            tc_default_type_literals(ctx, type->as.dict.val, loc, depth + 1u);
            break;
        case TC_TY_TUPLE:
            for (uint32_t i = 0; i < type->as.tuple.count; ++i)
                tc_default_type_literals(ctx, type->as.tuple.elems[i].type, loc, depth + 1u);
            break;
        case TC_TY_NOMINAL:
            for (uint32_t i = 0; i < type->as.nominal.type_arg_count; ++i)
                tc_default_type_literals(ctx, type->as.nominal.type_args[i], loc, depth + 1u);
            break;
        case TC_TY_FUNC: tc_default_type_literals(ctx, type->as.func.ret, loc, depth + 1u); break;
        default: break;
    }
}

/* Fix the arguments of the wrappers by a trial of the full initializer. A
 * failed one leaves no trace: the signatures of a library are not exact. */
static void try_initial_storage(TcContext *ctx, TcWrapping *w, const AstExpr *storage) {
    uint32_t mark = tc_trail_mark(ctx);
    bool silent = ctx->silent, failed = ctx->spec_had_error;
    int32_t cost = ctx->spec_cost;
    ctx->silent = true;
    ctx->spec_had_error = false;
    TcType *made = tc_check_expr(ctx, storage, w->levels[0].type, false);
    int32_t c = 0;
    bool ok = !ctx->spec_had_error && !tc_type_has_unknown(ctx, made, 0) &&
              tc_assignable(ctx, made, w->levels[0].type, &c);
    if (ok) tc_default_type_literals(ctx, w->value, storage->loc, 0);
    if (!ok || ctx->spec_had_error) tc_trail_rollback(ctx, mark);
    ctx->silent = silent;
    ctx->spec_had_error = failed;
    ctx->spec_cost = cost;
}

/* Check the initial value together with the arguments of the attributes. The
 * type of a property without annotation follows from either of them. */
void tc_check_wrapped_value(TcContext *ctx, TcWrapping *w, const AstPatternBinding *b) {
    bool args = false, typed = tc_resolve(ctx, w->value)->kind != TC_TY_VAR;
    for (uint32_t i = 0; i < w->count; ++i) args |= w->levels[i].attr->has_args;
    if (args && (!w->from_library || (!typed && !b->init))) {
        AstExpr *storage = initial_storage(ctx, w, b->init);
        if (storage && w->from_library) {
            try_initial_storage(ctx, w, storage);
        } else if (storage) {
            uint32_t errors = ctx->error_count, first = ctx->deferred_count;
            TcType *made = tc_check_expr(ctx, storage, w->levels[0].type, false);
            int32_t c = 0;
            bool fits = tc_assignable(ctx, made, w->levels[0].type, &c);
            if (!typed) {
                tc_finish_literals(ctx, first);
                if (ctx->silent) tc_default_type_literals(ctx, w->value, storage->loc, 0);
            }
            if (!fits)
                tc_diag_emit(ctx, TC_DIAG_ERROR, storage->loc,
                             "cannot convert value of type '%s' to specified type '%s'",
                             tc_ty_str(ctx, made), tc_ty_str(ctx, w->levels[0].type));
            if (!b->init || ctx->error_count != errors || tc_resolve(ctx, made)->kind != TC_TY_ERROR) return;
        }
    }
    if (!b->init) return;
    TcType *it = tc_check_binding_value(ctx, b, typed ? w->value : NULL);
    int32_t c = 0;
    if (ctx->silent && !typed) tc_default_type_literals(ctx, it, b->init->loc, 0);
    if (!tc_assignable(ctx, it, w->value, &c))
        tc_diag_emit(ctx, TC_DIAG_ERROR, b->init->loc,
                     "cannot convert value of type '%s' to specified type '%s'",
                     tc_ty_str(ctx, it), tc_ty_str(ctx, w->value));
}

/* `_x` and `$x` next to a wrapped local variable or parameter named x. */
void tc_scope_add_wrapping(TcContext *ctx, const TcWrapping *w, StrView name, bool storage_mutable) {
    char *text = ARENA_ALLOC_N(&ctx->arena, char, name.len + 1u);
    memcpy(text + 1, name.ptr, name.len);
    text[0] = '_';
    tc_scope_add_var(ctx, sv_make(text, name.len + 1u), w->levels[0].type, storage_mutable);
    if (!w->projected) return;
    text[0] = '$';
    TcIndexAccess access = tc_property_access(ctx, &w->projection, w->levels[0].tid);
    tc_scope_add_var(ctx, sv_make(text, name.len + 1u), w->projected,
                     access == TC_INDEX_REF_SET || (access == TC_INDEX_SET && storage_mutable));
}

/* The wrappers of a declared parameter around its type at one use. */
TcWrapping *tc_param_wrapping(TcContext *ctx, const AstDecl *decl, uint32_t index, TcType *type) {
    if (!decl || (decl->kind != DECL_FUNC && decl->kind != DECL_INIT && decl->kind != DECL_SUBSCRIPT) ||
        index >= decl->as.func_decl.param_count || !decl->as.func_decl.params[index].attrs.count) return NULL;
    return tc_open_wrapping(ctx, &decl->as.func_decl.params[index].attrs, type);
}

/* `$label:` passes the projected value to the parameter `label`. */
bool tc_projected_label(StrView written, StrView label) {
    if (written.len < 2 || written.ptr[0] != '$') return false;
    StrView rest = sv_make(written.ptr + 1, written.len - 1);
    return label.len ? sv_eq(rest, label) : sv_eq_cstr(rest, "_");
}
