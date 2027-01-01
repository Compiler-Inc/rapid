#define _POSIX_C_SOURCE 200809L

#include "typecheck_internal.h"

/* The library declarations behind what the checker knows by rule: the
 * operators and subscripts of the standard types, and their members that
 * are described without the table. */

struct TcLibraryMemo {
    uint32_t tid, count;
    SdkV2MemberKind kind;
    StrView name;
    const SdkV2Member **members;
    struct TcLibraryMemo *next;
};

/* Members of a name from the table entries of a type and of everything it
 * conforms to, nearest first. */
static const struct TcLibraryMemo *library_members(TcContext *ctx, uint32_t tid, StrView name,
                                                   SdkV2MemberKind kind) {
    uint32_t bucket = tid * 31u + kind;
    for (uint32_t i = 0; i < name.len; ++i) bucket = bucket * 33u + (unsigned char)name.ptr[i];
    struct TcLibraryMemo **slot = &ctx->library_memo[bucket % 256u];
    for (struct TcLibraryMemo *m = *slot; m; m = m->next)
        if (m->tid == tid && m->kind == kind && sv_eq(m->name, name)) return m;
    const SdkSwiftV2 *v2 = ctx->opts.sdk_v2;
    uint32_t list[128], n = tc_table_closure(ctx, tid, list, 128u);
    const SdkV2Member *found[TC_MAX_OVERLOAD_CANDS];
    uint32_t count = 0;
    const char *text = tc_sv_to_cstr(&ctx->arena, name);
    for (uint32_t i = 0; i < n; ++i) {
        size_t size = 0;
        const SdkV2Member *ms = sdk_v2_find_member_in_type(v2, list[i], text, &size);
        for (size_t k = 0; k < size && count < TC_MAX_OVERLOAD_CANDS; ++k)
            if (ms[k].kind == kind) found[count++] = &ms[k];
    }
    struct TcLibraryMemo *memo = ARENA_ALLOC(&ctx->arena, struct TcLibraryMemo);
    memo->tid = tid;
    memo->kind = kind;
    memo->name = sv_from_cstr(text);
    memo->count = count;
    memo->members = ARENA_ALLOC_N(&ctx->arena, const SdkV2Member *, count + 1u);
    memcpy(memo->members, found, sizeof(*found) * count);
    memo->next = *slot;
    *slot = memo;
    return memo;
}

static uint32_t parameter_count(const SdkSwiftV2 *v2, const SdkV2Member *m) {
    const char *p = sdk_v2_str(v2, m->param_types_off);
    if (!*p || !strcmp(p, "()")) return 0;
    uint32_t n = 1;
    for (; *p; ++p) n += *p == ';' && p[1];
    return n;
}

static void drop_labels(TcContext *ctx, TcSpecCand *c) {
    TcFuncParamInfo *ps = tc_alloc_params(ctx, c->param_count);
    memcpy(ps, c->params, sizeof(*ps) * c->param_count);
    for (uint32_t i = 0; i < c->param_count; ++i) ps[i].label = sv_from_cstr("_");
    c->params = ps;
}

static TcSpecCand library_candidate(TcContext *ctx, const SdkV2Member *m, TcType *owner, uint32_t tid,
                                    const char *name) {
    TcMemberDef md = tc_sdk_v2_member_to_def(ctx, m, tid, owner);
    TcSpecCand c = tc_member_to_cand(ctx, &md, owner, tid, name);
    if (m->kind == SDK_V2_MEMBER_OPERATOR) c.ref.kind = TC_REF_OPERATOR;
    /* A rule already found that the operands fit. */
    c.is_exact = true;
    drop_labels(ctx, &c);
    return c;
}

/* The library's operators for operands of these types; other is NULL for a
 * prefix or postfix operator. */
uint32_t tc_library_operators(TcContext *ctx, const char *op, TcType *operand, TcType *other,
                              TcSpecCand *out, uint32_t max_out) {
    if (!ctx->opts.sdk_v2) return 0;
    uint32_t n = 0, arity = other ? 2u : 1u;
    TcType *sides[] = {operand, other};
    uint32_t seen = TC_NO_INDEX;
    for (uint32_t s = 0; s < arity; ++s) {
        TcType *owner = tc_unwrap_alias(ctx, tc_resolve(ctx, sides[s]));
        if (owner->kind == TC_TY_VAR || owner->kind == TC_TY_ERROR) continue;
        uint32_t tid = tc_get_type_def_for_type(ctx, owner);
        if (tid == TC_NO_INDEX || tid == seen) continue;
        seen = tid;
        const struct TcLibraryMemo *memo = library_members(ctx, tid, sv_from_cstr(op), SDK_V2_MEMBER_OPERATOR);
        for (uint32_t i = 0; i < memo->count && n < max_out; ++i) {
            const SdkV2Member *m = memo->members[i];
            if (parameter_count(ctx->opts.sdk_v2, m) != arity) continue;
            TcSpecCand c = library_candidate(ctx, m, owner, tid, op);
            if (c.gen_param_count) {
                /* The table leaves out that the other operand of a
                 * concatenation is a sequence of the same elements. */
                TcType *rest = tc_unwrap_alias(ctx, tc_resolve(ctx, sides[1u - s]));
                TcType *element = tc_iteration_element(ctx, owner), *given = tc_iteration_element(ctx, rest);
                if (element && (!given || !tc_type_same(ctx, element, given))) continue;
            }
            out[n++] = c;
        }
    }
    TcSpecCand *free_ones = TC_SCRATCH_N(ctx, TcSpecCand, TC_MAX_OVERLOAD_CANDS);
    uint32_t count = tc_library_functions(ctx, op, free_ones, TC_MAX_OVERLOAD_CANDS);
    for (uint32_t i = 0; i < count && n < max_out; ++i) {
        if (free_ones[i].param_count != arity) continue;
        free_ones[i].is_exact = true;
        drop_labels(ctx, &free_ones[i]);
        out[n++] = free_ones[i];
    }
    return n;
}

/* Name the declaration of a subscript that a rule for collections typed. */
void tc_record_library_subscript(TcContext *ctx, const AstExpr *expr, TcType *base, TcType *value) {
    if (ctx->silent || !ctx->opts.sdk_v2 || tc_expr_decl(ctx, expr)) return;
    base = tc_unwrap_alias(ctx, tc_resolve(ctx, base));
    uint32_t tid = tc_get_type_def_for_type(ctx, base), arity = expr->as.call.arg_count;
    if (tid == TC_NO_INDEX || !arity) return;
    TcFuncParam *given = TC_SCRATCH_N(ctx, TcFuncParam, arity);
    for (uint32_t i = 0; i < arity; ++i) {
        TcType *t = tc_expr_type(ctx, expr->as.call.args[i].value);
        if (!t) return;
        given[i] = (TcFuncParam){.type = tc_literal_default(ctx, t)};
    }
    const struct TcLibraryMemo *memo = library_members(ctx, tid, sv_from_cstr("subscript"), SDK_V2_MEMBER_SUBSCRIPT);
    TcSpecCand *cands = TC_SCRATCH_N(ctx, TcSpecCand, memo->count + 1u);
    uint32_t n = 0;
    for (uint32_t i = 0; i < memo->count; ++i) {
        if (parameter_count(ctx->opts.sdk_v2, memo->members[i]) != arity) continue;
        TcMemberDef md = tc_sdk_v2_member_to_def(ctx, memo->members[i], tid, base);
        bool labels = true;
        for (uint32_t k = 0; k < arity; ++k) {
            StrView label = expr->as.call.args[k].label;
            labels &= !label.len || sv_eq(label, md.params[k].label);
        }
        if (labels) cands[n++] = library_candidate(ctx, memo->members[i], base, tid, "subscript");
    }
    TcType *want = tc_mk_func(ctx, given, arity, value, true, true);
    uint32_t best = tc_pick_function(ctx, cands, n, false, true, want);
    if (best != TC_NO_INDEX) tc_record_decl(ctx, expr, cands[best].ref);
}

/* A member that the checker describes itself, found again in the table. */
void tc_link_library_member(TcContext *ctx, const TcMemberDef *m, TcDeclRef *ref) {
    if (!ctx->opts.sdk_v2 || m->owner_type_idx >= ctx->typedef_count) return;
    static const SdkV2MemberKind kinds[] = {
        [TC_MEM_VAR] = SDK_V2_MEMBER_VAR, [TC_MEM_LET] = SDK_V2_MEMBER_LET, [TC_MEM_FUNC] = SDK_V2_MEMBER_FUNC,
        [TC_MEM_INIT] = SDK_V2_MEMBER_INIT, [TC_MEM_CASE] = SDK_V2_MEMBER_CASE,
        [TC_MEM_SUBSCRIPT] = SDK_V2_MEMBER_SUBSCRIPT};
    const struct TcLibraryMemo *memo = library_members(ctx, m->owner_type_idx, m->name, kinds[m->kind]);
    if (!memo->count && m->kind == TC_MEM_VAR)
        memo = library_members(ctx, m->owner_type_idx, m->name, SDK_V2_MEMBER_LET);
    const SdkSwiftV2 *v2 = ctx->opts.sdk_v2;
    for (uint32_t i = 0; i < memo->count; ++i) {
        const SdkV2Member *f = memo->members[i];
        bool fixed = (f->flags & (SDK_V2_MEM_FLAG_STATIC | SDK_V2_MEM_FLAG_CLASS_MEMBER)) != 0;
        if (m->kind != TC_MEM_INIT && fixed != m->is_static) continue;
        bool same = true;
        if (m->kind == TC_MEM_FUNC || m->kind == TC_MEM_INIT) {
            const char *label = sdk_v2_str(v2, f->param_labels_off);
            for (uint32_t k = 0; same && k < m->param_count; ++k) {
                size_t len = strcspn(label, ":");
                same = len && sv_eq(m->params[k].label, sv_make(label, (uint32_t)len));
                label += len + (label[len] != 0);
            }
            same &= !*label;
        }
        if (!same) continue;
        ref->origin = TC_ORIGIN_SDK;
        ref->library = f;
        return;
    }
}
