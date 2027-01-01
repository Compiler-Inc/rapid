#define _POSIX_C_SOURCE 200809L

#include "typecheck_image.h"

/* Types written where a value is expected, and what a type's value can do. */

/* `Name` stands for a type unless a variable or function hides it. */
static bool names_plain_type(TcContext *ctx, StrView name) {
    TcSymbol *fn = NULL;
    uint32_t param = 0;
    TcNameRef ref;
    if (tc_lookup_var_only(ctx, name) || tc_lookup_funcs(ctx, name, &fn, 1u)) return false;
    if (sv_eq_cstr(name, "Self")) return ctx->cur_self_type != NULL;
    return sv_eq_cstr(name, "Any") || sv_eq_cstr(name, "AnyObject") ||
           tc_lookup_active_gen(ctx, name, &param) || tc_lookup_type(ctx, name, &ref);
}

static bool names_type(TcContext *ctx, const AstExpr *e, unsigned depth, bool allow_placeholder) {
    if (!e || depth > 32u) return false;
    switch (e->kind) {
        case EXPR_TYPE: return true;
        case EXPR_WILDCARD: return allow_placeholder;
        case EXPR_IDENT: return names_plain_type(ctx, e->as.ident.name);
        case EXPR_SPECIALIZE: return names_type(ctx, e->as.specialize.base, depth + 1u, false);
        case EXPR_OPTIONAL_CHAIN: return names_type(ctx, e->as.unary.inner, depth + 1u, true);
        case EXPR_ARRAY:
            return e->as.array.elem_count == 1u && names_type(ctx, e->as.array.elems[0], depth + 1u, true);
        case EXPR_DICT:
            return e->as.dict.elem_count == 1u && names_type(ctx, e->as.dict.elems[0].key, depth + 1u, true) &&
                   names_type(ctx, e->as.dict.elems[0].value, depth + 1u, true);
        case EXPR_TUPLE: {
            bool has_non_wildcard = false;
            for (uint32_t i = 0; i < e->as.tuple.elem_count; ++i) {
                const AstExpr *v = tc_unwrap_parens(e->as.tuple.elems[i].value);
                if (!names_type(ctx, v, depth + 1u, true)) return false;
                if (v && v->kind != EXPR_WILDCARD) has_non_wildcard = true;
            }
            return e->as.tuple.elem_count > 0 && has_non_wildcard;
        }
        case EXPR_BINARY:
            return sv_eq_cstr(e->as.op_expr.op, "&") && names_type(ctx, e->as.op_expr.lhs, depth + 1u, false) &&
                   names_type(ctx, e->as.op_expr.rhs, depth + 1u, false);
        case EXPR_MEMBER: {
            StrView name = e->as.member.member.name;
            const AstExpr *base = e->as.member.base;
            if (tc_builtin_expr_visible(ctx, base)) {
                return sv_eq_cstr(name, "AnyObject") || tc_builtin_named(ctx, name) != NULL;
            }
            if (base->kind == EXPR_IDENT && !tc_lookup_var_only(ctx, base->as.ident.name) &&
                tc_names_module(ctx, base->as.ident.name)) {
                StrView mod = base->as.ident.name;
                if ((tc_is_own_module(ctx, mod) && tc_find_own_type(ctx, name) != TC_NO_INDEX) ||
                    (ctx->opts.image && tc_image_type_in(ctx, mod, name) != TC_NO_INDEX) ||
                    tc_find_typedef_idx_in_mod(ctx, mod, name) != TC_NO_INDEX)
                    return true;
            }
            if (!names_type(ctx, base, depth + 1u, false)) return false;
            if (sv_eq_cstr(name, "Type") || sv_eq_cstr(name, "Protocol")) return true;
            /* Ask for the owner in silence: the caller may still find that
             * the whole expression is an ordinary value. */
            bool silent = ctx->silent, failed = ctx->spec_had_error;
            ctx->silent = true;
            TcType *owner = tc_resolve(ctx, tc_check_expr(ctx, base, NULL, false));
            ctx->silent = silent;
            ctx->spec_had_error = failed;
            TcNameRef ref;
            uint32_t tid = owner->kind == TC_TY_METATYPE ? tc_get_type_def_for_type(ctx, owner->as.inner) : TC_NO_INDEX;
            return tid < ctx->typedef_count && tc_lookup_nested_type(ctx, tid, name, &ref);
        }
        default: return false;
    }
}

bool tc_names_type(TcContext *ctx, const AstExpr *e) { return names_type(ctx, e, 0, false); }

/* The parts of `P & Q`. A marker or AnyObject adds no members, so one other
 * part decides the type. Two real parts need a composition type. */
static void composition_parts(TcContext *ctx, const AstExpr *e, TcType *items[16], uint32_t *count, uint8_t *marks,
                              bool *unknown) {
    while (e->kind == EXPR_TUPLE && e->as.tuple.elem_count == 1u) e = e->as.tuple.elems[0].value;
    if (e->kind == EXPR_BINARY) {
        composition_parts(ctx, e->as.op_expr.lhs, items, count, marks, unknown);
        composition_parts(ctx, e->as.op_expr.rhs, items, count, marks, unknown);
        tc_record_decl(ctx, e, tc_named_ref(TC_REF_TYPE, e->as.op_expr.op));
        return;
    }
    TcType *part = tc_resolve(ctx, tc_check_expr(ctx, e, NULL, false));
    part = part->kind == TC_TY_METATYPE ? tc_unwrap_alias(ctx, tc_resolve(ctx, part->as.inner)) : part;
    if (part->kind == TC_TY_ERROR) {
        *unknown = true;
        return;
    }
    *marks |= part->exist;
    if (part->kind == TC_TY_ANY) return;
    if (part->kind == TC_TY_NOMINAL) {
        if (sv_eq_cstr(part->as.nominal.name, "Sendable")) { *marks |= TC_EXIST_SENDABLE; return; }
        if (sv_eq_cstr(part->as.nominal.name, "AnyObject")) { *marks |= TC_EXIST_ANY_OBJECT; return; }
        if (sv_eq_cstr(part->as.nominal.name, "Copyable") ||
            sv_eq_cstr(part->as.nominal.name, "SendableMetatype") ||
            sv_eq_cstr(part->as.nominal.name, "Escapable") ||
            sv_eq_cstr(part->as.nominal.name, "BitwiseCopyable")) { *marks |= TC_EXIST_OTHER_MARKER; return; }
    }
    if (*count == 16u) *unknown = true;
    else items[(*count)++] = part;
}

/* `[Int]`, `Key?`, `(A, B)` and `P & Q` parse as literals and operators.
 * When every part names a type, the whole names one. NULL otherwise. */
TcType *tc_type_expression(TcContext *ctx, const AstExpr *e) {
    if (e->kind != EXPR_ARRAY && e->kind != EXPR_DICT && e->kind != EXPR_OPTIONAL_CHAIN &&
        e->kind != EXPR_BINARY && (e->kind != EXPR_TUPLE || e->as.tuple.elem_count < 2u)) return NULL;
    if (!tc_names_type(ctx, e)) return NULL;
    TcType *whole = NULL;
    if (e->kind == EXPR_ARRAY) {
        whole = tc_mk_array(ctx, tc_metatype_instance(ctx, e->as.array.elems[0]));
    } else if (e->kind == EXPR_DICT) {
        TcType *key = tc_metatype_instance(ctx, e->as.dict.elems[0].key);
        whole = tc_mk_dict(ctx, key, tc_metatype_instance(ctx, e->as.dict.elems[0].value));
    } else if (e->kind == EXPR_OPTIONAL_CHAIN) {
        whole = tc_mk_opt(ctx, tc_metatype_instance(ctx, e->as.unary.inner));
    } else if (e->kind == EXPR_TUPLE) {
        uint32_t n = e->as.tuple.elem_count;
        TcTupleElem *parts = ARENA_ALLOC_N(&ctx->arena, TcTupleElem, n);
        for (uint32_t i = 0; i < n; ++i) {
            parts[i].label = arena_copy_sv(&ctx->arena, e->as.tuple.elems[i].label);
            parts[i].type = tc_metatype_instance(ctx, e->as.tuple.elems[i].value);
        }
        whole = tc_mk_tuple(ctx, parts, n);
    } else {
        TcType *items[16];
        uint32_t count = 0;
        uint8_t marks = 0;
        bool unknown = false;
        composition_parts(ctx, e, items, &count, &marks, &unknown);
        if (unknown) return tc_mk_unknown(ctx);
        whole = tc_compose_types(ctx, items, count, marks);
        if (whole->kind == TC_TY_ERROR) return whole;
    }
    return tc_mk_meta_of(ctx, whole);
}

/* The type that an expression naming a type stands for. */
TcType *tc_metatype_instance(TcContext *ctx, const AstExpr *e) {
    e = tc_unwrap_parens(e);
    if (e && e->kind == EXPR_WILDCARD) return tc_mk_tvar(ctx, TC_LIT_NONE, false);
    TcType *ty = tc_resolve(ctx, tc_check_expr(ctx, e, NULL, false));
    return ty->kind == TC_TY_METATYPE ? ty->as.inner : tc_mk_error(ctx);
}

/* The library declares some functions that are part of the language, and says that the type checker
 * gives them their meaning. */
static bool has_meaning(const AstDecl *d, const char *meaning) {
    for (uint32_t i = 0; d && i < d->attrs.count; ++i)
        if (sv_eq_cstr(d->attrs.items[i].name, "@_semantics") && sv_eq_cstr(d->attrs.items[i].raw_args, meaning)) return true;
    return false;
}

static bool stands_for_language(const TcSymbol *f) { return f->image_id && has_meaning(f->ast_decl, "(\"typechecker.type(of:)\")"); }

/* These call what they are given, and are asynchronous when that is. */
bool tc_awaits_argument(const AstDecl *d) {
    return has_meaning(d, "(\"typechecker.withoutActuallyEscaping(_:do:)\")") ||
           has_meaning(d, "(\"typechecker._openExistential(_:do:)\")");
}

/* `library` gets the declaration of the library, if it is known. */
static bool is_shadowed(TcContext *ctx, StrView name, const TcSymbol **library) {
    TcSymbol *found[4];
    if (tc_lookup_var_only(ctx, name)) return true;
    uint32_t n = tc_lookup_funcs(ctx, name, found, 4u);
    for (uint32_t i = 0; i < n; ++i) {
        if (!stands_for_language(found[i])) return true;
        *library = found[i];
    }
    return false;
}

/* `type(of: value)` is part of the language. Its result follows the static
 * type of the value: Any.Type for an Any, and T.Type for a T. */
TcType *tc_dynamic_type_call(TcContext *ctx, const AstExpr *call) {
    const AstExpr *callee = call->as.call.callee;
    if (callee->kind != EXPR_IDENT || !sv_eq_cstr(callee->as.ident.name, "type") || call->as.call.arg_count != 1u ||
        call->as.call.trailer_count || !sv_eq_cstr(call->as.call.args[0].label, "of")) return NULL;
    const TcSymbol *library = NULL;
    if (is_shadowed(ctx, callee->as.ident.name, &library)) return NULL;
    TcType *value = tc_check_expr(ctx, call->as.call.args[0].value, NULL, false);
    if (tc_resolve(ctx, value)->kind == TC_TY_ERROR) return tc_mk_error(ctx);
    TcType *result = tc_mk_meta(ctx, value);
    if (library) {
        tc_record_type_of(ctx, call, library, value, result);
        return result;
    }
    TcFuncParam param = {.label = sv_from_cstr("of"), .type = value};
    tc_set_expr_type(ctx, callee, tc_mk_func(ctx, &param, 1u, result, false, false));
    tc_record_decl(ctx, callee, tc_named_ref(TC_REF_FUNC, callee->as.ident.name));
    tc_record_decl(ctx, call, tc_named_ref(TC_REF_FUNC, callee->as.ident.name));
    return result;
}

/* Any two metatypes, optional or not, can be compared for identity. */
bool tc_metatype_operand(TcContext *ctx, TcType *ty) {
    ty = tc_unwrap_alias(ctx, tc_resolve(ctx, ty));
    if (ty->kind == TC_TY_OPTIONAL) ty = tc_unwrap_alias(ctx, tc_resolve(ctx, ty->as.inner));
    return ty->kind == TC_TY_METATYPE;
}

/* The class right above this one, or NULL. */
static TcType *class_above(TcContext *ctx, TcType *type) {
    uint32_t idx = type->as.nominal.type_def_idx;
    if (ctx->typedefs[idx].ast_decl) {
        TcType *super = tc_superclass(ctx, idx);
        return super ? tc_as_superclass(ctx, type, super->as.nominal.type_def_idx) : NULL;
    }
    if (tc_image_id(ctx, idx) != SDK_NONE) {
        TcType *super = tc_image_superclass(ctx, type, idx);
        return super && super->kind != TC_TY_ERROR ? super : NULL;
    }
    for (uint32_t i = 0; i < ctx->typedefs[idx].inherit_count; ++i) {
        StrView name = ctx->typedefs[idx].inherits[i];
        uint32_t up = tc_find_typedef_idx(ctx, name);
        if (up == TC_NO_INDEX) up = tc_sdk_find_and_register_type(ctx, sv_empty(), name);
        if (up != TC_NO_INDEX && up != idx && ctx->typedefs[up].kind == TC_NOM_CLASS)
            return tc_build_owner_self_type(ctx, &ctx->typedefs[up], up);
    }
    uint32_t up = tc_library_superclass(ctx, idx);
    return up == TC_NO_INDEX || up == idx ? NULL : tc_build_owner_self_type(ctx, &ctx->typedefs[up], up);
}

static bool is_class(TcContext *ctx, const TcType *type) {
    return type->kind == TC_TY_NOMINAL && type->as.nominal.type_def_idx < ctx->typedef_count &&
           ctx->typedefs[type->as.nominal.type_def_idx].kind == TC_NOM_CLASS;
}

/* Whether a class of the library above this one has the protocol, as NSObject has Equatable. */
bool tc_inherits_from_library(TcContext *ctx, TcType *type, StrView protocol) {
    uint32_t idx = tc_get_type_def_for_type(ctx, type);
    if (idx >= ctx->typedef_count) return false;
    type = tc_build_owner_self_type(ctx, &ctx->typedefs[idx], idx);
    for (unsigned depth = 0; depth < 32u && type && is_class(ctx, type); ++depth, type = class_above(ctx, type)) {
        idx = type->as.nominal.type_def_idx;
        if (ctx->typedefs[idx].is_from_sdk && tc_table_conforms(ctx, idx, protocol)) return true;
        /* The table has one entry for the class NSObject and its protocol. */
        for (uint32_t k = 0; k < ctx->typedefs[idx].inherit_count; ++k) {
            uint32_t above = tc_find_typedef_idx(ctx, ctx->typedefs[idx].inherits[k]);
            if (above != TC_NO_INDEX && ctx->typedefs[above].is_from_sdk && tc_table_conforms(ctx, above, protocol)) return true;
        }
    }
    return false;
}

/* The nearest class that both of two classes inherit from, or NULL. */
static TcType *common_class(TcContext *ctx, TcType *a, TcType *b) {
    a = tc_unwrap_alias(ctx, a);
    b = tc_unwrap_alias(ctx, b);
    /* An existential with a superclass joins through that superclass. */
    bool projected = !is_class(ctx, a) || !is_class(ctx, b);
    if (projected && ctx->opts.image) {
        if (!is_class(ctx, a)) a = tc_image_class_bound(ctx, a);
        if (!is_class(ctx, b)) b = tc_image_class_bound(ctx, b);
    }
    if (!a || !b || !is_class(ctx, a) || !is_class(ctx, b)) return NULL;
    if (!projected) a = class_above(ctx, a);
    for (unsigned depth = 0; depth < 32u && a && is_class(ctx, a); ++depth, a = class_above(ctx, a)) {
        uint32_t mark = tc_trail_mark(ctx);
        int32_t cost = 0;
        if (tc_assignable(ctx, b, a, &cost)) return a;
        tc_trail_rollback(ctx, mark);
    }
    return NULL;
}

static bool same_part(TcContext *ctx, TcType *a, TcType *b) { return a == b || (a && b && tc_type_same(ctx, a, b)); }

/* `joined` was found as the type that covers `a` and `b`, and conversions do not look at the marks of functions. Measured on
 * all pairs: of two functions that throw the same the join is the one that is not @Sendable, else the one that throws more. In
 * language mode 6 a function of an actor always is @Sendable. A pair that has no type is left as one that nobody wrote. */
TcType *tc_join_marks(TcContext *ctx, TcType *joined, TcType *a, TcType *b) {
    TcType *to = tc_unwrap_alias(ctx, tc_resolve(ctx, joined));
    a = tc_unwrap_alias(ctx, tc_resolve(ctx, a));
    b = tc_unwrap_alias(ctx, tc_resolve(ctx, b));
    if (a == b || a->kind != b->kind || to->kind != a->kind) return joined;
    if (to->kind == TC_TY_OPTIONAL || to->kind == TC_TY_ARRAY) {
        TcType *inner = tc_join_marks(ctx, to->as.inner, a->as.inner, b->as.inner);
        return inner == to->as.inner ? joined : to->kind == TC_TY_ARRAY ? tc_mk_array(ctx, inner) : tc_mk_opt(ctx, inner);
    }
    if (to->kind != TC_TY_FUNC) return joined;
    const bool strict = !ctx->opts.language_mode || ctx->opts.language_mode >= 6u;
    const bool of_a = a->as.func.is_main_actor || a->as.func.global_actor, of_b = b->as.func.is_main_actor || b->as.func.global_actor;
    const bool sends_a = a->as.func.is_sendable || (strict && of_a), sends_b = b->as.func.is_sendable || (strict && of_b);
    const bool same_actor = a->as.func.is_main_actor == b->as.func.is_main_actor && same_part(ctx, a->as.func.global_actor, b->as.func.global_actor);
    if ((sends_a == sends_b && same_actor) || a->as.func.is_throws != b->as.func.is_throws ||
        !same_part(ctx, a->as.func.thrown, b->as.func.thrown)) return joined;
    const TcType *plain = sends_a ? b : a;
    TcType *t = ARENA_ALLOC(&ctx->arena, TcType);
    *t = *to;
    t->as.func.is_sendable = plain->as.func.is_sendable;
    t->as.func.is_main_actor = plain->as.func.is_main_actor;
    t->as.func.global_actor = plain->as.func.global_actor;
    t->as.func.is_written = a->as.func.is_written && b->as.func.is_written && sends_a != sends_b;
    return t;
}

/* Let the element type of a collection literal also cover a value of type
 * `value`. False when the two have no common type. */
bool tc_join_element(TcContext *ctx, TcType **element, TcType *value) {
    uint32_t mark = tc_trail_mark(ctx);
    int32_t cost = 0;
    if (tc_assignable(ctx, value, *element, &cost)) {
        *element = tc_join_marks(ctx, *element, *element, value);
        return true;
    }
    tc_trail_rollback(ctx, mark);
    TcType *joined = tc_join_branches(ctx, *element, value);
    if (joined) *element = joined;
    return joined != NULL;
}

/* The common type of two branches that were checked on their own: the same
 * type, a superclass or an existential both convert to, or an optional when
 * one branch has one. NULL when there is none. */
TcType *tc_join_branches(TcContext *ctx, TcType *a, TcType *b) {
    a = tc_resolve(ctx, a);
    b = tc_resolve(ctx, b);
    /* Branches must agree, so a known one tells the type of the other. */
    if (a->kind == TC_TY_ERROR) return b;
    if (b->kind == TC_TY_ERROR) return a;
    if (a->kind == TC_TY_PRIM && a->as.prim == TC_PRIM_NEVER) return b;
    if (b->kind == TC_TY_PRIM && b->as.prim == TC_PRIM_NEVER) return a;
    if (a->kind == TC_TY_VAR && ctx->tvars[a->as.var.id].lit_kind == TC_LIT_NIL && b->kind != TC_TY_VAR)
        return b->kind == TC_TY_OPTIONAL ? b : tc_mk_opt(ctx, b);
    if (b->kind == TC_TY_VAR && ctx->tvars[b->as.var.id].lit_kind == TC_LIT_NIL && a->kind != TC_TY_VAR)
        return a->kind == TC_TY_OPTIONAL ? a : tc_mk_opt(ctx, a);
    uint32_t mark = tc_trail_mark(ctx);
    int32_t cost = 0;
    const bool diff_effects = a->kind == TC_TY_FUNC && b->kind == TC_TY_FUNC &&
                              (a->as.func.is_throws != b->as.func.is_throws ||
                               a->as.func.is_async != b->as.func.is_async);
    if (!diff_effects && tc_unify(ctx, a, b, &cost)) return a;
    tc_trail_rollback(ctx, mark);
    if (a->kind == TC_TY_PRIM && b->kind == TC_TY_PRIM) return NULL;
    cost = 0;
    if (tc_assignable(ctx, a, b, &cost)) return b;
    tc_trail_rollback(ctx, mark);
    cost = 0;
    if (tc_assignable(ctx, b, a, &cost)) return a;
    tc_trail_rollback(ctx, mark);
    if (a->kind == TC_TY_OPTIONAL || b->kind == TC_TY_OPTIONAL) {
        TcType *joined = tc_join_branches(ctx, a->kind == TC_TY_OPTIONAL ? a->as.inner : a,
                                          b->kind == TC_TY_OPTIONAL ? b->as.inner : b);
        return joined ? tc_mk_opt(ctx, joined) : NULL;
    }
    if (a->kind == b->kind && (a->kind == TC_TY_ARRAY || a->kind == TC_TY_METATYPE)) {
        TcType *joined = tc_join_branches(ctx, a->as.inner, b->as.inner);
        return !joined ? NULL : a->kind == TC_TY_ARRAY ? tc_mk_array(ctx, joined) : tc_mk_meta(ctx, joined);
    }
    if (a->kind == TC_TY_TUPLE && b->kind == TC_TY_TUPLE && a->as.tuple.count == b->as.tuple.count) {
        const uint32_t n = a->as.tuple.count;
        TcTupleElem *es = ARENA_ALLOC_N(&ctx->arena, TcTupleElem, n);
        for (uint32_t i = 0; i < n; ++i) {
            StrView la = a->as.tuple.elems[i].label, lb = b->as.tuple.elems[i].label;
            if (la.len && lb.len && !sv_eq(la, lb)) return NULL;
            TcType *je = tc_join_branches(ctx, a->as.tuple.elems[i].type, b->as.tuple.elems[i].type);
            if (!je) return NULL;
            es[i].label = la.len ? la : lb;
            es[i].type = je;
        }
        return tc_mk_tuple(ctx, es, n);
    }
    return common_class(ctx, a, b);
}
