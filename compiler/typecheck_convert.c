#define _POSIX_C_SOURCE 200809L

#include "typecheck_image.h"

/* Conformance, conversion and unification. */

/* What a conversion counts between two overloads. `plain` is the cost without an image. */
int32_t tc_conversion_cost(const TcContext *ctx, TcConversion conversion, int32_t plain) {
    static const int32_t costs[] = {0, 1, 1 << 3, 1 << 4, 1 << 5, 1 << 6, 1 << 10, 1 << 13, 1 << 15, 1 << 16, 1 << 18, 1 << 18, 1 << 21};
    return ctx->opts.image ? costs[conversion] : plain;
}

int32_t tc_literal_cost(const TcContext *ctx, bool collection, int32_t plain) {
    return tc_conversion_cost(ctx, collection ? TC_CONV_LIST_LITERAL : TC_CONV_LITERAL, plain);
}

const char *const *tc_text_protocols(const TcTypeVar *text) {
    static const char *const all[] = {"ExpressibleByUnicodeScalarLiteral", "ExpressibleByExtendedGraphemeClusterLiteral",
                                      "ExpressibleByStringLiteral", NULL};
    return text->one_scalar ? all : text->one_cluster ? all + 1 : all + 2;
}

static bool lit_compat(TcContext *ctx, const TcTypeVar *var, TcType *target, int32_t *out_cost) {
    const TcLitKind lk = var->lit_kind;
    if (lk == TC_LIT_NONE) {
        *out_cost = 0;
        return true;
    }
    target = tc_unwrap_alias(ctx, tc_resolve(ctx, target));
    if (target->kind == TC_TY_ERROR || target->kind == TC_TY_VAR) {
        *out_cost = 0;
        return true;
    }
    if (target->kind == TC_TY_ANY) {
        if (ctx->opts.image && ((target->exist & TC_EXIST_ANY_OBJECT) || lk == TC_LIT_NIL)) return false;
        *out_cost = tc_conversion_cost(ctx, TC_CONV_ANY, 10);
        return true;
    }
    switch (lk) {
        case TC_LIT_INT:
            if (target->kind == TC_TY_PRIM && tc_prim_is_int(target->as.prim)) {
                *out_cost = (target->as.prim == TC_PRIM_INT) ? 0 : 1;
                return true;
            }
            if (target->kind == TC_TY_PRIM && tc_prim_is_float(target->as.prim)) {
                *out_cost = 1;
                return true;
            }
            return false;
        case TC_LIT_FLOAT:
            if (target->kind == TC_TY_PRIM && tc_prim_is_float(target->as.prim)) {
                *out_cost = (target->as.prim == TC_PRIM_DOUBLE) ? 0 : 1;
                return true;
            }
            return false;
        case TC_LIT_STRING:
            if (target->kind == TC_TY_PRIM && target->as.prim == TC_PRIM_STRING) {
                *out_cost = 0;
                return true;
            }
            if (target->kind == TC_TY_PRIM &&
                ((target->as.prim == TC_PRIM_CHARACTER && var->one_cluster) ||
                 target->as.prim == TC_PRIM_SUBSTRING ||
                 target->as.prim == TC_PRIM_STATIC_STRING)) {
                *out_cost = 1;
                return true;
            }
            if (target->kind == TC_TY_NOMINAL && !ctx->opts.image &&
                (sv_eq_cstr(target->as.nominal.name, "LocalizedStringKey") ||
                 sv_eq_cstr(target->as.nominal.name, "LocalizedStringResource"))) {
                *out_cost = 1;
                return true;
            }
            return false;
        case TC_LIT_NIL:
            if (target->kind == TC_TY_OPTIONAL) {
                *out_cost = 0;
                return true;
            }
            return false;
        case TC_LIT_EMPTY_ARRAY:
            if (target->kind == TC_TY_ARRAY) { *out_cost = 0; return true; }
            if (target->kind == TC_TY_SET) { *out_cost = 1; return true; }
            return false;
        case TC_LIT_EMPTY_DICT:
            if (target->kind == TC_TY_DICT) { *out_cost = 0; return true; }
            return false;
        default:
            return true;
    }
}

bool tc_is_protocol_self(const TcContext *ctx, const TcType *ty) {
    return ty->kind == TC_TY_NOMINAL && !ty->as.nominal.module.len && sv_eq_cstr(ty->as.nominal.name, "Self") &&
           ty->as.nominal.type_def_idx < ctx->typedef_count &&
           ctx->typedefs[ty->as.nominal.type_def_idx].kind == TC_NOM_PROTOCOL;
}

/* Members of parameters have bounds too, and a protocol can refine that of the literal. */
static bool states_literal(TcContext *ctx, const TcTypeVar *var, TcType *param) {
    const TcLitKind lk = var->lit_kind;
    static const char *const stated[] = {
        [TC_LIT_INT] = "ExpressibleByIntegerLiteral", [TC_LIT_FLOAT] = "ExpressibleByFloatLiteral",
        [TC_LIT_NIL] = "ExpressibleByNilLiteral",
        [TC_LIT_EMPTY_ARRAY] = "ExpressibleByArrayLiteral", [TC_LIT_EMPTY_DICT] = "ExpressibleByDictionaryLiteral"};
    if (lk == TC_LIT_STRING)
        for (const char *const *p = tc_text_protocols(var); *p; ++p)
            if (tc_image_conforms_to(ctx, param, sv_from_cstr(*p))) return true;
    return lk < sizeof(stated) / sizeof(stated[0]) && stated[lk] &&
           tc_image_conforms_to(ctx, param, sv_from_cstr(stated[lk]));
}

/* Whether the bounds of a type parameter allow a literal of this kind. */
static bool literal_parameter(TcContext *ctx, const TcTypeVar *var, TcType *param) {
    const TcLitKind lk = var->lit_kind;
    static const struct { TcLitKind kind; const char *protocol; } allowed[] = {
        {TC_LIT_INT, "ExpressibleByIntegerLiteral"}, {TC_LIT_INT, "Numeric"},
        {TC_LIT_INT, "BinaryInteger"}, {TC_LIT_INT, "FloatingPoint"},
        {TC_LIT_FLOAT, "ExpressibleByFloatLiteral"}, {TC_LIT_FLOAT, "BinaryFloatingPoint"},
        {TC_LIT_STRING, "ExpressibleByStringLiteral"}, {TC_LIT_STRING, "ExpressibleByStringInterpolation"},
        {TC_LIT_STRING, "StringProtocol"}, {TC_LIT_NIL, "ExpressibleByNilLiteral"},
        {TC_LIT_EMPTY_ARRAY, "ExpressibleByArrayLiteral"}, {TC_LIT_EMPTY_ARRAY, "SetAlgebra"},
        {TC_LIT_EMPTY_DICT, "ExpressibleByDictionaryLiteral"}};
    for (size_t i = 0; i < sizeof(allowed) / sizeof(allowed[0]); ++i)
        if (allowed[i].kind == lk && tc_gen_param_satisfies_proto(ctx, param, allowed[i].protocol)) return true;
    if (var->one_scalar && tc_gen_param_satisfies_proto(ctx, param, "ExpressibleByUnicodeScalarLiteral")) return true;
    if (var->one_cluster && tc_gen_param_satisfies_proto(ctx, param, "ExpressibleByExtendedGraphemeClusterLiteral")) return true;
    return ctx->opts.image && states_literal(ctx, var, param);
}

bool tc_td_declares_protocol(const TcTypeDef *td, StrView proto_name) {
    if (!td) return false;
    for (uint32_t i = 0; i < td->inherit_count; i++) {
        if (sv_eq(td->inherits[i], proto_name)) return true;
    }
    return false;
}

bool tc_td_has_member_named(const TcTypeDef *td, const char *name, bool want_static, TcMemberKind kind) {
    if (!td) return false;
    for (uint32_t i = 0; i < td->member_count; i++) {
        const TcMemberDef *m = &td->members[i];
        if (m->kind == kind && m->is_static == want_static && sv_eq_cstr(m->name, name)) {
            return true;
        }
    }
    return false;
}

bool tc_td_enum_has_payload_case(const TcTypeDef *td) {
    if (!td || td->kind != TC_NOM_ENUM) return false;
    for (uint32_t i = 0; i < td->member_count; i++) {
        const TcMemberDef *m = &td->members[i];
        if (m->kind == TC_MEM_CASE && m->param_count > 0) return true;
    }
    return false;
}

static bool td_enum_has_any_case(const TcTypeDef *td) {
    if (!td || td->kind != TC_NOM_ENUM) return false;
    for (uint32_t i = 0; i < td->member_count; i++) {
        if (td->members[i].kind == TC_MEM_CASE) return true;
    }
    return false;
}

void tc_record_deferred_hashable(TcContext *ctx, TcType *ty, SrcLoc loc, const char *role) {
    if (!ctx || !ty || ctx->silent) return;
    tc_grow((void **)&ctx->deferred_hashable, &ctx->deferred_hashable_cap,
            sizeof(TcDeferredHashable), ctx->deferred_hashable_count + 1u);
    ctx->deferred_hashable[ctx->deferred_hashable_count++] = (TcDeferredHashable){ty, loc, role, ctx->cur_file};
}

/* Protocols of the standard types that need no table to answer. */
bool tc_prim_conforms(TcPrimKind p, StrView proto) {
    static const char *const every[] = {"CustomDebugStringConvertible", "CustomReflectable"};
    static const char *const number[] = {"SignedNumeric", "Strideable", "CVarArg", "SIMDScalar",
        "LosslessStringConvertible", "ExpressibleByIntegerLiteral"};
    static const char *const whole[] = {"FixedWidthInteger", "CodingKeyRepresentable"};
    static const char *const real[] = {"BinaryFloatingPoint", "ExpressibleByFloatLiteral"};
    static const char *const text[] = {"StringProtocol", "RangeReplaceableCollection",
        "BidirectionalCollection", "Collection", "Sequence", "TextOutputStream",
        "TextOutputStreamable", "LosslessStringConvertible", "ExpressibleByStringLiteral",
        "ExpressibleByStringInterpolation"};
    static const char *const character[] = {"ExpressibleByUnicodeScalarLiteral",
        "ExpressibleByExtendedGraphemeClusterLiteral"};
#define TC_ANY_OF(list) \
    for (size_t i = 0; i < sizeof(list) / sizeof(list[0]); ++i) if (sv_eq_cstr(proto, list[i])) return true
    if (p != TC_PRIM_VOID && p != TC_PRIM_NEVER) { TC_ANY_OF(every); }
    if (tc_prim_is_numeric(p) && !(p >= TC_PRIM_UINT && p <= TC_PRIM_UINT64 &&
                                   sv_eq_cstr(proto, "SignedNumeric"))) { TC_ANY_OF(number); }
    if (tc_prim_is_int(p)) {
        TC_ANY_OF(whole);
        if (sv_eq_cstr(proto, p >= TC_PRIM_UINT ? "UnsignedInteger" : "SignedInteger")) return true;
    }
    if (tc_prim_is_float(p)) { TC_ANY_OF(real); }
    if (p == TC_PRIM_STRING || p == TC_PRIM_SUBSTRING) { TC_ANY_OF(text); }
    if (p == TC_PRIM_STRING || p == TC_PRIM_SUBSTRING || p == TC_PRIM_CHARACTER ||
        p == TC_PRIM_STATIC_STRING) { TC_ANY_OF(character); }
#undef TC_ANY_OF
    return (p == TC_PRIM_BOOL || p == TC_PRIM_CHARACTER) && sv_eq_cstr(proto, "LosslessStringConvertible");
}

bool tc_nominal_is_subtype_of(TcContext *ctx, uint32_t sub_idx, StrView super_name, uint32_t depth) {
    if (sub_idx == TC_NO_INDEX || sub_idx >= ctx->typedef_count || depth > 16u) return false;
    if (ctx->opts.image) return tc_image_is_kind_of(ctx, sub_idx, super_name);
    TcTypeDef *td = &ctx->typedefs[sub_idx];
    if (sv_eq(td->name, super_name)) return true;

    /* Stdlib protocol refinements: Hashable/Comparable -> Equatable; Codable -> Encodable & Decodable */
    if (sv_eq_cstr(super_name, "Equatable")) {
        if (tc_td_declares_protocol(td, sv_from_cstr("Hashable")) ||
            tc_td_declares_protocol(td, sv_from_cstr("Comparable")) ||
            tc_td_declares_protocol(td, sv_from_cstr("RawRepresentable")) ||
            tc_td_has_member_named(td, "==", true, TC_MEM_FUNC)) {
            return true;
        }
        /* Plain enums without associated values & raw-valued enums synthesize Equatable automatically */
        if (td->kind == TC_NOM_ENUM && !td->is_builtin && !td->is_from_sdk &&
            (td->raw_type != NULL || (td_enum_has_any_case(td) && !tc_td_enum_has_payload_case(td)))) {
            return true;
        }
    }
    if (sv_eq_cstr(super_name, "Hashable")) {
        if (tc_td_has_member_named(td, "hash", false, TC_MEM_FUNC)) {
            return true;
        }
        /* Plain enums without associated values & raw-valued enums synthesize Hashable automatically */
        if (td->kind == TC_NOM_ENUM && !td->is_builtin && !td->is_from_sdk &&
            (td->raw_type != NULL || (td_enum_has_any_case(td) && !tc_td_enum_has_payload_case(td)))) {
            return true;
        }
    }
    /* The cases of an enum with a raw type hold no values that could be unsafe to share. */
    if ((sv_eq_cstr(super_name, "RawRepresentable") || sv_eq_cstr(super_name, "Sendable")) &&
        td->kind == TC_NOM_ENUM && td->raw_type) return true;
    if (sv_eq_cstr(super_name, "Encodable") || sv_eq_cstr(super_name, "Decodable")) {
        if (tc_td_declares_protocol(td, sv_from_cstr("Codable"))) return true;
        if (sv_eq_cstr(super_name, "Encodable") && tc_td_has_member_named(td, "encode", false, TC_MEM_FUNC)) {
            return true;
        }
    }
    if (sv_eq_cstr(super_name, "Codable")) {
        if (tc_td_declares_protocol(td, sv_from_cstr("Encodable")) &&
            tc_td_declares_protocol(td, sv_from_cstr("Decodable"))) {
            return true;
        }
    }
    if (sv_eq_cstr(super_name, "Comparable")) {
        if (tc_td_has_member_named(td, "<", true, TC_MEM_FUNC)) return true;
    }
    if (sv_eq_cstr(super_name, "AnyObject")) {
        if (td->kind == TC_NOM_CLASS || td->kind == TC_NOM_ACTOR) return true;
        if (ctx->opts.sdk_v2 && td->is_from_sdk) {
            char sub_buf[128];
            if (td->name.len > 0 && td->name.len < sizeof(sub_buf)) {
                memcpy(sub_buf, td->name.ptr, td->name.len);
                sub_buf[td->name.len] = '\0';
                if (sdk_v2_is_objc_subclass(ctx->opts.sdk_v2, sub_buf, "AnyObject")) return true;
            }
        }
        return false;
    }

    if (ctx->opts.sdk_v2 && td->is_from_sdk) {
        char sub_buf[128], sup_buf[128];
        if (td->name.len > 0 && td->name.len < sizeof(sub_buf) &&
            super_name.len > 0 && super_name.len < sizeof(sup_buf)) {
            memcpy(sub_buf, td->name.ptr, td->name.len);
            sub_buf[td->name.len] = '\0';
            memcpy(sup_buf, super_name.ptr, super_name.len);
            sup_buf[super_name.len] = '\0';
            if (sdk_v2_is_objc_subclass(ctx->opts.sdk_v2, sub_buf, sup_buf)) {
                return true;
            }
        }
    }

    uint32_t icount = td->inherit_count;
    for (uint32_t i = 0; i < icount; i++) {
        StrView inh = ctx->typedefs[sub_idx].inherits[i];
        if (sv_eq(inh, super_name)) return true;
        uint32_t p_idx = tc_find_typedef_idx(ctx, inh);
        if (p_idx == TC_NO_INDEX) {
            p_idx = tc_sdk_find_and_register_type(ctx, sv_empty(), inh);
        }
        if (p_idx != TC_NO_INDEX && p_idx != sub_idx) {
            if (tc_nominal_is_subtype_of(ctx, p_idx, super_name, depth + 1u)) {
                return true;
            }
        }
    }
    return false;
}

/* `enum Failure: ReportedError` where ReportedError is in a module that was
 * not read: what that inherits is not known. Another file can hold the import. */
static bool has_unread_parent(TcContext *ctx, uint32_t tid, unsigned depth) {
    if (tid >= ctx->typedef_count || !ctx->typedefs[tid].ast_decl || depth > 8u) return false;
    for (uint32_t i = 0; i < ctx->typedefs[tid].inherit_count; ++i) {
        StrView name = ctx->typedefs[tid].inherits[i];
        uint32_t parent = tc_find_typedef_idx(ctx, name);
        if (parent == TC_NO_INDEX) parent = tc_sdk_find_and_register_type(ctx, sv_empty(), name);
        if (parent == TC_NO_INDEX || (parent != tid && has_unread_parent(ctx, parent, depth + 1u))) return true;
    }
    return false;
}

/* Conformances added by source extensions or listed in the library table.
 * An undeclared protocol cannot be refuted. */
bool tc_extended_conforms(TcContext *ctx, uint32_t tid, StrView proto) {
    if (tid == TC_NO_INDEX) return false;
    if (ctx->opts.image) return tc_image_is_kind_of(ctx, tid, proto);
    if (ctx->typedefs[tid].kind == TC_NOM_ACTOR) {
        const AstDecl *d = ctx->typedefs[tid].ast_decl;
        const bool distributed = d && (d->mods & MOD_DISTRIBUTED);
        if (sv_eq_cstr(proto, "Sendable") || sv_eq_cstr(proto, distributed ? "DistributedActor" : "Actor")) return true;
        if (distributed && (sv_eq_cstr(proto, "Hashable") || sv_eq_cstr(proto, "Equatable") ||
                            sv_eq_cstr(proto, "Identifiable"))) return true;
    }
    if (tc_nominal_is_subtype_of(ctx, tid, proto, 0) || tc_table_conforms(ctx, tid, proto)) return true;
    if (!ctx->opts.sdk_v2 || tc_find_typedef_idx(ctx, proto) != TC_NO_INDEX) return false;
    return tc_sdk_find_and_register_type(ctx, sv_empty(), proto) == TC_NO_INDEX;
}

static bool structural_conforms(TcContext *ctx, TcType *ty, StrView proto) {
    const char *name = ty->kind == TC_TY_ARRAY ? "Array" : ty->kind == TC_TY_SET ? "Set"
                     : ty->kind == TC_TY_DICT ? "Dictionary" : ty->kind == TC_TY_OPTIONAL ? "Optional" : NULL;
    if (!name) return false;
    if (ty->kind != TC_TY_OPTIONAL && (sv_eq_cstr(proto, "CustomStringConvertible") ||
        sv_eq_cstr(proto, "CustomDebugStringConvertible") || sv_eq_cstr(proto, "Sequence") ||
        sv_eq_cstr(proto, "Collection"))) return true;
    if (ty->kind == TC_TY_ARRAY && (sv_eq_cstr(proto, "RangeReplaceableCollection") ||
        sv_eq_cstr(proto, "ExpressibleByArrayLiteral"))) return true;
    uint32_t tid = tc_find_typedef_idx(ctx, sv_from_cstr(name));
    return tc_extended_conforms(ctx, tid, proto) ||
           (tid != TC_NO_INDEX && tc_conditional_conformance(ctx, tid, ty, proto));
}

bool tc_check_type_conforms(TcContext *ctx, TcType *ty, StrView proto_name, uint32_t depth) {
    if (!ctx || !ty || depth > 16u) return true;
    /* A missing Sendable is only a warning before language mode 6. With the image it is counted: see tc_excuses. */
    if (!ctx->opts.image && ctx->opts.language_mode && ctx->opts.language_mode < 6u &&
        (sv_eq_cstr(proto_name, "Sendable") || sv_eq_cstr(proto_name, "SendableMetatype"))) return true;
    ty = tc_unwrap_alias(ctx, tc_resolve(ctx, ty));
    if (ty->kind == TC_TY_ERROR || ty->kind == TC_TY_VAR || ty->kind == TC_TY_GEN_PARAM) {
        return true;
    }
    if (ctx->opts.image) return tc_image_conforms_to(ctx, ty, proto_name);
    if (memchr(proto_name.ptr, '&', proto_name.len)) {
        uint32_t idx = tc_find_typedef_idx(ctx, proto_name);
        if (idx == TC_NO_INDEX) return true;
        StrView *names = ctx->typedefs[idx].inherits;
        for (uint32_t i = 0, n = ctx->typedefs[idx].inherit_count; i < n; ++i)
            if (!tc_check_type_conforms(ctx, ty, names[i], depth + 1u)) return false;
        return true;
    }
    if (sv_eq_cstr(proto_name, "MutableCollection")) {
        if (ty->kind == TC_TY_ARRAY) return true;
        if (ty->kind == TC_TY_NOMINAL && ty->as.nominal.type_arg_count == 1 &&
            ty->as.nominal.type_def_idx < ctx->typedef_count &&
            ctx->typedefs[ty->as.nominal.type_def_idx].is_builtin) {
            StrView name = ty->as.nominal.name;
            if (sv_eq_cstr(name, "ArraySlice") || sv_eq_cstr(name, "ContiguousArray")) return true;
            if (sv_eq_cstr(name, "Slice"))
                return tc_check_type_conforms(ctx, ty->as.nominal.type_args[0], proto_name, depth + 1);
        }
    }
    if (sv_eq_cstr(proto_name, "Sequence") || sv_eq_cstr(proto_name, "Collection") ||
        sv_eq_cstr(proto_name, "BidirectionalCollection") ||
        sv_eq_cstr(proto_name, "RandomAccessCollection")) {
        if (ty->kind == TC_TY_ARRAY) return true;
        if (ty->kind == TC_TY_NOMINAL && ty->as.nominal.type_arg_count == 1 &&
            (sv_eq_cstr(ty->as.nominal.name, "Range") ||
             sv_eq_cstr(ty->as.nominal.name, "ClosedRange") ||
             (sv_eq_cstr(proto_name, "Sequence") && sv_eq_cstr(ty->as.nominal.name, "PartialRangeFrom")))) {
            TcType *bound = tc_resolve(ctx, ty->as.nominal.type_args[0]);
            if (bound->kind == TC_TY_PRIM) return tc_prim_is_int(bound->as.prim);
            if (bound->kind == TC_TY_VAR)
                return ctx->tvars[bound->as.var.id].lit_kind == TC_LIT_INT;
            /* Ranges of other types can be walked when their stride is an integer. */
            if (bound->kind == TC_TY_NOMINAL && tc_check_type_conforms(ctx, bound, sv_from_cstr("Strideable"), depth + 1u)) {
                TcType *stride = tc_project_type(ctx, bound, sv_from_cstr("Stride"));
                stride = stride ? tc_unwrap_alias(ctx, tc_resolve(ctx, stride)) : NULL;
                return !stride || stride->kind != TC_TY_PRIM || tc_prim_is_int(stride->as.prim);
            }
            return bound->kind == TC_TY_GEN_PARAM || bound->kind == TC_TY_ERROR;
        }
        if (!sv_eq_cstr(proto_name, "RandomAccessCollection") && ty->kind == TC_TY_PRIM &&
            (ty->as.prim == TC_PRIM_STRING || ty->as.prim == TC_PRIM_SUBSTRING)) return true;
        if ((ty->kind == TC_TY_SET || ty->kind == TC_TY_DICT) &&
            (sv_eq_cstr(proto_name, "Sequence") || sv_eq_cstr(proto_name, "Collection"))) return true;
    }
    if (ty->kind == TC_TY_FUNC || ty->kind == TC_TY_METATYPE || ty->kind == TC_TY_ANY) {
        return sv_eq_cstr(proto_name, "Sendable") || sv_eq_cstr(proto_name, "Copyable") ||
               structural_conforms(ctx, ty, proto_name);
    }
    if (ty->kind == TC_TY_PRIM && ty->as.prim == TC_PRIM_NEVER &&
        (sv_eq_cstr(proto_name, "Error") || sv_eq_cstr(proto_name, "Sendable") ||
         sv_eq_cstr(proto_name, "Copyable") || sv_eq_cstr(proto_name, "Equatable") ||
         sv_eq_cstr(proto_name, "Hashable") || sv_eq_cstr(proto_name, "Comparable") ||
         sv_eq_cstr(proto_name, "Codable") || sv_eq_cstr(proto_name, "Encodable") ||
         sv_eq_cstr(proto_name, "Decodable") || sv_eq_cstr(proto_name, "Identifiable"))) return true;
    if (ty->kind == TC_TY_PRIM && ty->as.prim == TC_PRIM_VOID &&
        (sv_eq_cstr(proto_name, "Sendable") || sv_eq_cstr(proto_name, "Copyable"))) return true;
    if (ty->kind == TC_TY_PRIM) {
        if (sv_eq_cstr(proto_name, "Equatable") || sv_eq_cstr(proto_name, "Hashable") ||
            sv_eq_cstr(proto_name, "CustomStringConvertible") || sv_eq_cstr(proto_name, "Sendable") ||
            sv_eq_cstr(proto_name, "Codable") || sv_eq_cstr(proto_name, "Encodable") ||
            sv_eq_cstr(proto_name, "Decodable") || sv_eq_cstr(proto_name, "Copyable")) {
            return ty->as.prim != TC_PRIM_VOID && ty->as.prim != TC_PRIM_NEVER;
        }
        if (sv_eq_cstr(proto_name, "Comparable")) {
            return tc_prim_is_comparable(ty->as.prim);
        }
        if (sv_eq_cstr(proto_name, "Numeric") || sv_eq_cstr(proto_name, "AdditiveArithmetic")) {
            return tc_prim_is_numeric(ty->as.prim);
        }
        if (sv_eq_cstr(proto_name, "BinaryInteger")) return tc_prim_is_int(ty->as.prim);
        if (sv_eq_cstr(proto_name, "FloatingPoint")) return tc_prim_is_float(ty->as.prim);
        if (tc_prim_conforms(ty->as.prim, proto_name)) return true;
        return tc_extended_conforms(ctx, tc_find_typedef_idx(ctx, sv_from_cstr(tc_prim_name(ty->as.prim))), proto_name);
    }
    if (ty->kind == TC_TY_OPTIONAL || ty->kind == TC_TY_ARRAY) {
        if (sv_eq_cstr(proto_name, "Equatable") || sv_eq_cstr(proto_name, "Hashable") ||
            sv_eq_cstr(proto_name, "Codable") || sv_eq_cstr(proto_name, "Encodable") ||
            sv_eq_cstr(proto_name, "Decodable")) {
            return tc_check_type_conforms(ctx, ty->as.inner, proto_name, depth + 1u);
        }
        return sv_eq_cstr(proto_name, "Sendable") || sv_eq_cstr(proto_name, "Copyable") ||
               structural_conforms(ctx, ty, proto_name);
    }
    if (ty->kind == TC_TY_SET) {
        if (sv_eq_cstr(proto_name, "Equatable") || sv_eq_cstr(proto_name, "Hashable")) {
            return tc_check_type_conforms(ctx, ty->as.inner, sv_from_cstr("Hashable"), depth + 1u);
        }
        if (sv_eq_cstr(proto_name, "Codable") || sv_eq_cstr(proto_name, "Encodable") ||
            sv_eq_cstr(proto_name, "Decodable")) {
            return tc_check_type_conforms(ctx, ty->as.inner, proto_name, depth + 1u);
        }
        return sv_eq_cstr(proto_name, "Sendable") || sv_eq_cstr(proto_name, "Copyable") ||
               structural_conforms(ctx, ty, proto_name);
    }
    if (ty->kind == TC_TY_DICT) {
        if (sv_eq_cstr(proto_name, "Equatable") || sv_eq_cstr(proto_name, "Hashable") ||
            sv_eq_cstr(proto_name, "Codable") || sv_eq_cstr(proto_name, "Encodable") ||
            sv_eq_cstr(proto_name, "Decodable")) {
            return tc_check_type_conforms(ctx, ty->as.dict.key, proto_name, depth + 1u) &&
                   tc_check_type_conforms(ctx, ty->as.dict.val, proto_name, depth + 1u);
        }
        return sv_eq_cstr(proto_name, "Sendable") || sv_eq_cstr(proto_name, "Copyable") ||
               structural_conforms(ctx, ty, proto_name);
    }
    if (ty->kind == TC_TY_TUPLE) {
        if (sv_eq_cstr(proto_name, "Equatable") || sv_eq_cstr(proto_name, "Hashable") ||
            sv_eq_cstr(proto_name, "Comparable") || sv_eq_cstr(proto_name, "Sendable") ||
            sv_eq_cstr(proto_name, "Copyable")) {
            if (ty->as.tuple.count > 6u && !sv_eq_cstr(proto_name, "Sendable") &&
                !sv_eq_cstr(proto_name, "Copyable")) return false;
            for (uint32_t i = 0; i < ty->as.tuple.count; i++) {
                if (!tc_check_type_conforms(ctx, ty->as.tuple.elems[i].type, proto_name, depth + 1u)) {
                    return false;
                }
            }
            return true;
        }
        return false;
    }
    if (ty->kind == TC_TY_NOMINAL) {
        if (sv_eq_cstr(proto_name, "Sendable") &&
            (ty->as.nominal.sendable_keypath || (ty->exist & TC_EXIST_SENDABLE))) return true;
        uint32_t tid = ty->as.nominal.type_def_idx;
        if (tid == TC_NO_INDEX) {
            tid = tc_find_typedef_idx_in_mod(ctx, ty->as.nominal.module, ty->as.nominal.name);
            if (tid != TC_NO_INDEX) tc_bind_nominal(ctx, ty, tid);
        }
        /* A library type that the table does not have cannot be refuted, nor one of
         * which it has the extensions only. */
        if (tid == TC_NO_INDEX) return ctx->opts.sdk_v2 != NULL;
        if (ctx->typedefs[tid].only_extended) return true;
        if (sv_eq_cstr(ty->as.nominal.name, "Self") &&
            ((ctx->self_sendable && sv_eq_cstr(proto_name, "Sendable")) ||
             ((ctx->self_sendable || ctx->self_sendable_metatype) && sv_eq_cstr(proto_name, "SendableMetatype")))) return true;
        TcTypeDef *td = &ctx->typedefs[tid];
        /* The table leaves out that a generic library type is Sendable when
         * its arguments are, so that cannot be refuted from the table. */
        if (ctx->opts.sdk_v2 && !td->ast_decl && ty->as.nominal.type_arg_count && sv_eq_cstr(proto_name, "Sendable") &&
            td->kind != TC_NOM_PROTOCOL) {
            bool all = true;
            for (uint32_t i = 0; all && i < ty->as.nominal.type_arg_count; ++i)
                all = tc_check_type_conforms(ctx, ty->as.nominal.type_args[i], proto_name, depth + 1u);
            if (all) return true;
            td = &ctx->typedefs[tid];
        }
        /* Result<Success, Failure> conditional Equatable / Hashable */
        if (sv_eq_cstr(td->name, "Result") && td->is_builtin && ty->as.nominal.type_arg_count == 2) {
            if (sv_eq_cstr(proto_name, "Equatable") || sv_eq_cstr(proto_name, "Hashable")) {
                return tc_check_type_conforms(ctx, ty->as.nominal.type_args[0], proto_name, depth + 1u) &&
                       tc_check_type_conforms(ctx, ty->as.nominal.type_args[1], proto_name, depth + 1u);
            }
        }
        /* Range / ClosedRange conditional Equatable / Hashable / Codable */
        if ((sv_eq_cstr(td->name, "Range") || sv_eq_cstr(td->name, "ClosedRange")) &&
            td->is_builtin && ty->as.nominal.type_arg_count == 1) {
            if (sv_eq_cstr(proto_name, "Equatable") || sv_eq_cstr(proto_name, "Hashable") ||
                sv_eq_cstr(proto_name, "Codable") || sv_eq_cstr(proto_name, "Encodable") ||
                sv_eq_cstr(proto_name, "Decodable")) {
                return tc_check_type_conforms(ctx, ty->as.nominal.type_args[0], proto_name, depth + 1u);
            }
        }
        if (tc_extended_conforms(ctx, tid, proto_name) || tc_conditional_conformance(ctx, tid, ty, proto_name)) return true;
        td = &ctx->typedefs[tid];
        /* The same goes for every conformance that depends on the elements of a standard type. */
        if (td->is_builtin && td->kind == TC_NOM_STRUCT && ty->as.nominal.type_arg_count && !td->ast_decl &&
            tc_nominal_is_subtype_of(ctx, tid, sv_from_cstr("Sequence"), 0)) {
            bool all = true;
            for (uint32_t i = 0; all && i < ty->as.nominal.type_arg_count; ++i)
                all = tc_check_type_conforms(ctx, ty->as.nominal.type_args[i], proto_name, depth + 1u);
            if (all) return true;
        }
        if (sv_eq_cstr(proto_name, "Sendable") && tc_implicitly_sendable(ctx, tid, depth)) return true;
        return sv_eq_cstr(proto_name, "Codable") && ctx->typedefs[tid].conditional &&
               tc_check_type_conforms(ctx, ty, sv_from_cstr("Encodable"), depth + 1u) &&
               tc_check_type_conforms(ctx, ty, sv_from_cstr("Decodable"), depth + 1u);
    }
    return false;
}

bool tc_type_conforms_to(TcContext *ctx, TcType *ty, const char *protocol_name) {
    if (!ctx || !ty || !protocol_name || !protocol_name[0]) return false;
    return tc_check_type_conforms(ctx, ty, sv_from_cstr(protocol_name), 0);
}

/* `typedef double Name;` in a C header. The table keeps the name, but not
 * the type it stands for. */
bool tc_is_c_typedef(TcContext *ctx, const TcType *ty) {
    if (ty->kind != TC_TY_NOMINAL || ty->as.nominal.type_def_idx >= ctx->typedef_count) return false;
    const TcTypeDef *td = &ctx->typedefs[ty->as.nominal.type_def_idx];
    return td->is_from_sdk && td->sdk_v2_is_c_struct && !td->inherit_count && !td->gen_param_count && !td->ast_decl &&
           ctx->opts.sdk_v2 && !ctx->opts.sdk_v2->types[td->sdk_v2_type_idx].member_count;
}

bool tc_is_any_hashable(const TcContext *ctx, const TcType *ty) {
    return ty->kind == TC_TY_NOMINAL && sv_eq_cstr(ty->as.nominal.name, "AnyHashable") && ty->as.nominal.type_def_idx < ctx->typedef_count &&
           !ctx->typedefs[ty->as.nominal.type_def_idx].ast_decl;
}

/* Without an image, what the table says about interpolation holds for literals too. */
static bool takes_text(TcContext *ctx, const TcTypeVar *text, uint32_t tid) {
    for (const char *const *p = tc_text_protocols(text); *p; ++p)
        if (tc_extended_conforms(ctx, tid, sv_from_cstr(*p))) return true;
    return !ctx->opts.image && tc_extended_conforms(ctx, tid, sv_from_cstr("ExpressibleByStringInterpolation"));
}

/* A qualified bound can have the same last name as another protocol. */
static bool fits_binding_bound(TcContext *ctx, TcType *type, const AstType *part) {
    StrView name = part->as.named.name.name;
    if (!ctx->opts.image) return tc_check_type_conforms(ctx, type, name, 0);
    TcNameRef ref;
    TcType *owner;
    if (tc_lookup_written_type(ctx, part, &ref, &owner) && ref.tid < ctx->typedef_count &&
        (ctx->typedefs[ref.tid].kind == TC_NOM_PROTOCOL || ctx->typedefs[ref.tid].kind == TC_NOM_CLASS))
        return tc_image_conforms_to_def(ctx, type, ref.tid) || tc_excuses(ctx, ref.tid);
    return tc_image_conforms_to(ctx, type, name);
}

/* In `let x: T? = try? read()` the result variable can bind to T? itself if
 * that type meets its bounds. Otherwise try the payload, charging for each
 * optional promotion. The call still checks all its requirements. */
static TcType *optional_binding(TcContext *ctx, TcType *target, const AstType *bound, int32_t *cost) {
    const AstType *parts[TC_MAX_SUBSTITUTIONS];
    uint32_t count = tc_bound_parts(ctx, bound, parts, 0, TC_MAX_SUBSTITUTIONS);
    if (count == TC_MAX_SUBSTITUTIONS) return target;
    TcType *type = target;
    int32_t extra = 0;
    for (unsigned depth = 0; depth <= 32u; ++depth) {
        uint32_t i = 0;
        while (i < count && fits_binding_bound(ctx, type, parts[i])) ++i;
        if (i == count) {
            if (cost) *cost += extra;
            return type;
        }
        if (type->kind != TC_TY_OPTIONAL) break;
        extra += tc_conversion_cost(ctx, TC_CONV_OPTIONAL, 2);
        type = tc_unwrap_alias(ctx, tc_resolve(ctx, type->as.inner));
    }
    return target;
}

static bool bind_var_to(TcContext *ctx, uint32_t var_id, TcType *target,
                        bool allow_promo, int32_t *cost, uint32_t depth) {
    target = tc_plain_optional(ctx, tc_unwrap_alias(ctx, tc_resolve(ctx, target)));
    if (target->kind == TC_TY_VAR && target->as.var.id == var_id) return true;
    /* A literal converts to the optional that was made of it. */
    if (allow_promo && target->kind == TC_TY_OPTIONAL) {
        TcType *inner = tc_resolve(ctx, target->as.inner);
        if (inner->kind == TC_TY_VAR && inner->as.var.id == var_id) return true;
    }
    if (tc_occurs(ctx, var_id, target, 0)) return false;

    TcLitKind lk = ctx->tvars[var_id].lit_kind;
    if (target->kind == TC_TY_VAR) {
        uint32_t tid = target->as.var.id;
        TcLitKind tlk = ctx->tvars[tid].lit_kind;
        if (lk != TC_LIT_NONE && tlk != TC_LIT_NONE && lk != tlk) {
            /* INT + FLOAT literal narrows to FLOAT */
            if ((lk == TC_LIT_INT && tlk == TC_LIT_FLOAT) ||
                (lk == TC_LIT_FLOAT && tlk == TC_LIT_INT)) {
                tc_trail_push(ctx, var_id);
                tc_trail_push(ctx, tid);
                ctx->tvars[tid].lit_kind = TC_LIT_FLOAT;
                ctx->tvars[var_id].bound = target;
                if (cost) *cost += tc_literal_cost(ctx, false, 1);
                return true;
            }
            return false;
        }
        if (ctx->tvars[var_id].tuple_arity && ctx->tvars[tid].tuple_arity &&
            ctx->tvars[var_id].tuple_arity != ctx->tvars[tid].tuple_arity)
            return false;
        tc_trail_push(ctx, var_id);
        if (ctx->tvars[var_id].tuple_arity && !ctx->tvars[tid].tuple_arity) {
            tc_trail_push(ctx, tid);
            ctx->tvars[tid].tuple_arity = ctx->tvars[var_id].tuple_arity;
        }
        if (lk == TC_LIT_STRING && tlk == TC_LIT_STRING) {
            /* ["a", "bc"]: the type has to take both. */
            tc_trail_push(ctx, tid);
            ctx->tvars[tid].one_scalar = ctx->tvars[tid].one_scalar && ctx->tvars[var_id].one_scalar;
            ctx->tvars[tid].one_cluster = ctx->tvars[tid].one_cluster && ctx->tvars[var_id].one_cluster;
        }
        if (lk != TC_LIT_NONE && tlk == TC_LIT_NONE) {
            tc_trail_push(ctx, tid);
            ctx->tvars[tid].lit_kind = lk;
            ctx->tvars[tid].from_literal = ctx->tvars[var_id].from_literal;
            ctx->tvars[tid].one_scalar = ctx->tvars[var_id].one_scalar;
            ctx->tvars[tid].one_cluster = ctx->tvars[var_id].one_cluster;
            if (ctx->tvars[var_id].has_int_lit) {
                ctx->tvars[tid].has_int_lit = true;
                ctx->tvars[tid].int_lit_neg = ctx->tvars[var_id].int_lit_neg;
                ctx->tvars[tid].int_lit_overflow = ctx->tvars[var_id].int_lit_overflow;
                ctx->tvars[tid].int_lit_abs = ctx->tvars[var_id].int_lit_abs;
            }
        }
        ctx->tvars[var_id].bound = target;
        if (ctx->tvars[var_id].open && !ctx->tvars[tid].open) {
            tc_trail_push(ctx, tid);
            ctx->tvars[tid].open = true;
        }
        return true;
    }

    if (ctx->tvars[var_id].tuple_arity && target->kind != TC_TY_ERROR &&
        (target->kind != TC_TY_TUPLE || target->as.tuple.count != ctx->tvars[var_id].tuple_arity))
        return false;

    int32_t lcost = 0;
    const bool collection = lk == TC_LIT_EMPTY_ARRAY || lk == TC_LIT_EMPTY_DICT;
    if (lk != TC_LIT_NONE && ctx->opts.image && tc_is_protocol_self(ctx, target)) {
        if (!states_literal(ctx, &ctx->tvars[var_id], target)) return false;
        tc_trail_push(ctx, var_id);
        ctx->tvars[var_id].bound = target;
        if (cost) *cost += tc_literal_cost(ctx, collection, 1);
        return true;
    }
    if (lk != TC_LIT_NONE && target->kind == TC_TY_NOMINAL &&
        target->as.nominal.type_def_idx < ctx->typedef_count) {
        TcTypeDef *td = &ctx->typedefs[target->as.nominal.type_def_idx];
        TcType *plain = lk == TC_LIT_INT ? tc_mk_int(ctx) : lk == TC_LIT_FLOAT ? tc_mk_double(ctx)
                      : lk == TC_LIT_STRING ? tc_mk_string(ctx) : NULL;
        if (allow_promo && plain && (td->kind == TC_NOM_PROTOCOL
                ? tc_check_type_conforms(ctx, plain, target->as.nominal.name, 0) : tc_is_any_hashable(ctx, target))) {
            /* The literal keeps its default type inside the existential. */
            tc_trail_push(ctx, var_id);
            ctx->tvars[var_id].bound = plain;
            if (cost) *cost += tc_conversion_cost(ctx, td->kind == TC_NOM_PROTOCOL ? TC_CONV_EXISTENTIAL : TC_CONV_HASHABLE, 4);
            return true;
        }
        const char *proto = lk == TC_LIT_INT ? "ExpressibleByIntegerLiteral"
                          : lk == TC_LIT_FLOAT ? "ExpressibleByFloatLiteral"
                          : lk == TC_LIT_STRING ? "ExpressibleByStringLiteral"
                          : lk == TC_LIT_NIL ? "ExpressibleByNilLiteral"
                          : lk == TC_LIT_EMPTY_ARRAY ? "ExpressibleByArrayLiteral"
                          : "ExpressibleByDictionaryLiteral";
        if (td->kind != TC_NOM_PROTOCOL &&
            (((lk == TC_LIT_INT || lk == TC_LIT_FLOAT) && tc_is_c_typedef(ctx, target)) ||
             tc_extended_conforms(ctx, target->as.nominal.type_def_idx, sv_from_cstr(proto)) ||
             (lk == TC_LIT_INT && tc_extended_conforms(ctx, target->as.nominal.type_def_idx,
                                                       sv_from_cstr("ExpressibleByFloatLiteral"))) ||
             (lk == TC_LIT_STRING && takes_text(ctx, &ctx->tvars[var_id], target->as.nominal.type_def_idx)))) {
            tc_trail_push(ctx, var_id);
            ctx->tvars[var_id].bound = target;
            if (cost) *cost += tc_literal_cost(ctx, collection, 2);
            return true;
        }
    }
    if (lk != TC_LIT_NONE && target->kind == TC_TY_GEN_PARAM &&
        literal_parameter(ctx, &(TcTypeVar){.lit_kind = lk, .one_scalar = ctx->tvars[var_id].one_scalar,
                                            .one_cluster = ctx->tvars[var_id].one_cluster}, target)) {
        tc_trail_push(ctx, var_id);
        ctx->tvars[var_id].bound = target;
        if (cost) *cost += tc_literal_cost(ctx, collection, 1);
        return true;
    }
    if (lk != TC_LIT_NONE && lit_compat(ctx, &ctx->tvars[var_id], target, &lcost)) {
        if (lk == TC_LIT_INT && ctx->tvars[var_id].has_int_lit &&
            target->kind == TC_TY_PRIM && tc_prim_is_int(target->as.prim)) {
            if (!tc_int_lit_fits_prim(ctx->tvars[var_id].int_lit_abs,
                                      ctx->tvars[var_id].int_lit_neg,
                                      ctx->tvars[var_id].int_lit_overflow,
                                      target->as.prim)) {
                return false;
            }
        }
        tc_trail_push(ctx, var_id);
        /* What is boxed keeps its own type: [1, 2].total() is an Int before it goes into an Any. */
        bool boxed = ctx->opts.image && allow_promo && target->kind == TC_TY_ANY;
        ctx->tvars[var_id].bound = boxed && lk == TC_LIT_INT ? tc_mk_int(ctx) : boxed && lk == TC_LIT_FLOAT ? tc_mk_double(ctx)
                                 : boxed && lk == TC_LIT_STRING ? tc_mk_string(ctx) : target;
        if (cost) *cost += lcost && target->kind != TC_TY_ANY ? tc_literal_cost(ctx, collection, lcost) : lcost;
        return true;
    }
    if (lk != TC_LIT_NONE && allow_promo && target->kind == TC_TY_OPTIONAL) {
        /* Literal promoted to Optional<T> (e.g. let x: Int? = 5) */
        if (bind_var_to(ctx, var_id, target->as.inner, allow_promo, cost, depth + 1u)) {
            if (cost) *cost += tc_conversion_cost(ctx, TC_CONV_OPTIONAL, 2);
            return true;
        }
        return false;
    }
    if (lk != TC_LIT_NONE) {
        return false;
    }

    if (allow_promo && !ctx->subtype_only && target->kind == TC_TY_OPTIONAL &&
        ctx->tvars[var_id].constraint && !tc_type_has_variable(ctx, target, 0))
        target = optional_binding(ctx, target, ctx->tvars[var_id].constraint, cost);

    tc_trail_push(ctx, var_id);
    ctx->tvars[var_id].bound = target;
    if (ctx->image_facts) {
        extern void tc_note_iuo_var(TcContext *ctx, uint32_t var_id, TcType *opt, bool from_iuo);
        tc_note_iuo_var(ctx, var_id, NULL, false);
    }
    return true;
}

static bool tc_is_subtype_or_unify(TcContext *ctx, TcType *from, TcType *to,
                                   bool allow_promo, int32_t *cost, uint32_t depth);

/* What a type meets as a whole its parts meet too: the U of [U] or of
 * (T) -> U? is unknown once the array or the function is. */
static void solve_by_unknown(TcContext *ctx, TcType *type, TcType *unknown, uint32_t depth) {
    if (!type || depth > 24u) return;
    type = tc_resolve(ctx, type);
    switch (type->kind) {
        case TC_TY_VAR:
            if (ctx->tvars[type->as.var.id].lit_kind != TC_LIT_NONE) return;
            tc_trail_push(ctx, type->as.var.id);
            ctx->tvars[type->as.var.id].bound = unknown;
            return;
        case TC_TY_OPTIONAL: case TC_TY_ARRAY: case TC_TY_SET: case TC_TY_METATYPE:
            solve_by_unknown(ctx, type->as.inner, unknown, depth + 1u);
            return;
        case TC_TY_DICT:
            solve_by_unknown(ctx, type->as.dict.key, unknown, depth + 1u);
            solve_by_unknown(ctx, type->as.dict.val, unknown, depth + 1u);
            return;
        case TC_TY_TUPLE:
            for (uint32_t i = 0; i < type->as.tuple.count; ++i)
                solve_by_unknown(ctx, type->as.tuple.elems[i].type, unknown, depth + 1u);
            return;
        case TC_TY_FUNC:
            solve_by_unknown(ctx, type->as.func.ret, unknown, depth + 1u);
            return;
        case TC_TY_NOMINAL:
            for (uint32_t i = 0; i < type->as.nominal.type_arg_count; ++i)
                solve_by_unknown(ctx, type->as.nominal.type_args[i], unknown, depth + 1u);
            return;
        default: return;
    }
}

/* A thrown error converts like a result. What a function that cannot throw
 * would throw stays open, so that other arguments may still decide it. */
static bool convert_thrown(TcContext *ctx, TcType *from, TcType *to, int32_t *cost, uint32_t depth) {
    /* A function without effects can stand in for one that has them. */
    if ((from->as.func.is_throws && !to->as.func.is_throws) ||
        (from->as.func.is_async && !to->as.func.is_async)) return false;
    if (cost && !from->as.func.is_async && to->as.func.is_async)
        *cost += tc_conversion_cost(ctx, TC_CONV_ASYNC, 1);
    if (cost && !from->as.func.is_throws && to->as.func.is_throws)
        *cost += tc_conversion_cost(ctx, TC_CONV_ANY, 1);
    TcType *source = from->as.func.thrown ? tc_unwrap_alias(ctx, tc_resolve(ctx, from->as.func.thrown)) : NULL;
    TcType *target = to->as.func.thrown ? tc_unwrap_alias(ctx, tc_resolve(ctx, to->as.func.thrown)) : NULL;
    if (!from->as.func.is_throws || !target || source == target) return true;
    if (!source) source = tc_error_existential(ctx);
    if (!source || target->kind == TC_TY_ERROR || source->kind == TC_TY_ERROR) return true;
    if (source->kind == TC_TY_PRIM && source->as.prim == TC_PRIM_NEVER) return true;
    return tc_is_subtype_or_unify(ctx, source, target, target->kind != TC_TY_VAR, cost, depth + 1u);
}

/* Whether no value of the type is a class instance. */
static bool never_object(const TcContext *ctx, const TcType *ty) {
    if (ty->kind == TC_TY_NOMINAL) {
        uint32_t tid = ty->as.nominal.type_def_idx;
        return tid < ctx->typedef_count && ctx->typedefs[tid].ast_decl &&
               (ctx->typedefs[tid].kind == TC_NOM_STRUCT || ctx->typedefs[tid].kind == TC_NOM_ENUM);
    }
    if (ty->kind == TC_TY_ANY) return !(ty->exist & TC_EXIST_ANY_OBJECT);
    return ty->kind == TC_TY_PRIM || ty->kind == TC_TY_TUPLE || ty->kind == TC_TY_ARRAY || ty->kind == TC_TY_DICT ||
           ty->kind == TC_TY_SET || ty->kind == TC_TY_FUNC;
}

/* A function of several values can stand where one of a tuple is wanted: pairs.map(max). */
static bool match_func_params(TcContext *ctx, TcType *from, TcType *to, bool apart, bool allow_promo,
                              int32_t *cost, uint32_t depth) {
    if (apart) {
        TcType *all = tc_unwrap_alias(ctx, tc_resolve(ctx, to->as.func.params[0].type));
        uint32_t n = from->as.func.param_count;
        if (to->as.func.params[0].is_inout || to->as.func.params[0].is_variadic) return false;
        /* A function value can determine the single generic input before
         * another argument has supplied the tuple. */
        if (all->kind == TC_TY_VAR && ctx->tvars[all->as.var.id].lit_kind == TC_LIT_NONE) {
            TcTupleElem *elems = n ? ARENA_ALLOC_N(&ctx->arena, TcTupleElem, n) : NULL;
            for (uint32_t i = 0; i < n; ++i) {
                const TcFuncParam *p = &from->as.func.params[i];
                if (p->is_inout || p->is_variadic) return false;
                elems[i].type = p->type;
            }
            if (cost) *cost += 1;
            return tc_unify(ctx, all, n ? tc_mk_tuple(ctx, elems, n) : tc_mk_void(ctx), cost);
        }
        if (n == 0) {
            if (!((all->kind == TC_TY_PRIM && all->as.prim == TC_PRIM_VOID) ||
                  (all->kind == TC_TY_TUPLE && all->as.tuple.count == 0)))
                return false;
            if (cost) *cost += 1;
            return true;
        }
        if (all->kind != TC_TY_TUPLE || all->as.tuple.count != n) return false;
        for (uint32_t i = 0; i < n; ++i)
            if (from->as.func.params[i].is_inout || from->as.func.params[i].is_variadic ||
                !tc_is_subtype_or_unify(ctx, all->as.tuple.elems[i].type, from->as.func.params[i].type,
                                        true, cost, depth + 1u))
                return false;
        return true;
    }
    if (from->as.func.param_count != to->as.func.param_count) return false;
    for (uint32_t i = 0; i < from->as.func.param_count; i++) {
        /* A function that takes any number of values is not one that takes a list, and inout must match. */
        if (from->as.func.params[i].is_variadic != to->as.func.params[i].is_variadic ||
            from->as.func.params[i].is_inout != to->as.func.params[i].is_inout) return false;
        /* Contravariant parameters */
        if (!tc_is_subtype_or_unify(ctx, to->as.func.params[i].type,
                                    from->as.func.params[i].type,
                                    allow_promo, cost, depth + 1u)) {
            return false;
        }
    }
    return true;
}

/* Swift turns a CGFloat into a Double rather than the other way round. */
static int32_t float_cost(const TcContext *ctx, const TcType *to) {
    return to->as.prim == TC_PRIM_DOUBLE ? tc_conversion_cost(ctx, TC_CONV_DOUBLE, 2)
                                         : tc_conversion_cost(ctx, TC_CONV_CGFLOAT, 10);
}

/* An `any ~Copyable` may hold what an Any cannot. */
static bool keeps_suppression(const TcContext *ctx, const TcType *from, const TcType *to) {
    const uint8_t all = TC_EXIST_SUPPRESSED | TC_EXIST_NOT_COPYABLE | TC_EXIST_NOT_ESCAPABLE;
    return !ctx->opts.image || !(from->exist & ~to->exist & all);
}

/* What Any, AnyObject and `any ~Copyable` take. The cost of a class as an object is that of a
 * conversion the language adds, so that a parameter for metatypes is better. */
static bool boxes(TcContext *ctx, TcType *from, TcType *to, int32_t *cost) {
    if (from->kind == TC_TY_ANY && !keeps_suppression(ctx, from, to)) return false;
    int32_t price = ctx->opts.image && (to->exist & TC_EXIST_SUPPRESSED)
                        ? tc_conversion_cost(ctx, TC_CONV_EXISTENTIAL, 3) : tc_conversion_cost(ctx, TC_CONV_ANY, 10);
    if (ctx->opts.image && (to->exist & TC_EXIST_ANY_OBJECT)) {
        TcType *object = from;
        if (from->kind == TC_TY_METATYPE) {
            object = tc_unwrap_alias(ctx, tc_resolve(ctx, from->as.inner));
            price = tc_conversion_cost(ctx, TC_CONV_HASHABLE, 20);
        }
        if (!tc_image_conforms_to(ctx, object, sv_from_cstr("AnyObject"))) return false;
    }
    if (cost) *cost += price;
    return true;
}

/* Only classes and protocols have other types below them. */
static bool has_no_subtypes(TcContext *ctx, TcType *type) {
    uint32_t def = type->as.nominal.type_def_idx;
    if (def >= ctx->typedef_count) return tc_is_builtin_type(ctx, type, NULL);
    return ctx->typedefs[def].kind == TC_NOM_STRUCT || ctx->typedefs[def].kind == TC_NOM_ENUM;
}

/* Whether an array of the one is one of the other as it is. A literal in it still takes any type. */
static bool same_elements(TcContext *ctx, TcType *from, TcType *to) {
    uint32_t mark = tc_trail_mark(ctx);
    bool dict = from->kind == TC_TY_DICT;
    bool same = tc_is_subtype_or_unify(ctx, dict ? from->as.dict.key : from->as.inner,
                                       dict ? to->as.dict.key : to->as.inner, false, NULL, 0) &&
                (!dict || tc_is_subtype_or_unify(ctx, from->as.dict.val, to->as.dict.val, false, NULL, 0));
    tc_trail_rollback(ctx, mark);
    return same;
}

const uint32_t *tc_order_by_label(TcContext *ctx, const TcTupleElem *have, const TcTupleElem *want, uint32_t n) {
    uint32_t moved = 0, next = 0;
    while (moved < n && (!want[moved].label.len || sv_eq(want[moved].label, have[moved].label))) ++moved;
    if (moved == n) return NULL;
    uint32_t *order = ARENA_ALLOC_N(&ctx->arena, uint32_t, n);
    bool *taken = ARENA_ALLOC_N(&ctx->arena, bool, n);
    for (uint32_t i = 0; i < n; ++i) {
        order[i] = TC_NO_INDEX;
        for (uint32_t j = 0; want[i].label.len && j < n && order[i] == TC_NO_INDEX; ++j)
            if (!taken[j] && sv_eq(want[i].label, have[j].label)) taken[order[i] = j] = true;
    }
    for (uint32_t i = 0; i < n; ++i) {
        if (order[i] != TC_NO_INDEX) continue;
        while (taken[next]) ++next;
        if (want[i].label.len && have[next].label.len) return NULL;
        order[i] = next++;
    }
    return order;
}

static bool tc_is_subtype_or_unify(TcContext *ctx, TcType *from, TcType *to,
                                   bool allow_promo, int32_t *cost, uint32_t depth) {
    if (!from || !to || depth > 32u) return true;
    ctx->constraint_count++;

    from = tc_unwrap_alias(ctx, tc_resolve(ctx, from));
    to = tc_unwrap_alias(ctx, tc_resolve(ctx, to));

    if (from == to) return true;
    /* `where Self: Q` can give associated types a common receiver even
     * without an explicit same-type requirement in the body. */
    if ((ctx->body_eq_count || ctx->fixed_self) && (from->kind != to->kind || from->kind == TC_TY_GEN_PARAM)) {
        from = tc_unwrap_alias(ctx, tc_apply_body_eqs(ctx, from));
        to = tc_unwrap_alias(ctx, tc_apply_body_eqs(ctx, to));
        /* It also settles what is a member of E. */
        if (ctx->opts.image && from->kind == TC_TY_GEN_PARAM) from = tc_unwrap_alias(ctx, tc_body_type(ctx, from));
        if (ctx->opts.image && to->kind == TC_TY_GEN_PARAM) to = tc_unwrap_alias(ctx, tc_body_type(ctx, to));
        if (from == to) return true;
    }
    if (ctx->opts.image && ctx->body_eq_count &&
        (from->kind == TC_TY_GEN_PARAM || to->kind == TC_TY_GEN_PARAM) &&
        from->kind != TC_TY_VAR && to->kind != TC_TY_VAR &&
        from->kind != TC_TY_ERROR && to->kind != TC_TY_ERROR) {
        extern bool tc_image_same_in_body(TcContext *ctx, TcType *a, TcType *b);
        if (tc_image_same_in_body(ctx, from, to)) return true;
    }
    if (from->kind == TC_TY_ERROR || to->kind == TC_TY_ERROR) {
        /* A variable solved by an unknown type is itself unknown. */
        TcType *var = from->kind == TC_TY_VAR ? from : to;
        TcLitKind lit = var->kind == TC_TY_VAR ? ctx->tvars[var->as.var.id].lit_kind : TC_LIT_INT;
        if (lit == TC_LIT_NONE || lit == TC_LIT_NIL || lit == TC_LIT_EMPTY_ARRAY || lit == TC_LIT_EMPTY_DICT) {
            tc_trail_push(ctx, var->as.var.id);
            ctx->tvars[var->as.var.id].bound = var == from ? to : from;
        } else {
            solve_by_unknown(ctx, var, from->kind == TC_TY_ERROR ? from : to, depth);
        }
        return true;
    }

    /* Type variables */
    if (from->kind == TC_TY_VAR && to->kind == TC_TY_VAR) {
        TcLitKind have = ctx->tvars[from->as.var.id].lit_kind;
        if (allow_promo && ctx->tvars[to->as.var.id].lit_kind == TC_LIT_NIL && have != TC_LIT_NIL && have != TC_LIT_NONE)
            return bind_var_to(ctx, to->as.var.id, tc_mk_opt(ctx, from), false, cost, depth + 1u);
        return bind_var_to(ctx, from->as.var.id, to, allow_promo, cost, depth + 1u);
    }
    if (from->kind == TC_TY_VAR) {
        const AstExpr *pending = ctx->tvars[from->as.var.id].awaited;
        if (allow_promo && pending && pending->kind == EXPR_CLOSURE && to->kind == TC_TY_OPTIONAL) {
            TcType *inner = tc_unwrap_alias(ctx, tc_resolve(ctx, to->as.inner));
            if (inner->kind == TC_TY_FUNC) {
                if (cost) *cost += tc_conversion_cost(ctx, TC_CONV_OPTIONAL, 2);
                return bind_var_to(ctx, from->as.var.id, inner, true, cost, depth + 1u);
            }
        }
        return bind_var_to(ctx, from->as.var.id, to, allow_promo, cost, depth + 1u);
    }
    if (to->kind == TC_TY_VAR) {
        TcLitKind tlk = ctx->tvars[to->as.var.id].lit_kind;
        if (tlk != TC_LIT_NONE && allow_promo && from->kind == TC_TY_OPTIONAL && tlk != TC_LIT_NIL) {
            return false;
        }
        /* After a nil, a value tells what the optional is of. */
        if (tlk == TC_LIT_NIL && allow_promo && from->kind != TC_TY_OPTIONAL && from->kind != TC_TY_ANY)
            return bind_var_to(ctx, to->as.var.id, tc_mk_opt(ctx, from), false, cost, depth + 1u);
        bool ok = bind_var_to(ctx, to->as.var.id, from, false, cost, depth + 1u);
        if (ok && ctx->opts.image && allow_promo && depth == 0 &&
            from->kind == TC_TY_OPTIONAL && from->implicit_unwrap) {
            extern void tc_note_iuo_var(TcContext *ctx, uint32_t var_id, TcType *opt, bool from_iuo);
            tc_note_iuo_var(ctx, to->as.var.id, ctx->tvars[to->as.var.id].bound, true);
        }
        return ok;
    }

    if (from->kind == TC_TY_PRIM && to->kind == TC_TY_NOMINAL
            ? tc_prim_is_numeric(from->as.prim) && tc_is_c_typedef(ctx, to)
            : from->kind == TC_TY_NOMINAL && to->kind == TC_TY_PRIM && tc_prim_is_numeric(to->as.prim) &&
              tc_is_c_typedef(ctx, from)) return true;

    /* Never can stand in for any result, but an overload returning the
     * requested type directly should win over that conversion. */
    if (allow_promo && from->kind == TC_TY_PRIM && from->as.prim == TC_PRIM_NEVER) {
        if (cost && (to->kind != TC_TY_PRIM || to->as.prim != TC_PRIM_NEVER)) ++*cost;
        return true;
    }

    /* (some P).A is one type, which no other converts to. */
    if (to->opaque && to->opaque->base) return tc_same_hidden(ctx, from->opaque, to->opaque);

    /* What two calls of one function hand out is one type if their arguments are: both(1) == both(2). */
    if (ctx->opts.image && from->opaque && to->opaque && from->opaque != to->opaque && from->opaque->place == to->opaque->place) {
        for (uint32_t i = 0; i < from->opaque->arg_count; ++i)
            if (!tc_is_subtype_or_unify(ctx, from->opaque->args[i], to->opaque->args[i], false, NULL, depth + 1u)) return false;
        return true;
    }

    if (allow_promo && to->kind == TC_TY_ANY &&
        !(ctx->opts.image && (to->exist & TC_EXIST_ANY_OBJECT) && from->kind == TC_TY_OPTIONAL && from->implicit_unwrap))
        return boxes(ctx, from, to, cost);

    if (allow_promo && from->kind == TC_TY_OPTIONAL && from->implicit_unwrap &&
        to->kind != TC_TY_OPTIONAL) {
        if (cost) *cost += tc_conversion_cost(ctx, TC_CONV_FORCE, 1);
        return tc_is_subtype_or_unify(ctx, from->as.inner, to, true, cost, depth + 1u);
    }

    /* Optional promotion: T -> T? (covariant only) */
    if (allow_promo && to->kind == TC_TY_OPTIONAL && from->kind != TC_TY_OPTIONAL) {
        if (ctx->subtype_only) return false;
        uint32_t mk = tc_trail_mark(ctx);
        int32_t sc = 0;
        if (tc_is_subtype_or_unify(ctx, from, to->as.inner, true, &sc, depth + 1u)) {
            if (cost) *cost += tc_conversion_cost(ctx, TC_CONV_OPTIONAL, 2) + sc;
            return true;
        }
        tc_trail_rollback(ctx, mk);
        return false;
    }

    /* A value converts to P & Q if it converts to each part. */
    if (allow_promo && to->kind == TC_TY_NOMINAL && to->as.nominal.type_def_idx < ctx->typedef_count &&
        ctx->typedefs[to->as.nominal.type_def_idx].part_count &&
        !(from->kind == TC_TY_NOMINAL && from->as.nominal.type_def_idx == to->as.nominal.type_def_idx)) {
        TcType *const *parts = ctx->typedefs[to->as.nominal.type_def_idx].parts;
        for (uint32_t i = 0, n = ctx->typedefs[to->as.nominal.type_def_idx].part_count; i < n; ++i)
            if (!tc_is_subtype_or_unify(ctx, from, parts[i], true, i ? NULL : cost, depth + 1u)) return false;
        return true;
    }

    /* any P<Int> also fixes the associated types of what it accepts. */
    if (allow_promo && to->kind == TC_TY_NOMINAL && to->as.nominal.type_arg_count &&
        to->as.nominal.type_def_idx < ctx->typedef_count && from->kind != TC_TY_ANY &&
        ctx->typedefs[to->as.nominal.type_def_idx].kind == TC_NOM_PROTOCOL &&
        (!(from->kind == TC_TY_NOMINAL && from->as.nominal.type_def_idx == to->as.nominal.type_def_idx) ||
         (from->opaque && from->opaque->base && from->as.nominal.type_arg_count != to->as.nominal.type_arg_count))) {
        StrView names[TC_MAX_PRIMARY];
        uint32_t idx = to->as.nominal.type_def_idx;
        uint32_t n = tc_protocol_primary(ctx, idx, to->as.nominal.type_arg_count, names);
        TcType *plain = tc_mk_nominal(ctx, to->as.nominal.module, to->as.nominal.name, NULL, 0, idx);
        if (!tc_is_subtype_or_unify(ctx, from, plain, true, cost, depth + 1u)) return false;
        for (uint32_t i = 0; i < n; ++i) {
            TcType *have = tc_project_type(ctx, from, names[i]);
            if (have && !tc_is_subtype_or_unify(ctx, have, to->as.nominal.type_args[i], false, cost, depth + 1u))
                return false;
        }
        return true;
    }

    /* Every Hashable value converts to AnyHashable. */
    if (allow_promo && to->kind == TC_TY_NOMINAL && tc_is_any_hashable(ctx, to) &&
        !(from->kind == TC_TY_NOMINAL && tc_is_any_hashable(ctx, from))) {
        if (from->kind == TC_TY_GEN_PARAM ? !tc_gen_param_satisfies_proto(ctx, from, "Hashable")
                                          : !tc_check_type_conforms(ctx, from, sv_from_cstr("Hashable"), 0)) return false;
        if (cost) *cost += tc_conversion_cost(ctx, TC_CONV_HASHABLE, 3);
        return true;
    }

    if (allow_promo && to->kind == TC_TY_NOMINAL && !ctx->opts.image && ctx->opts.language_mode && ctx->opts.language_mode < 6u &&
        sv_eq_cstr(to->as.nominal.name, "Sendable")) { /* see tc_check_type_conforms */
        if (cost) *cost += 3;
        return true;
    }
    /* Self of a protocol is one type, not every type that conforms. */
    if (ctx->opts.image && tc_is_protocol_self(ctx, to) && !tc_is_protocol_self(ctx, from)) return false;

    if (allow_promo && ctx->opts.image && (to->exist & TC_EXIST_SENDABLE) && from->kind != TC_TY_ERROR &&
        !tc_image_conforms_to(ctx, from, sv_from_cstr("Sendable"))) {
        if (!tc_excuses_sendable(ctx)) return false;
        ++ctx->missing_sendable;
    }
    /* `any Sendable` takes everything as Any does. */
    if (allow_promo && to->kind == TC_TY_NOMINAL && from->kind != TC_TY_ERROR && tc_excuses(ctx, to->as.nominal.type_def_idx)) {
        if (!tc_image_conforms_to(ctx, from, to->as.nominal.name)) ++ctx->missing_sendable;
        if (cost) *cost += tc_conversion_cost(ctx, TC_CONV_ANY, 10);
        return true;
    }

    /* An imported protocol can be hidden by a different protocol of the
     * same name. Keep the declaration that the destination resolved to. */
    if (allow_promo && ctx->opts.image && to->kind == TC_TY_NOMINAL) {
        uint32_t def = to->as.nominal.type_def_idx;
        if (def < ctx->typedef_count && ctx->typedefs[def].kind == TC_NOM_PROTOCOL &&
            ctx->typedefs[def].image_id && (from->kind != TC_TY_NOMINAL || from->as.nominal.type_def_idx != def) &&
            tc_image_named_def(ctx, to->as.nominal.name) != def) {
            if (!tc_image_conforms_to_def(ctx, from, def)) return false;
            if (cost) *cost += tc_conversion_cost(ctx, TC_CONV_EXISTENTIAL, 3);
            return true;
        }
    }

    /* A value of any conforming type converts to an existential. */
    if (allow_promo && to->kind == TC_TY_NOMINAL && from->kind != TC_TY_NOMINAL &&
        from->kind != TC_TY_GEN_PARAM && to->as.nominal.type_def_idx < ctx->typedef_count &&
        ctx->typedefs[to->as.nominal.type_def_idx].kind == TC_NOM_PROTOCOL &&
        tc_check_type_conforms(ctx, from, to->as.nominal.name, 0)) {
        if (cost) *cost += tc_conversion_cost(ctx, TC_CONV_EXISTENTIAL, 3);
        return true;
    }

    /* A constrained parameter converts to what its bounds name. */
    if (allow_promo && from->kind == TC_TY_GEN_PARAM && to->kind == TC_TY_NOMINAL) {
        uint32_t bound = tc_get_type_def_for_type(ctx, from), target = to->as.nominal.type_def_idx;
        if (bound == TC_NO_INDEX || target >= ctx->typedef_count) return false;
        if (cost) *cost += tc_conversion_cost(ctx, TC_CONV_EXISTENTIAL, 3);
        if (ctx->typedefs[target].kind == TC_NOM_CLASS) {
            TcType *super = tc_as_superclass(ctx, from, target);
            if (super) return tc_is_subtype_or_unify(ctx, super, to, false, cost, depth + 1u);
        } else if (ctx->typedefs[target].kind != TC_NOM_PROTOCOL) {
            return false;
        }
        return tc_nominal_is_subtype_of(ctx, bound, to->as.nominal.name, 0) ||
               (sv_eq_cstr(to->as.nominal.name, "Sendable") && tc_gen_param_satisfies_proto(ctx, from, "Sendable"));
    }

    /* Structural equality / subtyping */
    if (from->kind != to->kind) {
        /* Bridge CGFloat <-> Double? NO in SwiftUI/CoreGraphics CGFloat converts to Double implicitly in Swift 5.5+ */
        if (allow_promo && from->kind == TC_TY_PRIM && to->kind == TC_TY_PRIM) {
            if ((from->as.prim == TC_PRIM_DOUBLE && to->as.prim == TC_PRIM_CGFLOAT) ||
                (from->as.prim == TC_PRIM_CGFLOAT && to->as.prim == TC_PRIM_DOUBLE)) {
                if (cost) *cost += float_cost(ctx, to);
                return true;
            }
        }
        /* Prim -> Nominal protocol conformance (e.g. Int -> Equatable/Hashable/Comparable/Codable/CustomStringConvertible) */
        if (allow_promo && from->kind == TC_TY_PRIM && to->kind == TC_TY_NOMINAL) {
            if (to->as.nominal.type_def_idx != TC_NO_INDEX &&
                ctx->typedefs[to->as.nominal.type_def_idx].kind == TC_NOM_PROTOCOL) {
                StrView pn = to->as.nominal.name;
                if (sv_eq_cstr(pn, "Equatable") || sv_eq_cstr(pn, "Hashable") ||
                    sv_eq_cstr(pn, "CustomStringConvertible") || sv_eq_cstr(pn, "Sendable") ||
                    sv_eq_cstr(pn, "Codable") || sv_eq_cstr(pn, "Encodable") ||
                    sv_eq_cstr(pn, "Decodable") || sv_eq_cstr(pn, "Copyable")) {
                    if (cost) *cost += tc_conversion_cost(ctx, TC_CONV_EXISTENTIAL, 3);
                    return true;
                }
                if (sv_eq_cstr(pn, "Comparable") && tc_prim_is_comparable(from->as.prim)) {
                    if (cost) *cost += tc_conversion_cost(ctx, TC_CONV_EXISTENTIAL, 3);
                    return true;
                }
                if ((sv_eq_cstr(pn, "Numeric") || sv_eq_cstr(pn, "AdditiveArithmetic")) &&
                    tc_prim_is_numeric(from->as.prim)) {
                    if (cost) *cost += tc_conversion_cost(ctx, TC_CONV_EXISTENTIAL, 3);
                    return true;
                }
                if (sv_eq_cstr(pn, "BinaryInteger") && tc_prim_is_int(from->as.prim)) {
                    if (cost) *cost += tc_conversion_cost(ctx, TC_CONV_EXISTENTIAL, 3);
                    return true;
                }
                if (sv_eq_cstr(pn, "FloatingPoint") && tc_prim_is_float(from->as.prim)) {
                    if (cost) *cost += tc_conversion_cost(ctx, TC_CONV_EXISTENTIAL, 3);
                    return true;
                }
            }
            /* Check if Nominal is an imported SDK protocol (e.g. View, ShapeStyle) */
            if ((ctx->opts.sdk || ctx->opts.sdk_v2) && to->as.nominal.type_def_idx != TC_NO_INDEX) {
                TcTypeDef *td = &ctx->typedefs[to->as.nominal.type_def_idx];
                if (td->kind == TC_NOM_PROTOCOL && sv_eq_cstr(to->as.nominal.name, "AnyObject")) {
                    return false;
                }
            }
        }
        return false;
    }

    switch (from->kind) {
        case TC_TY_ANY:
            return keeps_suppression(ctx, from, to);
        case TC_TY_PRIM:
            if (from->as.prim == to->as.prim) return true;
            if (allow_promo &&
                ((from->as.prim == TC_PRIM_DOUBLE && to->as.prim == TC_PRIM_CGFLOAT) ||
                 (from->as.prim == TC_PRIM_CGFLOAT && to->as.prim == TC_PRIM_DOUBLE))) {
                if (cost) *cost += float_cost(ctx, to);
                return true;
            }
            return false;
        case TC_TY_GEN_PARAM:
            return from->as.gen_param.id == to->as.gen_param.id;
        case TC_TY_ARRAY:
        case TC_TY_SET:
        case TC_TY_DICT:
            if (ctx->opts.image && allow_promo && cost && !same_elements(ctx, from, to)) {
                *cost += tc_conversion_cost(ctx, TC_CONV_ELEMENTS, 0);
                cost = NULL;
            }
            if (from->kind == TC_TY_DICT)
                return tc_is_subtype_or_unify(ctx, from->as.dict.key, to->as.dict.key,
                                              allow_promo, cost, depth + 1u) &&
                       tc_is_subtype_or_unify(ctx, from->as.dict.val, to->as.dict.val,
                                              allow_promo, cost, depth + 1u);
            return tc_is_subtype_or_unify(ctx, from->as.inner, to->as.inner,
                                          allow_promo, cost, depth + 1u);
        case TC_TY_OPTIONAL:
            return tc_is_subtype_or_unify(ctx, from->as.inner, to->as.inner,
                                          allow_promo, cost, depth + 1u);
        case TC_TY_METATYPE: {
            const TcType *object = tc_unwrap_alias(ctx, tc_resolve(ctx, to->as.inner));
            TcType *source = tc_unwrap_alias(ctx, tc_resolve(ctx, from->as.inner));
            if (object->kind == TC_TY_ANY && (object->exist & TC_EXIST_ANY_OBJECT) &&
                ((from->exist & TC_EXIST_ITSELF) || never_object(ctx, source)))
                return false;
            /* A Never becomes a value of any type, but Never.Type no other metatype. */
            if (ctx->opts.image && source->kind == TC_TY_PRIM && source->as.prim == TC_PRIM_NEVER && !tc_is_existential(ctx, to->as.inner))
                return tc_unify(ctx, source, to->as.inner, cost);
            /* `type(of: 3)` is Int.Type before it is any other metatype. */
            if (allow_promo && tc_is_existential(ctx, to->as.inner)) {
                TcType *plain = tc_literal_default(ctx, from->as.inner);
                if (plain != tc_resolve(ctx, from->as.inner) && !tc_unify(ctx, from->as.inner, plain, NULL)) return false;
            }
            /* S.Type is any P.Type and Any.Type at no cost: only the declarations decide. */
            if (ctx->opts.image && allow_promo && tc_is_existential(ctx, to->as.inner)) cost = NULL;
            /* Metatypes do not inherit value-level promotions (optional wrapping, IUO unwrapping,
             * numeric bridging, or container covariance); only class inheritance and existential
             * erasure widen a metatype. */
            bool inner_promo = false;
            if (allow_promo) {
                if (object->kind == TC_TY_ANY) {
                    inner_promo = true;
                } else if (object->kind == TC_TY_NOMINAL && object->as.nominal.type_def_idx < ctx->typedef_count) {
                    const TcTypeDef *td = &ctx->typedefs[object->as.nominal.type_def_idx];
                    bool is_class = td->kind == TC_NOM_CLASS;
                    bool is_iuo = source->kind == TC_TY_OPTIONAL && source->implicit_unwrap;
                    inner_promo = td->kind == TC_NOM_PROTOCOL || td->part_count > 0 || (is_class && !is_iuo);
                }
            }
            return tc_is_subtype_or_unify(ctx, from->as.inner, to->as.inner,
                                          inner_promo, cost, depth + 1u);
        }
        case TC_TY_TUPLE: {
            if (from->as.tuple.count != to->as.tuple.count || from->exist != to->exist) return false;
            const uint32_t *order = allow_promo ? tc_order_by_label(ctx, from->as.tuple.elems, to->as.tuple.elems,
                                                                    to->as.tuple.count) : NULL;
            if (cost && allow_promo) {
                for (uint32_t i = 0; i < from->as.tuple.count; i++) {
                    StrView hl = from->as.tuple.elems[order ? order[i] : i].label;
                    StrView wl = to->as.tuple.elems[i].label;
                    if (!sv_eq(hl, wl)) { *cost += 1; break; }
                }
            }
            for (uint32_t i = 0; i < from->as.tuple.count; i++) {
                if (!tc_is_subtype_or_unify(ctx, from->as.tuple.elems[order ? order[i] : i].type,
                                            to->as.tuple.elems[i].type,
                                            allow_promo, cost, depth + 1u)) {
                    return false;
                }
            }
            return true;
        }
        case TC_TY_FUNC: {
            bool apart = allow_promo && from->as.func.param_count != 1u && to->as.func.param_count == 1u;
            bool promo = apart ? true : allow_promo;
            uint32_t mark = tc_trail_mark(ctx);
            int32_t saved_cost = cost ? *cost : 0;
            uint32_t saved_sendable = ctx->missing_sendable;
            if (!match_func_params(ctx, from, to, apart, promo, cost, depth)) return false;
            if (!convert_thrown(ctx, from, to, cost, depth)) return false;
            /* A closure literal may discard an expression in a Void
             * context. An existing function value keeps its result type. */
            if (tc_is_subtype_or_unify(ctx, from->as.func.ret, to->as.func.ret, promo, cost, depth + 1u))
                return true;
            /* If contravariant parameters bound a type variable that then fails an
             * invariant return check (e.g. generic init passed to map/flatMap), retry
             * with the return type matched first. */
            TcType *ret_want = tc_unwrap_alias(ctx, tc_resolve(ctx, to->as.func.ret));
            if (tc_trail_mark(ctx) == mark || ret_want->kind == TC_TY_VAR || ret_want->kind == TC_TY_ERROR ||
                ret_want->kind == TC_TY_ANY || (ret_want->kind == TC_TY_TUPLE && ret_want->as.tuple.count == 0))
                return false;
            tc_trail_rollback(ctx, mark);
            if (cost) *cost = saved_cost;
            ctx->missing_sendable = saved_sendable;
            if (tc_is_subtype_or_unify(ctx, from->as.func.ret, to->as.func.ret, promo, cost, depth + 1u) &&
                match_func_params(ctx, from, to, apart, promo, cost, depth) &&
                convert_thrown(ctx, from, to, cost, depth))
                return true;
            tc_trail_rollback(ctx, mark);
            if (cost) *cost = saved_cost;
            ctx->missing_sendable = saved_sendable;
            return false;
        }
        case TC_TY_NOMINAL:
            if (to->as.nominal.sendable_keypath && !from->as.nominal.sendable_keypath) {
                if (!tc_excuses_sendable(ctx)) return false;
                ++ctx->missing_sendable;
            }
            if (!allow_promo && from->as.nominal.sendable_keypath != to->as.nominal.sendable_keypath)
                return false;
            if (sv_eq(from->as.nominal.name, to->as.nominal.name)) {
                if (tc_keypath_rank(ctx, from) != tc_keypath_rank(ctx, to)) return false;
                uint32_t left = from->as.nominal.type_def_idx, right = to->as.nominal.type_def_idx;
                if (left != right && left < ctx->typedef_count && right < ctx->typedef_count &&
                    (ctx->typedefs[left].is_from_rmod || ctx->typedefs[right].is_from_rmod ||
                     (ctx->typedefs[left].module.len && ctx->typedefs[right].module.len &&
                      !sv_eq(ctx->typedefs[left].module, ctx->typedefs[right].module)) ||
                     (ctx->typedefs[left].ast_decl && ctx->typedefs[right].ast_decl))) {
                    if (!allow_promo || (ctx->opts.image && has_no_subtypes(ctx, to))) return false;
                    TcNomKind kind = ctx->typedefs[right].kind;
                    if (kind != TC_NOM_PROTOCOL && kind != TC_NOM_CLASS) return false;
                    if (ctx->opts.image) {
                        extern bool tc_image_is_kind_of_def(TcContext *ctx, uint32_t tid, uint32_t def);
                        bool ok = ctx->typedefs[left].kind == TC_NOM_PROTOCOL && kind == TC_NOM_PROTOCOL
                            ? tc_image_is_kind_of_def(ctx, left, right)
                            : tc_image_conforms_to_def(ctx, from, right);
                        if (!ok) return false;
                        if (cost) *cost += tc_conversion_cost(ctx, TC_CONV_EXISTENTIAL, 3);
                        return true;
                    }
                    return false;
                }
                /* any P<Int> is also an any P. */
                if (allow_promo && !to->as.nominal.type_arg_count && right < ctx->typedef_count &&
                    ctx->typedefs[right].kind == TC_NOM_PROTOCOL) {
                    if (cost && from->as.nominal.type_arg_count) *cost += 1;
                    return true;
                }
                if (from->as.nominal.type_arg_count != to->as.nominal.type_arg_count) {
                    /* A module file can leave out the parameters of a type. */
                    return left == right && left < ctx->typedef_count && ctx->typedefs[left].is_from_rmod;
                }
                /* Result<T, MyError> is no Result<T, any Error>. Only arrays, sets, dictionaries and optionals
                 * convert what is in them, and each of those is a kind of its own here. */
                for (uint32_t i = 0; i < from->as.nominal.type_arg_count; i++) {
                    if (!tc_is_subtype_or_unify(ctx, from->as.nominal.type_args[i],
                                                to->as.nominal.type_args[i],
                                                false, cost, depth + 1u)) {
                        return false;
                    }
                }
                return true;
            }
            /* KeyPath covariance / upcast hierarchy (verify Root and Value type args!) */
            {
                int fr = tc_keypath_rank(ctx, from);
                int tr = tc_keypath_rank(ctx, to);
                if (fr >= 0 && tr >= 0) {
                    if (!allow_promo || fr < tr) return false;
                    if (tr == 0) { /* AnyKeyPath */
                        if (cost) *cost += 3;
                        return true;
                    }
                    if (tr == 1) { /* PartialKeyPath<Root> */
                        if (from->as.nominal.type_arg_count >= 1 && to->as.nominal.type_arg_count == 1) {
                            if (tc_is_subtype_or_unify(ctx, from->as.nominal.type_args[0],
                                                       to->as.nominal.type_args[0],
                                                       false, cost, depth + 1u)) {
                                if (cost) *cost += 2;
                                return true;
                            }
                        }
                        return false;
                    }
                    /* KeyPath<R, V> / WritableKeyPath<R, V> */
                    if (from->as.nominal.type_arg_count == 2 && to->as.nominal.type_arg_count == 2) {
                        if (tc_is_subtype_or_unify(ctx, from->as.nominal.type_args[0],
                                                   to->as.nominal.type_args[0],
                                                   false, cost, depth + 1u) &&
                            tc_is_subtype_or_unify(ctx, from->as.nominal.type_args[1],
                                                   to->as.nominal.type_args[1],
                                                   false, cost, depth + 1u)) {
                            if (cost) *cost += 2;
                            return true;
                        }
                    }
                    return false;
                }
            }
            /* Subclass or protocol conformance */
            if (allow_promo && !(ctx->opts.image && has_no_subtypes(ctx, to))) {
                TcType *above = ctx->opts.image ? tc_image_self_class(ctx, from) : NULL;
                if (above && tc_is_subtype_or_unify(ctx, above, to, true, cost, depth + 1u)) return true;
                uint32_t ftid = from->as.nominal.type_def_idx;
                if (ftid == TC_NO_INDEX) {
                    ftid = tc_find_typedef_idx_in_mod(ctx, from->as.nominal.module, from->as.nominal.name);
                }
                if (ftid != TC_NO_INDEX) {
                    uint32_t ttid = to->as.nominal.type_def_idx;
                    TcType *super = ttid < ctx->typedef_count && ctx->typedefs[ttid].kind == TC_NOM_CLASS &&
                                    ctx->typedefs[ttid].gen_param_count ? tc_as_superclass(ctx, from, ttid) : NULL;
                    if (super && super->as.nominal.type_arg_count) {
                        if (cost) *cost += tc_conversion_cost(ctx, TC_CONV_EXISTENTIAL, 3);
                        return tc_is_subtype_or_unify(ctx, super, to, false, cost, depth + 1u);
                    }
                    if (tc_nominal_is_subtype_of(ctx, ftid, to->as.nominal.name, 0) ||
                        (ttid < ctx->typedef_count && ctx->typedefs[ttid].kind == TC_NOM_PROTOCOL &&
                         (tc_extended_conforms(ctx, ftid, to->as.nominal.name) ||
                          (ctx->typedefs[ftid].is_builtin && tc_check_type_conforms(ctx, from, to->as.nominal.name, 0)))) ||
                        tc_conditional_conformance(ctx, ftid, from, to->as.nominal.name) ||
                        (ttid < ctx->typedef_count && ctx->typedefs[ttid].kind == TC_NOM_PROTOCOL &&
                         !ctx->typedefs[ttid].ast_decl && has_unread_parent(ctx, ftid, 0))) {
                        if (cost) *cost += tc_conversion_cost(ctx, TC_CONV_EXISTENTIAL, 3);
                        return true;
                    }
                }
                if (ctx->opts.sdk_v2 &&
                    (ftid == TC_NO_INDEX || ctx->typedefs[ftid].is_from_sdk)) {
                    char fbuf[128], tbuf[128];
                    if (from->as.nominal.name.len > 0 && from->as.nominal.name.len < sizeof(fbuf) &&
                        to->as.nominal.name.len > 0 && to->as.nominal.name.len < sizeof(tbuf)) {
                        memcpy(fbuf, from->as.nominal.name.ptr, from->as.nominal.name.len);
                        fbuf[from->as.nominal.name.len] = '\0';
                        memcpy(tbuf, to->as.nominal.name.ptr, to->as.nominal.name.len);
                        tbuf[to->as.nominal.name.len] = '\0';
                        if (sdk_v2_is_objc_subclass(ctx->opts.sdk_v2, fbuf, tbuf)) {
                            if (cost) *cost += tc_conversion_cost(ctx, TC_CONV_EXISTENTIAL, 3);
                            return true;
                        }
                    }
                }
            }
            if (allow_promo && tc_is_toll_free(ctx, from, to)) {
                if (cost) *cost += tc_conversion_cost(ctx, TC_CONV_HASHABLE, 0);
                return true;
            }
            return false;
        default:
            return false;
    }
}

bool tc_unify(TcContext *ctx, TcType *a, TcType *b, int32_t *cost) {
    return tc_is_subtype_or_unify(ctx, a, b, false, cost, 0);
}

bool tc_assignable(TcContext *ctx, TcType *from, TcType *to, int32_t *cost) {
    const bool previous = ctx->legacy_setter;
    ctx->legacy_setter = ctx->setter_type && to == ctx->setter_type;
    const bool result = tc_is_subtype_or_unify(ctx, from, to, true, cost, 0);
    ctx->legacy_setter = previous;
    return result;
}
