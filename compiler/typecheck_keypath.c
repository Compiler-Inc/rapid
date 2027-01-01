#define _POSIX_C_SOURCE 200809L

#include "typecheck_image.h"
#include "typecheck_internal.h"

/* Key paths. */

static int rank_of_name(StrView n) {
    if (sv_eq_cstr(n, "AnyKeyPath")) return 0;
    if (sv_eq_cstr(n, "PartialKeyPath")) return 1;
    if (sv_eq_cstr(n, "KeyPath")) return 2;
    if (sv_eq_cstr(n, "WritableKeyPath")) return 3;
    if (sv_eq_cstr(n, "ReferenceWritableKeyPath")) return 4;
    return -1;
}

int tc_keypath_rank(const TcContext *ctx, const TcType *type) {
    if (type->kind != TC_TY_NOMINAL) return -1;
    const uint32_t tid = type->as.nominal.type_def_idx;
    const StrView module = tid < ctx->typedef_count ? ctx->typedefs[tid].module : type->as.nominal.module;
    return sv_eq_cstr(module, "Swift") ? rank_of_name(type->as.nominal.name) : -1;
}

TcType *tc_mk_keypath_type(TcContext *ctx, const char *name, TcType *root, TcType *val) {
    StrView sv = sv_from_cstr(name), module = sv_from_cstr("Swift");
    uint32_t tid = tc_find_typedef_idx_in_mod(ctx, module, sv);
    TcType *args[2] = { root, val };
    return tc_mk_nominal(ctx, module, sv, args, 2, tid);
}

TcType *tc_keypath_class(TcContext *ctx, TcType *path) {
    path = tc_unwrap_alias(ctx, tc_resolve(ctx, path));
    TcType *bound = ctx->opts.image && path->kind == TC_TY_GEN_PARAM ? tc_image_class_bound(ctx, path) : NULL;
    return bound ? tc_unwrap_alias(ctx, tc_resolve(ctx, bound)) : path;
}

/* Captured indices must be Hashable. A key path can additionally be
 * Sendable when every capture is Sendable. Inspect conditional collection
 * conformances here because a bare generic parameter needs a real bound. */
static bool index_conforms(TcContext *ctx, TcType *type, const char *proto, unsigned depth) {
    if (!type || depth > 16) return false;
    type = tc_unwrap_alias(ctx, tc_resolve(ctx, type));
    if (type->kind == TC_TY_GEN_PARAM) return tc_gen_param_satisfies_proto(ctx, type, proto);
    if (type->kind == TC_TY_OPTIONAL || type->kind == TC_TY_ARRAY || type->kind == TC_TY_SET)
        return index_conforms(ctx, type->as.inner, proto, depth + 1);
    if (type->kind == TC_TY_DICT)
        return index_conforms(ctx, type->as.dict.key, proto, depth + 1) &&
               index_conforms(ctx, type->as.dict.val, proto, depth + 1);
    if (type->kind == TC_TY_ANY) return false;
    if (type->kind == TC_TY_FUNC) return !strcmp(proto, "Sendable") && type->as.func.is_sendable;
    if (type->kind == TC_TY_TUPLE) return false;
    TcType *bound = tc_binary_range_bound(ctx, type);
    if (bound) return index_conforms(ctx, bound, proto, depth + 1);
    if (tc_check_type_conforms(ctx, type, sv_from_cstr(proto), 0)) return true;
    if (strcmp(proto, "Sendable") || type->kind != TC_TY_NOMINAL) return false;

    /* Non-resilient value declarations infer Sendable from their stored
     * properties and enum payloads under the declaration's constraints. */
    uint32_t tid = type->as.nominal.type_def_idx;
    if (tid >= ctx->typedef_count) return false;
    TcTypeDef td = ctx->typedefs[tid];
    if (td.kind == TC_NOM_ACTOR) return true;
    if (!td.ast_decl || (td.kind != TC_NOM_STRUCT && td.kind != TC_NOM_ENUM)) return false;
    if (td.ast_decl->mods & MOD_PUBLIC) {
        bool frozen = false;
        for (uint32_t i = 0; i < td.ast_decl->attrs.count; ++i) {
            StrView name = td.ast_decl->attrs.items[i].name;
            if (sv_eq_cstr(name, "@frozen") || sv_eq_cstr(name, "frozen")) frozen = true;
        }
        if (!frozen) return false;
    }
    uint32_t saved = tc_push_gen_params(ctx, td.gen_params, td.gen_param_count);
    bool ok = true;
    for (uint32_t i = 0; ok && i < td.member_count; ++i) {
        const TcMemberDef *m = &td.members[i];
        if (m->kind == TC_MEM_CASE) {
            for (uint32_t j = 0; ok && j < m->param_count; ++j)
                ok = index_conforms(ctx, m->params[j].type, proto, depth + 1);
        } else if (!m->is_static && !m->is_computed &&
                   (m->kind == TC_MEM_VAR || m->kind == TC_MEM_LET)) {
            ok = index_conforms(ctx, m->type, proto, depth + 1);
        }
    }
    tc_pop_gen_params(ctx, saved);
    return ok;
}

/* `private(set)` reaches as far as the type, what stands in it and its extensions in the same file. */
static bool setter_is_hidden(const TcContext *ctx, const TcMemberDef *m) {
    const AstDecl *d = m->ast_decl;
    if (!d || m->image_id || !(d->mods & (MOD_PRIVATE_SET | MOD_FILEPRIV_SET))) return false;
    if (m->file != ctx->cur_file) return true;
    return !(d->mods & MOD_FILEPRIV_SET) && !tc_stands_in(ctx, m->owner_type_idx);
}

/* Writability follows the selected overload. An immutable intermediate
 * value can still lead to a class property or a nonmutating setter. */
static bool keypath_member_access(TcContext *ctx, const TcMemberDef *m, uint32_t tid,
                                  SrcLoc loc, TcIndexAccess *access) {
    bool mutable = m->is_mutable;
    bool reference = ctx->typedefs[tid].kind == TC_NOM_CLASS || tc_sets_object(ctx, m->owner_type_idx + 1u);
    bool effectful = m->is_async || m->is_throws;
    const AstDecl *d = m->ast_decl;
    const AstAccessor *accessors = NULL;
    uint32_t count = 0;
    if (d && d->kind == DECL_SUBSCRIPT) {
        accessors = d->as.func_decl.accessors;
        count = d->as.func_decl.accessor_count;
    } else if (d && d->kind == DECL_VAR) {
        for (uint32_t i = 0; i < d->as.var_decl.binding_count; ++i) {
            const AstPatternBinding *binding = &d->as.var_decl.bindings[i];
            if (!binding->pattern || binding->pattern->kind != PAT_IDENT ||
                !sv_eq(binding->pattern->as.ident.name, m->name)) continue;
            accessors = binding->accessors;
            count = binding->accessor_count;
            break;
        }
    }
    for (uint32_t i = 0; i < count; ++i) {
        const AstAccessor *a = &accessors[i];
        if (tc_accessor_reads(a)) {
            if (a->is_async || a->is_throws || (a->mods & MOD_MUTATING)) effectful = true;
        } else if (tc_accessor_writes(a)) {
            mutable = true;
            if (a->mods & MOD_NONMUTATING) reference = true;
        }
    }
    if (effectful) {
        tc_diag_emit(ctx, TC_DIAG_ERROR, loc, "key path getter cannot be async, throwing or mutating");
        return false;
    }
    *access = !mutable || setter_is_hidden(ctx, m) ? TC_INDEX_GET : reference ? TC_INDEX_REF_SET : TC_INDEX_SET;
    return true;
}

static bool takes_labels(const TcMemberDef *m, const AstCallArg *args, uint32_t count) {
    if (m->param_count < count) return false;
    for (uint32_t i = 0; i < count; ++i) {
        StrView want = m->params[i].label;
        if (sv_eq_cstr(want, "_") ? args[i].label.len != 0 : !sv_eq(want, args[i].label)) return false;
    }
    return true;
}

/* A subscript with labels from an extension of a protocol, for a type whose
 * own subscripts were found first and have none. */
static uint32_t add_labelled_subscripts(TcContext *ctx, TcType *base, uint32_t tid, const AstCallArg *args,
                                        uint32_t count, TcMemberDef *out, uint32_t n) {
    if (!count || !args[0].label.len) return n;
    for (uint32_t i = 0; i < n; ++i) if (takes_labels(&out[i], args, count)) return n;
    for (uint32_t p = 0, types = ctx->typedef_count; p < types; ++p) {
        if (p == tid || ctx->typedefs[p].kind != TC_NOM_PROTOCOL) continue;
        for (uint32_t k = 0; k < ctx->typedefs[p].member_count && n < TC_MAX_OVERLOAD_CANDS; ++k) {
            const TcMemberDef *m = &ctx->typedefs[p].members[k];
            if (m->kind == TC_MEM_SUBSCRIPT && !m->is_static && m->ast_decl && takes_labels(m, args, count) &&
                tc_check_type_conforms(ctx, base, ctx->typedefs[p].name, 0)) out[n++] = ctx->typedefs[p].members[k];
        }
    }
    return n;
}

/* items[...] passes the operator itself. */
bool tc_unbounded_range_arg(const AstCallArg *args, uint32_t count) {
    if (count != 1 || args[0].label.len) return false;
    const AstExpr *e = args[0].value;
    if (e->kind == EXPR_IDENT) return sv_eq_cstr(e->as.ident.name, "...");
    return e->kind == EXPR_PREFIX && !e->as.op_expr.rhs && sv_eq_cstr(e->as.op_expr.op, "...");
}

/* The ordinary and key path forms share overload resolution. A declared
 * subscript with a keyPath: label may coexist with the universal form. */
TcType *tc_declared_subscript(TcContext *ctx, TcType *base, const AstCallArg *args,
                                   uint32_t count, SrcLoc loc, TcType *expected,
                                   TcIndexSelection *capture, bool allow_fallback) {
    bool of_type = base->kind == TC_TY_METATYPE;
    if (of_type) base = tc_unwrap_alias(ctx, tc_resolve(ctx, base->as.inner));
    uint32_t tid = tc_get_type_def_for_type(ctx, base);
    if (tid == TC_NO_INDEX) return NULL;
    TcMemberDef members[TC_MAX_OVERLOAD_CANDS];
    uint32_t n = tc_collect_members_rec(ctx, tid, sv_from_cstr("subscript"), of_type, !of_type,
                                        members, TC_MAX_OVERLOAD_CANDS, 0);
    if (!of_type) n = add_labelled_subscripts(ctx, base, tid, args, count, members, n);
    /* The positions and ranges of an array or a string follow from its
     * associated types, better than from a table that has no labels. */
    if (ctx->typedefs[tid].is_builtin && count && !args[0].label.len && tc_indexed_collection(ctx, base, "Collection")) {
        uint32_t kept = 0;
        for (uint32_t i = 0; i < n; ++i) {
            StrView label = members[i].param_count ? members[i].params[0].label : sv_empty();
            bool written = !members[i].is_from_sdk || !label.len || sv_eq_cstr(label, "_") || sv_eq_cstr(label, "dynamicMember");
            if (written) members[kept++] = members[i];
        }
        n = kept;
    }
    if (allow_fallback && base->kind == TC_TY_ARRAY && ctx->opts.sdk_v2 && count == 1 && !args[0].label.len) {
        /* What a position or range does not find, as with a set of ranges. */
        StrView collection = sv_from_cstr("Collection");
        uint32_t from = tc_find_typedef_idx(ctx, collection);
        if (from == TC_NO_INDEX || ctx->typedefs[from].is_builtin)
            from = tc_sdk_find_and_register_type(ctx, sv_from_cstr("Swift"), collection);
        n += tc_collect_members_rec(ctx, from, sv_from_cstr("subscript"), false, true, members + n,
                                    TC_MAX_OVERLOAD_CANDS - n, 0);
    }
    if (!n) return NULL;
    if (!(n = tc_usable_members(ctx, base, members, n, loc))) return tc_mk_error(ctx);
    TcSpecCand *choices = TC_SCRATCH_N(ctx, TcSpecCand, n);
    bool viable = !allow_fallback;
    const bool may_lack = tc_optional_requirement(ctx, members, n, tid);
    if (may_lack) expected = NULL;
    for (uint32_t i = 0; i < n; ++i) {
        choices[i] = tc_member_to_cand(ctx, &members[i], base, tid, "subscript");
        if (!viable && tc_match_and_check_candidate(ctx, &choices[i], args, count, NULL, 0, expected))
            viable = true;
    }
    if (!viable) return NULL;
    TcType *value = tc_resolve_overload(ctx, "subscript", choices, n, args, count, NULL, 0,
                                        expected, loc, capture);
    if (capture && capture->candidate) {
        const TcMemberDef *selected = &members[capture->candidate - choices];
        if (!keypath_member_access(ctx, selected, tid, loc, &capture->access)) return tc_mk_error(ctx);
    }
    return may_lack && tc_resolve(ctx, value)->kind != TC_TY_ERROR ? tc_mk_opt(ctx, value) : value;
}

/* A call can yield a range instead of a position. Try its contextual
 * index first, without recursively trialing every nested subscript. */
TcType *tc_collection_position(TcContext *ctx, const AstExpr *arg, TcType *index) {
    if (arg->kind == EXPR_CALL) return tc_check_expr_with_hint(ctx, arg, index);
    return tc_check_expr(ctx, arg, index, false);
}

/* Using a member of `[]` or `[:]` settles that it is an array or a dictionary.
 * The uses decide what is in it. */
TcType *tc_open_collection(TcContext *ctx, TcType *base) {
    if (base->kind != TC_TY_VAR) return base;
    TcLitKind literal = ctx->tvars[base->as.var.id].lit_kind;
    if (literal != TC_LIT_EMPTY_ARRAY && literal != TC_LIT_EMPTY_DICT) return base;
    TcType *item = tc_mk_tvar(ctx, TC_LIT_NONE, false);
    ctx->tvars[item->as.var.id].open = true;
    TcType *whole = NULL;
    if (literal == TC_LIT_EMPTY_ARRAY) whole = tc_mk_array(ctx, item);
    else {
        TcType *key = tc_mk_tvar(ctx, TC_LIT_NONE, false);
        ctx->tvars[key->as.var.id].open = true;
        whole = tc_mk_dict(ctx, key, item);
    }
    tc_trail_push(ctx, base->as.var.id);
    ctx->tvars[base->as.var.id].bound = whole;
    return whole;
}

TcType *tc_indexed_value(TcContext *ctx, TcType *base, const AstCallArg *args, uint32_t count,
                         SrcLoc loc, TcType *expected, TcType *index, TcIndexSelection *capture) {
    base = tc_open_collection(ctx, base);
    if (ctx->opts.image && base->kind == TC_TY_VAR && ctx->tvars[base->as.var.id].lit_kind != TC_LIT_NONE)
        base = tc_literal_default(ctx, base);
    uint32_t type = tc_get_type_def_for_type(ctx, base);
    if (base->kind != TC_TY_DICT && (type == TC_NO_INDEX || !ctx->typedefs[type].ast_decl) && tc_unbounded_range_arg(args, count)) {
        /* items[...] is all of them. */
        TcType *whole = tc_project_type(ctx, base, sv_from_cstr("SubSequence"));
        if (whole) return whole;
        if (type != TC_NO_INDEX && ctx->typedefs[type].is_from_sdk) return tc_mk_unknown(ctx);
    }
    if (ctx->opts.image && !index && (base->kind == TC_TY_ARRAY || base->kind == TC_TY_DICT)) {
        /* The library declares them. What fits none of these is looked at below, for the message. */
        TcType *value = tc_declared_subscript(ctx, base, args, count, loc, expected, capture, true);
        if (value) return value;
    }
    TcType *position = NULL;
    if (base->kind != TC_TY_ARRAY && base->kind != TC_TY_DICT) {
        /* A collection of the source writes the subscript for one position.
         * The one for a range of positions comes with the protocol. */
        uint32_t tid = count == 1 && !index && !args[0].label.len && base->kind == TC_TY_NOMINAL
                     ? tc_get_type_def_for_type(ctx, base) : TC_NO_INDEX;
        if (tid != TC_NO_INDEX && ctx->typedefs[tid].ast_decl && ctx->typedefs[tid].kind != TC_NOM_PROTOCOL &&
            tc_check_type_conforms(ctx, base, sv_from_cstr("Collection"), 0))
            position = tc_project_type(ctx, base, sv_from_cstr("Index"));
        TcType *value = tc_declared_subscript(ctx, base, args, count, loc, expected, capture, position != NULL);
        if (value) return value;
    }
    bool dict = base->kind == TC_TY_DICT;
    bool with_default = dict && count == 2 && sv_eq_cstr(args[1].label, "default");
    TcType *key = dict ? base->as.dict.key : position ? position : tc_indexed_collection(ctx, base, "Collection")
                ? tc_project_type(ctx, base, sv_from_cstr("Index")) : NULL;
    uint32_t owner = key ? TC_NO_INDEX : tc_get_type_def_for_type(ctx, base);
    /* Any imported class can answer, and headers name subscripts as methods. */
    if (!key && ((base->kind == TC_TY_ANY && (base->exist & TC_EXIST_ANY_OBJECT)) ||
                 (owner < ctx->typedef_count && ctx->typedefs[owner].sdk_v2_objc_idx != TC_NO_INDEX))) {
        TcType *none = tc_mk_error(ctx);
        for (uint32_t i = 0; i < count; ++i) (void)tc_check_expr(ctx, args[i].value, none, false);
        return tc_mk_unknown(ctx);
    }
    if (!key) {
        uint32_t tid = tc_get_type_def_for_type(ctx, base);
        bool objc = tid != TC_NO_INDEX && ctx->typedefs[tid].is_from_sdk && ctx->typedefs[tid].sdk_v2_objc_idx != TC_NO_INDEX;
        /* Some library types get their subscripts under another name, as LazyMapCollection. */
        if (objc || (tid != TC_NO_INDEX && ctx->typedefs[tid].is_from_sdk && base->kind == TC_TY_NOMINAL &&
                     base->as.nominal.type_arg_count) || (base->kind == TC_TY_VAR && ctx->tvars[base->as.var.id].lit_kind == TC_LIT_NONE)) {
            /* The headers write a subscript as a method, and the type of a
             * property without an annotation can still be unknown. */
            for (uint32_t i = 0; i < count; ++i) (void)tc_check_expr(ctx, args[i].value, tc_mk_error(ctx), false);
            return tc_mk_unknown(ctx);
        }
        if (base->kind == TC_TY_ERROR) {
            for (uint32_t i = 0; i < count; ++i) (void)tc_check_expr(ctx, args[i].value, tc_mk_error(ctx), false);
            return tc_mk_unknown(ctx);
        }
        tc_diag_emit(ctx, TC_DIAG_ERROR, loc, "value of type '%s' has no subscripts", tc_ty_str(ctx, base));
        return tc_mk_error(ctx);
    }
    if ((count != 1 && !with_default) || args[0].label.len) {
        TcType *value = tc_declared_subscript(ctx, base, args, count, loc, expected, capture, true);
        if (value) return value;
        tc_diag_emit(ctx, TC_DIAG_ERROR, loc, "no matching subscript for type '%s'", tc_ty_str(ctx, base));
        return tc_mk_error(ctx);
    }

    if (!dict && !index && tc_unbounded_range_arg(args, count)) {
        TcType *whole = tc_project_type(ctx, base, sv_from_cstr("SubSequence"));
        return whole ? whole : tc_mk_unknown(ctx);
    }
    TcType *actual = index ? index : dict ? tc_check_expr(ctx, args[0].value, key, false)
                          : tc_collection_position(ctx, args[0].value, key);
    actual = tc_unwrap_alias(ctx, tc_resolve(ctx, actual));
    if (actual->kind == TC_TY_ERROR) return actual;
    TcType *range = dict ? NULL : tc_binary_range_bound(ctx, actual);
    bool slice = range != NULL;
    TcType *bound = slice ? range : actual;
    int32_t cost = 0;
    if (!tc_assignable(ctx, bound, key, &cost)) {
        TcType *value = index ? NULL : tc_declared_subscript(ctx, base, args, count, loc, expected, capture, true);
        if (value) return value;
        tc_diag_emit(ctx, TC_DIAG_ERROR, loc,
                     "cannot convert subscript index of type '%s' to '%s'",
                     tc_ty_str(ctx, bound), tc_ty_str(ctx, key));
        return tc_mk_error(ctx);
    }
    if (capture) {
        capture->access = tc_subscript_access(ctx, base, NULL, 0);
        capture->count = 1;
        capture->types = ARENA_ALLOC_N(&ctx->arena, TcType *, 1);
        capture->types[0] = slice ? actual : key;
    }
    if (dict) {
        if (!with_default) return tc_mk_opt(ctx, base->as.dict.val);
        if (capture) {
            /* The default value is passed as a closure. */
            tc_diag_emit(ctx, TC_DIAG_ERROR, loc, "key path subscript index must be Hashable");
            return tc_mk_error(ctx);
        }
        TcType *fallback = tc_check_expr(ctx, args[1].value, base->as.dict.val, false);
        if (!tc_assignable(ctx, fallback, base->as.dict.val, &cost)) {
            tc_diag_emit(ctx, TC_DIAG_ERROR, loc, "no matching dictionary subscript overload");
            return tc_mk_error(ctx);
        }
        return base->as.dict.val;
    }
    TcType *result = tc_project_type(ctx, base, sv_from_cstr(slice ? "SubSequence" : "Element"));
    if (result) return result;
    if (slice) return tc_iteration_type(ctx, "Slice", base);
    tc_diag_emit(ctx, TC_DIAG_ERROR, loc, "cannot infer collection subscript result");
    return tc_mk_error(ctx);
}

typedef struct KeyPathWalk {
    bool writable, reference, sendable;
    bool unsure;            /* writable only if a library property has a setter */
    const AstExpr *made;    /* of the last component, see TcIndexSelection */
} KeyPathWalk;

static void walk_access(KeyPathWalk *w, TcIndexAccess access) {
    if (access == TC_INDEX_GET) w->writable = w->unsure = false;
    if (access == TC_INDEX_REF_SET) {
        w->reference = w->writable = true;
        w->unsure = false;
    }
}

/* `lens[i]` where only the value that the lens shows has such a subscript. */
TcType *tc_dynamic_subscript(TcContext *ctx, TcType *base, const AstCallArg *args, uint32_t count, SrcLoc loc,
                             TcType *expected, TcIndexSelection *selection) {
    uint32_t tid = base->kind == TC_TY_NOMINAL ? tc_get_type_def_for_type(ctx, base) : TC_NO_INDEX;
    if (tid == TC_NO_INDEX || !count || sv_eq_cstr(args[0].label, "dynamicMember") ||
        sv_eq_cstr(args[0].label, "keyPath")) return NULL;
    TcMemberDef ms[TC_MAX_OVERLOAD_CANDS];
    uint32_t n = tc_collect_members_rec(ctx, tid, sv_from_cstr("subscript"), false, true, ms, TC_MAX_OVERLOAD_CANDS, 0);
    bool dynamic = false;
    for (uint32_t i = 0; i < n; ++i) {
        if (ms[i].param_count && sv_eq_cstr(ms[i].params[0].label, "dynamicMember")) {
            dynamic = true;
            continue;
        }
        /* Why a library subscript does not fit is not certain. */
        if (ctx->typedefs[tid].is_from_sdk) return NULL;
        TcSpecCand own = tc_member_to_cand(ctx, &ms[i], base, tid, "subscript");
        if (tc_match_and_check_candidate(ctx, &own, args, count, NULL, 0, NULL)) return NULL;
    }
    if (!dynamic) return NULL;
    AstKeyPathComp comp = {.kind = KEYPATH_SUBSCRIPT, .loc = loc, .args = (AstCallArg *)(uintptr_t)args,
                           .arg_count = count};
    return tc_dynamic_member(ctx, base, tid, &comp, false, false, expected, selection);
}

static TcType *keypath_subscript(TcContext *ctx, TcType *base, const AstKeyPathComp *comp,
                                 TcType *expected, KeyPathWalk *w, TcDeclRef *ref) {
    TcIndexSelection capture = {0};
    *ref = tc_named_ref(TC_REF_SUBSCRIPT, sv_from_cstr("subscript"));
    if (comp->arg_count > TC_MAX_ARGS) return tc_mk_unknown(ctx);
    TcType *value = tc_dynamic_subscript(ctx, base, comp->args, comp->arg_count, comp->loc, expected, &capture);
    if (!value)
        value = tc_indexed_value(ctx, base, comp->args, comp->arg_count, comp->loc, expected, NULL, &capture);
    if (capture.candidate) *ref = capture.candidate->ref;
    w->made = capture.made;
    if (value->kind == TC_TY_ERROR) return value;
    for (uint32_t i = 0; i < capture.count; ++i) {
        if (!index_conforms(ctx, capture.types[i], "Hashable", 0)) {
            tc_diag_emit(ctx, TC_DIAG_ERROR, comp->loc, "key path subscript index must be Hashable");
            return tc_mk_error(ctx);
        }
        if (!index_conforms(ctx, capture.types[i], "Sendable", 0)) w->sendable = false;
    }
    walk_access(w, capture.access);
    return value;
}

/* The members of a library type whose arguments are not types of this module
 * cannot be listed with certainty. */
static bool root_is_known(TcContext *ctx, TcType *base) {
    for (uint32_t i = 0; base->kind == TC_TY_NOMINAL && i < base->as.nominal.type_arg_count; ++i) {
        TcType *arg = tc_unwrap_alias(ctx, tc_resolve(ctx, base->as.nominal.type_args[i]));
        uint32_t tid = arg->kind == TC_TY_NOMINAL ? arg->as.nominal.type_def_idx : TC_NO_INDEX;
        if (tid >= ctx->typedef_count || !ctx->typedefs[tid].ast_decl) return false;
    }
    return true;
}

/* The use of a subscript that nobody has written. It has its own record of the call. */
static AstExpr *made_subscript(TcContext *ctx, const AstCallArg *args, uint32_t count, SrcLoc loc) {
    AstExpr *e = ARENA_ALLOC(&ctx->arena, AstExpr);
    memset(e, 0, sizeof(*e));
    e->kind = EXPR_SUBSCRIPT;
    e->loc = loc;
    e->as.call.args = (AstCallArg *)(uintptr_t)args;
    e->as.call.arg_count = count;
    return e;
}

void tc_keep_dynamic(TcContext *ctx, const AstExpr *expr, const AstExpr *base, AstExpr *made) {
    if (ctx->silent) return;
    TcExprMapSlot *slot = made ? tc_ensure_expr_slot(ctx, expr) : tc_expr_slot(ctx, expr);
    if (made) made->as.call.callee = (AstExpr *)(uintptr_t)base;
    if (slot) slot->replaced = made;
}

static StrView in_quotes(TcContext *ctx, StrView name) {
    char *text = ARENA_ALLOC_N(&ctx->arena, char, name.len + 2u);
    text[0] = text[name.len + 1u] = '"';
    memcpy(text + 1, name.ptr, name.len);
    return sv_make(text, name.len + 2u);
}

static bool returns_function(TcContext *ctx, const TcMemberDef *m) {
    return tc_unwrap_alias(ctx, tc_resolve(ctx, m->ret_type))->kind == TC_TY_FUNC;
}

static const void *key_of(const TcSpecCand *c) { return c->declaration ? (const void *)c->declaration : c->ref.library; }

static bool is_skipped(const TcContext *ctx, const TcSpecCand *cand, SrcLoc loc) {
    for (const TcDynamicChoice *c = ctx->dynamic_skipped; c; c = c->next)
        if (c->loc.offset == loc.offset && c->subscript == key_of(cand)) return true;
    return false;
}

static void note_choice(TcContext *ctx, const TcSpecCand *best, SrcLoc loc) {
    if (!ctx->dynamic_chosen) return;
    for (const TcDynamicChoice *c = *ctx->dynamic_chosen; c; c = c->next)
        if (c->subscript == key_of(best) && c->loc.offset == loc.offset) return;
    TcDynamicChoice *made = ARENA_ALLOC(&ctx->arena, TcDynamicChoice);
    *made = (TcDynamicChoice){key_of(best), loc, ctx->dynamic_depth, *ctx->dynamic_chosen};
    *ctx->dynamic_chosen = made;
}

/* Look up a member, or a subscript, through subscript(dynamicMember:). One
 * taking a key path applies when that path exists, and wins over one taking a
 * string. The selection describes the subscript. NULL means that there is no
 * such member. */
TcType *tc_dynamic_member(TcContext *ctx, TcType *base, uint32_t tid, const AstKeyPathComp *member, bool is_static,
                          bool is_called, TcType *expected, TcIndexSelection *selection) {
    if (tid >= ctx->typedef_count || ctx->dynamic_depth > 6u) return NULL;
    TcMemberDef ms[TC_MAX_OVERLOAD_CANDS];
    uint32_t n = tc_collect_members_rec(ctx, tid, sv_from_cstr("subscript"), is_static, !is_static,
                                        ms, TC_MAX_OVERLOAD_CANDS, 0);
    uint32_t count = 0;
    for (uint32_t i = 0; i < n; ++i)
        if (ms[i].kind == TC_MEM_SUBSCRIPT && ms[i].param_count &&
            sv_eq_cstr(ms[i].params[0].label, "dynamicMember")) ms[count++] = ms[i];
    if (!count) return NULL;
    /* An unknown root has any member, not the first one that some overload names. */
    if (ctx->typedefs[tid].is_from_sdk && tc_type_has_unknown(ctx, base, 0)) return tc_mk_unknown(ctx);
    /* Overloads that differ in the result only: a call needs a function. */
    uint32_t functions = 0;
    for (uint32_t i = 0; i < count; ++i) functions += returns_function(ctx, &ms[i]);
    if (!expected && functions && functions < count) {
        uint32_t kept = 0;
        for (uint32_t i = 0; i < count; ++i)
            if (returns_function(ctx, &ms[i]) == is_called) ms[kept++] = ms[i];
        count = kept;
    }
    AstKeyPathComp *comp = ARENA_ALLOC(&ctx->arena, AstKeyPathComp);
    *comp = *member;
    AstExpr *path = ARENA_ALLOC(&ctx->arena, AstExpr), *text = ARENA_ALLOC(&ctx->arena, AstExpr);
    memset(path, 0, sizeof(*path));
    memset(text, 0, sizeof(*text));
    path->kind = EXPR_KEYPATH;
    path->loc = text->loc = member->loc;
    path->as.keypath.comps = comp;
    path->as.keypath.comp_count = 1;
    text->kind = EXPR_STRING;
    text->as.lit = ctx->opts.image ? in_quotes(ctx, member->name.name) : member->name.name;
    TcSpecCand *choices = TC_SCRATCH_N(ctx, TcSpecCand, count);
    TcType *value = NULL;
    ++ctx->dynamic_depth;
    for (unsigned by_text = 0; by_text < (member->kind == KEYPATH_MEMBER ? 2u : 1u) && !value; ++by_text) {
        AstCallArg arg = {sv_from_cstr("dynamicMember"), by_text ? text : path, member->loc};
        uint32_t k = 0;
        bool viable = false, fits = false;
        uint32_t fitting = 0;
        for (uint32_t i = 0; i < count; ++i) {
            TcType *param = tc_unwrap_alias(ctx, tc_resolve(ctx, ms[i].params[0].type));
            bool takes_path = tc_keypath_rank(ctx, param) >= 0;
            if (takes_path == (by_text != 0)) continue;
            choices[k] = tc_member_to_cand(ctx, &ms[i], base, tid, "subscript");
            if (is_skipped(ctx, &choices[k], member->loc)) continue;
            /* The context can choose an overload, or convert the result afterwards. */
            const bool wanted = expected && tc_match_and_check_candidate(ctx, &choices[k], &arg, 1, NULL, 0, expected);
            const bool found = wanted || tc_match_and_check_candidate(ctx, &choices[k], &arg, 1, NULL, 0, NULL);
            fits |= wanted;
            viable |= found;
            fitting += found;
            ++k;
        }
        if (!viable) continue;
        const AstCallArg *args = memcpy(ARENA_ALLOC(&ctx->arena, AstCallArg), &arg, sizeof(arg));
        const AstExpr *around = ctx->current_expr;
        AstExpr *made = ctx->opts.image && !ctx->silent && selection ? made_subscript(ctx, args, 1, member->loc) : NULL;
        if (made) ctx->current_expr = made;
        if (selection) selection->made = made;
        value = tc_resolve_overload(ctx, "subscript", choices, k, args, 1, NULL, 0, fits ? expected : NULL, member->loc,
                                    selection);
        if (selection && selection->candidate) {
            const TcSpecCand *best = selection->candidate;
            selection->access = tc_subscript_access(ctx, base, best->declaration, best->ref.owner_type);
            for (uint32_t i = 0; !best->declaration && i < count; ++i)
                if (ms[i].library == best->ref.library)
                    selection->access = ms[i].is_mutable ? TC_INDEX_SET : TC_INDEX_GET;
            if (made) tc_record_decl(ctx, made, best->ref);
            if (fitting > 1u) note_choice(ctx, best, member->loc);
        } else if (selection) {
            selection->made = NULL;
        }
        ctx->current_expr = around;
    }
    --ctx->dynamic_depth;
    return !value && ctx->typedefs[tid].is_from_sdk && !root_is_known(ctx, base) ? tc_mk_unknown(ctx) : value;
}

/* Does the written name mean a type? The lookup must leave no report. */
static bool names_type(TcContext *ctx, const AstType *type) {
    bool silent = ctx->silent, failed = ctx->spec_had_error;
    ctx->silent = true;
    ctx->spec_had_error = false;
    TcType *found = tc_resolve(ctx, tc_resolve_ast_type(ctx, type));
    bool ok = !ctx->spec_had_error && found->kind != TC_TY_ERROR;
    ctx->silent = silent;
    ctx->spec_had_error = failed;
    return ok;
}

static bool has_property(TcContext *ctx, const AstType *type, StrView name) {
    if (!names_type(ctx, type)) return false;
    TcType *t = tc_unwrap_alias(ctx, tc_resolve(ctx, tc_resolve_ast_type(ctx, type)));
    if (t->kind == TC_TY_TUPLE) return true; /* there are no types in a tuple */
    uint32_t tid = tc_get_type_def_for_type(ctx, t);
    TcMemberDef m[1];
    return tid != TC_NO_INDEX && tc_collect_members_rec(ctx, tid, name, false, true, m, 1, 0);
}

/* The parser ends the root at the first dot or mark, so in `\A.B<C>.Type.d` the
 * names of nested types and of the metatype arrive as components, and so does
 * the mark of `\A?.d`. In `\A.?.d` it is no part of the type. */
static const AstType *keypath_root(TcContext *ctx, const AstExpr *expr, uint32_t *first) {
    const AstType *root = expr->as.keypath.root_type;
    *first = 0;
    for (uint32_t i = 0; root && i < expr->as.keypath.comp_count; ++i) {
        const AstKeyPathComp *c = &expr->as.keypath.comps[i];
        AstType *next = ARENA_ALLOC(&ctx->arena, AstType);
        memset(next, 0, sizeof(*next));
        next->loc = c->loc;
        AstType *base = (AstType *)(uintptr_t)root;
        if (c->kind == KEYPATH_SPECIALIZE && root->kind == TYPE_NAMED && !root->as.named.generic_arg_count) {
            *next = *root;
            next->as.named.generic_args = c->type_args;
            next->as.named.generic_arg_count = c->type_arg_count;
        } else if (c->kind == KEYPATH_MEMBER && sv_eq_cstr(c->name.name, "Type")) {
            next->kind = TYPE_METATYPE;
            next->as.metatype.base = base;
        } else if (c->kind == KEYPATH_OPTIONAL_CHAIN && !c->after_dot) {
            next->kind = TYPE_OPTIONAL;
            next->as.unary.inner = base;
        } else if (c->kind == KEYPATH_MEMBER && root->kind == TYPE_NAMED &&
                   !isdigit((unsigned char)c->name.name.ptr[0])) { /* no type in a tuple is called 1 */
            next->kind = TYPE_NAMED;
            next->as.named.base = base;
            next->as.named.name = c->name;
            bool specialized = i + 1u < expr->as.keypath.comp_count &&
                               expr->as.keypath.comps[i + 1u].kind == KEYPATH_SPECIALIZE;
            if (!specialized && (!names_type(ctx, next) || has_property(ctx, root, c->name.name))) break;
        } else {
            break;
        }
        root = next;
        *first = i + 1u;
    }
    return root;
}

/* `path.appending(path: other)`. The result can write when both can, and can
 * write through a reference when either has one. */
TcType *tc_append_keypath(TcContext *ctx, TcType *base, const AstExpr *arg) {
    int rank = tc_keypath_rank(ctx, base);
    TcType **args = base->as.nominal.type_args;
    TcType *hint = rank >= 2 ? tc_mk_keypath_type(ctx, "KeyPath", args[1], tc_mk_tvar(ctx, TC_LIT_NONE, false)) : NULL;
    TcType *other = tc_unwrap_alias(ctx, tc_resolve(ctx, tc_check_expr(ctx, arg, hint, false)));
    if (other->kind == TC_TY_ERROR) return tc_mk_error(ctx);
    int tail = tc_keypath_rank(ctx, other);
    int32_t cost = 0;
    if (tail < 0 || (rank >= 2 && (tail < 2 || !tc_assignable(ctx, args[1], other->as.nominal.type_args[0], &cost)))) {
        tc_diag_emit(ctx, TC_DIAG_ERROR, arg->loc, "cannot convert value of type '%s' to expected argument type '%s'",
                     tc_ty_str(ctx, other), hint ? tc_ty_str(ctx, hint) : "AnyKeyPath");
        return tc_mk_error(ctx);
    }
    if (!rank) return tc_mk_opt(ctx, base);
    if (tail < 2) return tc_mk_opt(ctx, base);
    TcType *value = other->as.nominal.type_args[1];
    if (rank == 1)
        return tc_mk_opt(ctx, tc_mk_keypath_type(ctx, tail == 4 ? "ReferenceWritableKeyPath" : "KeyPath", args[0], value));
    /* Only a plain writable path stays writable. The type of a literal is a
     * composition with Sendable, which the writable overloads do not extend. */
    const char *name = base->as.nominal.sendable_keypath || tail == 2 || (rank == 2 && tail == 3) ? "KeyPath"
                     : tail == 4 || rank == 4 ? "ReferenceWritableKeyPath" : "WritableKeyPath";
    return tc_mk_keypath_type(ctx, name, args[0], value);
}

/* The property or tuple element that one component names. */
static TcType *keypath_member(TcContext *ctx, TcType *base, const AstKeyPathComp *comp, TcType *expected,
                              KeyPathWalk *w, TcDeclRef *ref) {
    StrView name = comp->name.name;
    *ref = tc_named_ref(TC_REF_PROPERTY, name);
    if (sv_eq_cstr(name, "self") && !comp->name.backticked) {
        ref->kind = TC_REF_SELF;
        return base;
    }
    if (base->kind == TC_TY_VAR && ctx->tvars[base->as.var.id].open) return tc_mk_unknown(ctx);
    if (base->kind == TC_TY_TUPLE) {
        uint32_t index = 0;
        bool number = name.len && name.len < 6u;
        for (uint32_t i = 0; i < name.len && number; ++i) {
            number = isdigit((unsigned char)name.ptr[i]) != 0;
            index = index * 10u + (uint32_t)(name.ptr[i] - '0');
        }
        if (!number)
            for (index = 0; index < base->as.tuple.count && !sv_eq(base->as.tuple.elems[index].label, name);) ++index;
        ref->kind = TC_REF_TUPLE_ELEMENT;
        ref->index = index;
        if (index < base->as.tuple.count) return base->as.tuple.elems[index].type;
        tc_diag_emit(ctx, TC_DIAG_ERROR, comp->loc, "value of tuple type '%s' has no member '%.*s'",
                     tc_ty_str(ctx, base), (int)name.len, name.ptr);
        return tc_mk_error(ctx);
    }
    if ((sv_eq_cstr(name, "startIndex") || sv_eq_cstr(name, "endIndex")) &&
        tc_indexed_collection(ctx, base, "Collection")) {
        TcType *index = tc_project_type(ctx, base, sv_from_cstr("Index"));
        if (index) {
            walk_access(w, TC_INDEX_GET);
            return index;
        }
    }
    bool is_static = base->kind == TC_TY_METATYPE;
    TcType *owner = is_static ? tc_unwrap_alias(ctx, tc_resolve(ctx, base->as.inner)) : base;
    if (owner->kind == TC_TY_ERROR) return tc_mk_unknown(ctx);
    uint32_t tid = tc_get_type_def_for_type(ctx, owner);
    if (owner->kind == TC_TY_NOMINAL && !owner->as.nominal.module.len &&
        sv_eq_cstr(owner->as.nominal.name, "Self") &&
        ctx->cur_owner_idx < ctx->typedef_count &&
        ctx->typedefs[ctx->cur_owner_idx].part_count > 0 &&
        tid != ctx->cur_owner_idx) {
        const TcTypeDef *cur = &ctx->typedefs[ctx->cur_owner_idx];
        for (uint32_t i = 0; i < cur->part_count; ++i) {
            if (tc_get_type_def_for_type(ctx, cur->parts[i]) == tid) {
                tid = ctx->cur_owner_idx;
                owner = tc_mk_nominal(ctx, sv_empty(), sv_from_cstr("Self"), NULL, 0, tid);
                break;
            }
        }
    }
    TcMemberDef members[TC_MAX_OVERLOAD_CANDS];
    uint32_t n = tid == TC_NO_INDEX ? 0 : tc_collect_members_rec(ctx, tid, name, is_static, !is_static, members,
                                                                 TC_MAX_OVERLOAD_CANDS, 0);
    uint32_t count = 0;
    for (uint32_t k = 0; k < n; ++k)
        if (members[k].kind == TC_MEM_VAR || members[k].kind == TC_MEM_LET) members[count++] = members[k];
    TcIndexSelection selected = {0};
    if (!count) {
        TcType *value = n ? NULL : tc_dynamic_member(ctx, owner, tid, comp, is_static, false, expected,
                                                        &selected);
        if (!value) return tc_missing_member(ctx, comp->loc, "type", base, tid, name);
        if (selected.candidate) *ref = selected.candidate->ref;
        w->made = selected.made;
        walk_access(w, selected.access);
        return value;
    }
    /* Reuse the member solver so dependent result types and constrained
     * extension overloads see the receiver's arguments. */
    const char *text = tc_sv_to_cstr(&ctx->arena, name);
    TcSpecCand *choices = TC_SCRATCH_N(ctx, TcSpecCand, count);
    for (uint32_t k = 0; k < count; ++k) choices[k] = tc_member_to_cand(ctx, &members[k], owner, tid, text);
    TcType *value = tc_resolve_overload(ctx, text, choices, count, NULL, 0, NULL, 0, expected, comp->loc, &selected);
    if (value->kind == TC_TY_ERROR || !selected.candidate) return value;
    const TcMemberDef *prop = &members[selected.candidate - choices];
    *ref = tc_member_ref(ctx, prop);
    if (!keypath_member_access(ctx, prop, tid, comp->loc, &selected.access)) return tc_mk_error(ctx);
    /* Storage of a type is not part of the metatype value it is reached from. */
    if (is_static && selected.access == TC_INDEX_SET) selected.access = TC_INDEX_REF_SET;
    if (prop->setter_unknown) {
        /* Whether it can be assigned is only known when the context asks for it. */
        if (selected.access == TC_INDEX_REF_SET) w->reference = w->writable = true;
        w->unsure = w->writable;
    } else {
        walk_access(w, selected.access);
    }
    return value;
}

/* The declaration and value type of one component, for later stages. */
const TcKeyPathComponent *tc_keypath_component_decl(const TcContext *ctx, const AstExpr *expr, uint32_t component) {
    if (!ctx || !expr || expr->kind != EXPR_KEYPATH || component >= expr->as.keypath.comp_count) return NULL;
    const TcExprMapSlot *slot = tc_expr_slot(ctx, expr);
    if (!slot || !slot->components || !slot->components[component].type) return NULL;
    slot->components[component].type = tc_resolve(ctx, slot->components[component].type);
    return &slot->components[component];
}

TcType *tc_check_keypath_expr(TcContext *ctx, const AstExpr *expr, TcType *expected) {
    TcType *exp = expected ? tc_unwrap_alias(ctx, tc_resolve(ctx, expected)) : NULL;
    while (exp && exp->kind == TC_TY_OPTIONAL) exp = tc_unwrap_alias(ctx, tc_resolve(ctx, exp->as.inner));
    bool as_func = (exp && exp->kind == TC_TY_FUNC && exp->as.func.param_count == 1);

    TcType *root_ty = as_func ? (exp->as.func.params[0].is_variadic
                                     ? tc_mk_array(ctx, exp->as.func.params[0].type)
                                     : exp->as.func.params[0].type)
                              : NULL;
    TcType *value_hint = as_func ? exp->as.func.ret : NULL;
    if (exp && tc_keypath_rank(ctx, exp) >= 1 &&
        exp->as.nominal.type_arg_count >= 1) {
        root_ty = exp->as.nominal.type_args[0];
        if (exp->as.nominal.type_arg_count == 2) value_hint = exp->as.nominal.type_args[1];
    }
    uint32_t first;
    const AstType *root = keypath_root(ctx, expr, &first);
    TcSubst fresh = {0};
    if (root) {
        /* A bare generic root can be inferred from the contextual root
         * or a later subscript. Keep fresh arguments local to this path. */
        uint32_t tid = TC_NO_INDEX, id;
        TcNameRef named;
        if (root->kind == TYPE_NAMED && !root->as.named.base && !root->as.named.generic_arg_count &&
            !tc_lookup_active_gen(ctx, root->as.named.name.name, &id))
            tid = tc_lookup_type(ctx, root->as.named.name.name, &named) ? named.tid : TC_NO_INDEX;
        if (tid < ctx->typedef_count && ctx->typedefs[tid].gen_param_count &&
            ctx->typedefs[tid].kind != TC_NOM_PROTOCOL) {
            TcTypeDef *td = &ctx->typedefs[tid];
            for (uint32_t i = 0; i < td->gen_param_count; ++i)
                tc_subst_add(&fresh, td->gen_params[i].id, tc_mk_tvar(ctx, TC_LIT_NONE, false));
            TcType *inferred = tc_subst(ctx, tc_build_owner_self_type(ctx, td, tid), &fresh, 0);
            if (root_ty && !tc_unify(ctx, root_ty, inferred, NULL)) {
                tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc, "incompatible key path root type");
                return tc_mk_error(ctx);
            }
            root_ty = inferred;
        } else {
            root_ty = tc_resolve_ast_type(ctx, root);
        }
    }

    if (!root_ty || tc_resolve(ctx, root_ty)->kind == TC_TY_ERROR) {
        /* The context may be known to a library or an earlier report only. */
        bool open = exp && (exp->kind == TC_TY_ERROR ||
                            (exp->kind == TC_TY_VAR && ctx->tvars[exp->as.var.id].open));
        if (!root_ty && open) return tc_mk_unknown(ctx);
        if (!root_ty) {
            tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc,
                         "cannot infer key path type from context; consider explicitly specifying a root type");
        }
        return tc_mk_error(ctx);
    }
    root_ty = tc_unwrap_alias(ctx, tc_resolve(ctx, root_ty));
    if (root_ty->kind == TC_TY_VAR) {
        TcLitKind lk = ctx->tvars[root_ty->as.var.id].lit_kind;
        if (lk == TC_LIT_INT) root_ty = tc_mk_int(ctx);
        else if (lk == TC_LIT_FLOAT) root_ty = tc_mk_double(ctx);
        else if (lk == TC_LIT_STRING) root_ty = tc_mk_string(ctx);
        else if (ctx->tvars[root_ty->as.var.id].open) return tc_mk_unknown(ctx);
        else {
            tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc,
                         "cannot infer key path root type from context");
            return tc_mk_error(ctx);
        }
    }

    TcType *cur_ty = root_ty;
    bool optional = false;
    KeyPathWalk w = {.writable = true, .sendable = true};
    uint32_t count = expr->as.keypath.comp_count;
    TcKeyPathComponent *components = NULL;
    if (count && !ctx->silent) {
        components = ARENA_ALLOC_N(&ctx->arena, TcKeyPathComponent, count);
        memset(components, 0, count * sizeof(*components));
        for (uint32_t i = 0; i < first; ++i) {
            components[i].decl = tc_named_ref(TC_REF_TYPE, expr->as.keypath.comps[i].name.name);
            components[i].type = root_ty;
        }
        tc_ensure_expr_slot(ctx, expr)->components = components;
    }
    for (uint32_t i = first; i < count; ++i) {
        const AstKeyPathComp *comp = &expr->as.keypath.comps[i];
        TcType *hint = i + 1u == count ? value_hint : NULL;
        TcDeclRef ref = {0};
        w.made = NULL;
        cur_ty = tc_unwrap_alias(ctx, tc_resolve(ctx, cur_ty));
        if (comp->kind != KEYPATH_OPTIONAL_CHAIN && comp->kind != KEYPATH_FORCE_UNWRAP)
            cur_ty = tc_force_implicit(ctx, cur_ty);
        if (cur_ty->kind == TC_TY_ERROR) return tc_mk_error(ctx);
        switch (comp->kind) {
            case KEYPATH_OPTIONAL_CHAIN:
            case KEYPATH_FORCE_UNWRAP: {
                bool chain = comp->kind == KEYPATH_OPTIONAL_CHAIN;
                if (cur_ty->kind != TC_TY_OPTIONAL) {
                    tc_diag_emit(ctx, TC_DIAG_ERROR, comp->loc, "cannot %s type '%s' in key path",
                                 chain ? "use optional chaining on non-optional" : "force unwrap non-optional",
                                 tc_ty_str(ctx, cur_ty));
                    return tc_mk_error(ctx);
                }
                cur_ty = cur_ty->as.inner;
                if (!chain) break;
                optional = true;
                /* A contextual variable belongs to the entire lifted result.
                 * Binding it to the final member here would discard the '?'. */
                if (value_hint && tc_resolve(ctx, value_hint)->kind == TC_TY_VAR) value_hint = NULL;
                break;
            }
            case KEYPATH_SUBSCRIPT:
                cur_ty = keypath_subscript(ctx, cur_ty, comp, hint, &w, &ref);
                break;
            case KEYPATH_MEMBER:
                cur_ty = keypath_member(ctx, cur_ty, comp, hint, &w, &ref);
                break;
            default:
                tc_diag_emit(ctx, TC_DIAG_ERROR, comp->loc, "key path cannot refer to a method or initializer");
                return tc_mk_error(ctx);
        }
        if (components) components[i] = (TcKeyPathComponent){ref, cur_ty, w.made};
        if (tc_resolve(ctx, cur_ty)->kind == TC_TY_ERROR) return tc_mk_error(ctx);
    }
    bool is_writable = w.writable, is_ref_writable = w.reference, sendable = w.sendable;
    const bool applied = ctx->applied_path == expr;
    if (w.unsure && !optional && !as_func && !applied) {
        int wanted = exp ? tc_keypath_rank(ctx, exp) : -1;
        if (wanted < 0) return tc_mk_unknown(ctx);
        is_writable = wanted >= 3;
        is_ref_writable = wanted == 4;
        if (is_writable) ++ctx->spec_cost;
    }

    if (optional) {
        cur_ty = tc_flatten_opt(ctx, cur_ty);
        is_writable = false;
    }

    for (uint32_t i = 0; i < fresh.count; ++i) {
        TcType *arg = tc_resolve(ctx, fresh.pairs[i].replacement);
        if (arg->kind == TC_TY_VAR && ctx->tvars[arg->as.var.id].lit_kind == TC_LIT_NONE) {
            tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc, "cannot infer generic key path root type");
            return tc_mk_error(ctx);
        }
    }
    if (as_func) {
        /* Wrapping the literal in a getter costs more than reading it as a
         * KeyPath, even when the property is writable (cost 2 below). */
        ctx->spec_cost += 3;
        /* Prefer a getter that returns the property's own type when
         * another contextual result requires boxing each value. */
        if (ctx->opts.image && value_hint && tc_is_existential(ctx, value_hint) &&
            !tc_is_existential(ctx, cur_ty) && !tc_type_is_open(ctx, cur_ty))
            ++ctx->spec_cost;
        const TcFuncParam *ep = &exp->as.func.params[0];
        TcFuncParam fp = { .type = ep->is_variadic ? ep->type : root_ty,
                           .is_inout = ep->is_inout,
                           .is_variadic = ep->is_variadic };
        fp.facts.isolated = ep->facts.isolated;
        fp.facts.sending = ep->facts.sending;
        TcType *fn = tc_mk_func(ctx, &fp, 1, cur_ty, false, false);
        fn->as.func.sending_result = exp->as.func.sending_result;
        return fn;
    }

    const char *kp_name = "KeyPath";
    /* Measured: where a KeyPath or less is wanted the literal is a KeyPath. An overload that takes the better one wins. */
    const int asked = exp && !applied ? tc_keypath_rank(ctx, exp) : -1;
    if (is_writable && asked >= 0 && asked <= 2) {
        if (asked == 2) ctx->spec_cost += 2;                /* what the conversion costs */
    } else if (is_writable) {
        kp_name = is_ref_writable ? "ReferenceWritableKeyPath" : "WritableKeyPath";
    }
    TcType *path = tc_own(ctx, tc_mk_keypath_type(ctx, kp_name, root_ty, cur_ty));
    /* The key path stores its captured indices, not the root value.
     * An explicit key path annotation can erase the Sendable marker, and
     * before mode 6 only a place that asks for it gets it (measured). */
    path->as.nominal.sendable_keypath = sendable &&
        (exp && exp->kind == TC_TY_NOMINAL ? exp->as.nominal.sendable_keypath
                                           : (!ctx->opts.language_mode || ctx->opts.language_mode >= 6u));
    return path;
}
