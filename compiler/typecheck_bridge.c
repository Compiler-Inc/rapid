#define _POSIX_C_SOURCE 200809L

#include "typecheck_image.h"

/* `x as T` where no conversion leads to T: a value becomes the object that stands for it in
 * Objective-C, and such an object becomes the value again. Which class that is, the value type
 * says with its conformance to _ObjectiveCBridgeable. */

static TcType *plain(TcContext *ctx, TcType *ty) { return tc_unwrap_alias(ctx, tc_resolve(ctx, ty)); }

static TcImageAnswer either(TcImageAnswer a, TcImageAnswer b) {
    return a == TC_IMAGE_YES || b == TC_IMAGE_YES ? TC_IMAGE_YES : a == TC_IMAGE_UNKNOWN || b == TC_IMAGE_UNKNOWN ? TC_IMAGE_UNKNOWN : TC_IMAGE_NO;
}

static TcImageAnswer both(TcImageAnswer a, TcImageAnswer b) {
    return a == TC_IMAGE_NO || b == TC_IMAGE_NO ? TC_IMAGE_NO : a == TC_IMAGE_UNKNOWN || b == TC_IMAGE_UNKNOWN ? TC_IMAGE_UNKNOWN : TC_IMAGE_YES;
}

static TcImageAnswer converts(TcContext *ctx, TcType *from, TcType *to) {
    uint32_t mark = tc_trail_mark(ctx);
    int32_t cost = 0;
    bool fits = tc_assignable(ctx, from, to, &cost);
    tc_trail_rollback(ctx, mark);
    return fits ? TC_IMAGE_YES : TC_IMAGE_NO;
}

static const TcTypeDef *class_of(const TcContext *ctx, const TcType *ty) {
    if (ty->kind != TC_TY_NOMINAL || ty->as.nominal.type_def_idx >= ctx->typedef_count) return NULL;
    const TcTypeDef *td = &ctx->typedefs[ty->as.nominal.type_def_idx];
    return td->kind == TC_NOM_CLASS || td->kind == TC_NOM_ACTOR ? td : NULL;
}

/* The classes of Core Foundation stand for ones of Foundation, but which is not recorded. */
static bool is_core_class(TcContext *ctx, const TcType *ty) {
    const TcTypeDef *td = class_of(ctx, ty);
    SdkForeign f;
    return td && td->image_id && sdk_foreign(tc_image(ctx), td->image_id, &f) && f.kind == SDK_FOREIGN_CF_CLASS;
}

/* The class of Objective-C that a header bridges this class of Core Foundation to. */
static TcType *bridged_class(TcContext *ctx, const TcTypeDef *td) {
    SdkForeign f;
    if (!td->image_id || !sdk_foreign(tc_image(ctx), td->image_id, &f) || f.kind != SDK_FOREIGN_CF_CLASS || !f.selector || !*f.selector)
        return NULL;
    SdkDeclId id = sdk_objc_class(tc_image(ctx), sv_from_cstr(f.selector));
    uint32_t tid = id ? tc_image_typedef(ctx, id) : TC_NO_INDEX;
    return tid < ctx->typedef_count ? tc_build_owner_self_type(ctx, &ctx->typedefs[tid], tid) : NULL;
}

/* A CTFont stands wherever a UIFont can and the other way round: objects of the two are the same ones. */
bool tc_is_toll_free(TcContext *ctx, TcType *from, TcType *to) {
    if (!ctx->opts.image) return false;
    from = plain(ctx, from), to = plain(ctx, to);
    const TcTypeDef *source = class_of(ctx, from), *target = class_of(ctx, to);
    if (!source || !target || is_core_class(ctx, from) == is_core_class(ctx, to)) return false;
    TcType *object = bridged_class(ctx, is_core_class(ctx, from) ? source : target);
    return object && (is_core_class(ctx, from) ? tc_as_superclass(ctx, object, to->as.nominal.type_def_idx)
                                               : tc_as_superclass(ctx, from, object->as.nominal.type_def_idx)) != NULL;
}

/* Whether the rules here say all that there is to say about the type. */
static bool is_covered(TcContext *ctx, const TcType *ty) {
    if (ty->kind == TC_TY_PRIM || ty->kind == TC_TY_ARRAY || ty->kind == TC_TY_DICT || ty->kind == TC_TY_SET) return true;
    if (ty->kind != TC_TY_NOMINAL || ty->exist || ty->as.nominal.type_def_idx >= ctx->typedef_count || is_core_class(ctx, ty)) return false;
    TcNomKind kind = ctx->typedefs[ty->as.nominal.type_def_idx].kind;
    return kind == TC_NOM_STRUCT || kind == TC_NOM_ENUM || kind == TC_NOM_CLASS || kind == TC_NOM_ACTOR;
}

/* The class of the objects that stand for a value, NULL when there is none. */
static TcType *object_type(TcContext *ctx, TcType *value, bool *unknown) {
    static const char *const protocols[] = {"_ObjectiveCBridgeable", "Error"};
    for (unsigned k = 0; k < 2; ++k) {
        SdkDeclId protocol = sdk_find_nominal(tc_image(ctx), sv_from_cstr("Swift"), sv_from_cstr(protocols[k]));
        TcImageAnswer has = tc_image_conforms(ctx, value, protocol);
        if (has == TC_IMAGE_NO) continue;
        /* Every error becomes an NSError. */
        TcType *object = has == TC_IMAGE_YES && !k ? plain(ctx, tc_image_project(ctx, value, sv_from_cstr("_ObjectiveCType"))) : NULL;
        if (object && class_of(ctx, object)) return object;
        *unknown = true;
        return NULL;
    }
    return NULL;
}

static TcImageAnswer bridges(TcContext *ctx, TcType *from, TcType *to, unsigned depth) {
    from = plain(ctx, from), to = plain(ctx, to);
    if (depth > 24u) return TC_IMAGE_UNKNOWN;
    if (converts(ctx, from, to) == TC_IMAGE_YES) return TC_IMAGE_YES;
    if (to->kind == TC_TY_OPTIONAL)
        return bridges(ctx, from->kind == TC_TY_OPTIONAL ? from->as.inner : from, to->as.inner, depth + 1u);
    /* An optional is an object as a whole. */
    if (from->kind == TC_TY_OPTIONAL) return is_covered(ctx, to) ? TC_IMAGE_NO : TC_IMAGE_UNKNOWN;
    if (!is_covered(ctx, from) || !is_covered(ctx, to)) return TC_IMAGE_UNKNOWN;
    if (from->kind == to->kind && (from->kind == TC_TY_ARRAY || from->kind == TC_TY_SET))
        return bridges(ctx, from->as.inner, to->as.inner, depth + 1u);
    if (from->kind == to->kind && from->kind == TC_TY_DICT)
        return both(bridges(ctx, from->as.dict.key, to->as.dict.key, depth + 1u),
                    bridges(ctx, from->as.dict.val, to->as.dict.val, depth + 1u));
    bool unknown = false;
    TcType *object = class_of(ctx, to) && !class_of(ctx, from) ? object_type(ctx, from, &unknown) : NULL;
    TcImageAnswer out = object ? converts(ctx, object, to) : TC_IMAGE_NO;
    TcType *source = class_of(ctx, from) && !class_of(ctx, to) ? object_type(ctx, to, &unknown) : NULL;
    TcImageAnswer in = source ? converts(ctx, from, source) : TC_IMAGE_NO;
    if (unknown) return TC_IMAGE_UNKNOWN;
    /* Which elements an NSArray may be said to have is a rule of its own. */
    if (in == TC_IMAGE_YES && to->kind != TC_TY_PRIM && to->kind != TC_TY_NOMINAL) return TC_IMAGE_UNKNOWN;
    return either(out, in);
}

/* YES also where the class that stands for `to` is not recorded, but could be that of `from`. */
static bool may_be_object_of(TcContext *ctx, TcType *from, TcType *to) {
    if (converts(ctx, from, to) == TC_IMAGE_YES || tc_is_toll_free(ctx, from, to)) return true;
    const TcTypeDef *source = class_of(ctx, from), *target = class_of(ctx, to);
    return source && target && !is_core_class(ctx, from) && !bridged_class(ctx, target);
}

/* Objects of Core Foundation do not say what class they are of, so `value as? target` would always succeed. The stock compiler
 * refuses it unless `value as target` is right, and so does this if that is known. */
bool tc_always_core_class(TcContext *ctx, TcType *value, TcType *target) {
    if (!ctx->opts.image) return false;
    value = plain(ctx, tc_literal_default(ctx, tc_force_implicit(ctx, value))), target = plain(ctx, target);
    if (tc_type_has_unknown(ctx, value, 0) || tc_type_has_variable(ctx, value, 0)) return false;
    const TcType *instance = target;
    while (instance->kind == TC_TY_METATYPE) instance = plain(ctx, instance->as.inner);
    if (!is_core_class(ctx, instance) || may_be_object_of(ctx, value, target)) return false;
    if (value->kind == TC_TY_OPTIONAL || target->kind == TC_TY_METATYPE || class_of(ctx, value)) return true;
    bool unknown = false;
    TcType *object = object_type(ctx, value, &unknown);
    return !unknown && !(object && may_be_object_of(ctx, object, target));
}

/* Whether `value as target` is wrong for certain. */
bool tc_cannot_coerce(TcContext *ctx, TcType *value, TcType *target) {
    if (!ctx->opts.image) return false;
    value = tc_literal_default(ctx, tc_force_implicit(ctx, value));
    if (tc_type_has_unknown(ctx, value, 0) || tc_type_has_variable(ctx, value, 0) ||
        tc_type_has_unknown(ctx, target, 0) || tc_type_has_variable(ctx, target, 0)) return false;
    return bridges(ctx, value, target, 0) == TC_IMAGE_NO;
}
