#define _POSIX_C_SOURCE 200809L

#include "typecheck_internal.h"

/* Standard types and functions known without a table. */

TcMemberDef tc_make_builtin_prop(TcContext *ctx, const char *name, TcType *ty, bool is_mut) {
    (void)ctx;
    TcMemberDef m;
    memset(&m, 0, sizeof(m));
    m.name = sv_from_cstr(name);
    m.kind = is_mut ? TC_MEM_VAR : TC_MEM_LET;
    m.type = ty;
    m.ret_type = ty;
    m.is_mutable = is_mut;
    return m;
}

TcFuncParamInfo *tc_alloc_params(TcContext *ctx, uint32_t n) {
    return n > 0 ? ARENA_ALLOC_N(&ctx->arena, TcFuncParamInfo, n) : NULL;
}

TcFuncParamInfo tc_mk_p(TcContext *ctx, const char *lbl, TcType *ty, bool has_def) {
    TcFuncParamInfo p;
    memset(&p, 0, sizeof(p));
    p.label = arena_copy_sv(&ctx->arena, sv_from_cstr(lbl));
    p.type = ty;
    p.has_default = has_def;
    return p;
}

TcMemberDef tc_make_builtin_fn(TcContext *ctx, const char *name,
                               TcFuncParamInfo *ps, uint32_t np,
                               TcType *ret, TcGenParamInfo *gs, uint32_t ng,
                               bool is_static, bool is_mutating, bool is_throws) {
    (void)ctx;
    TcMemberDef m;
    memset(&m, 0, sizeof(m));
    m.name = sv_from_cstr(name);
    m.kind = TC_MEM_FUNC;
    m.params = ps;
    m.param_count = np;
    m.ret_type = ret;
    m.gen_params = gs;
    m.gen_param_count = ng;
    m.is_static = is_static;
    m.is_mutating = is_mutating;
    m.is_throws = is_throws;
    return m;
}

static TcGenParamInfo *alloc_one_gen(TcContext *ctx, const char *name) {
    TcGenParamInfo *g = ARENA_ALLOC(&ctx->arena, TcGenParamInfo);
    g->name = arena_copy_sv(&ctx->arena, sv_from_cstr(name));
    g->id = ctx->next_gen_id++;
    return g;
}

static bool geom_sdk_has_member(const TcContext *ctx, uint32_t td_idx, const char *name) {
    if (!ctx->opts.sdk_v2 || td_idx >= ctx->typedef_count) return false;
    uint32_t sv2_idx = ctx->typedefs[td_idx].sdk_v2_type_idx;
    if (sv2_idx == TC_NO_INDEX) return false;
    size_t c = 0;
    return sdk_v2_find_member_in_type(ctx->opts.sdk_v2, sv2_idx, name, &c) != NULL && c > 0;
}

static uint32_t geom_ensure_type(TcContext *ctx, const char *mod, const char *name,
                                 const char *rswk2_mod1, const char *rswk2_mod2) {
    uint32_t idx = tc_add_typedef(ctx, sv_from_cstr(mod), sv_from_cstr(name), TC_NOM_STRUCT);
    ctx->typedefs[idx].is_builtin = true;
    if (ctx->opts.sdk_v2) {
        const SdkSwiftV2 *v2 = ctx->opts.sdk_v2;
        const SdkV2Type *st = rswk2_mod1 ? sdk_v2_find_type(v2, rswk2_mod1, name) : NULL;
        if (!st && rswk2_mod2) st = sdk_v2_find_type(v2, rswk2_mod2, name);
        if (st) {
            ctx->typedefs[idx].sdk_v2_type_idx = (uint32_t)(st - v2->types);
            tc_set_type_of_entry(ctx, TC_TABLE_SDK, ctx->typedefs[idx].sdk_v2_type_idx, idx);
            const char *conf = sdk_v2_str(v2, st->conformances_off);
            if (conf && conf[0]) tc_parse_sdk_csv_inherits(ctx, idx, conf);
        }
    }
    return idx;
}

static void geom_add_init_if_missing(TcContext *ctx, uint32_t td_idx,
                                     TcFuncParamInfo *ps, uint32_t np, TcType *ret_ty) {
    TcMemberDef m = tc_make_builtin_fn(ctx, "init", ps, np, ret_ty, NULL, 0, false, false, false);
    m.kind = TC_MEM_INIT;
    TcTypeDef *td = &ctx->typedefs[td_idx];
    if (!tc_member_list_has_init_sig(ctx, td->members, td->member_count, &m)) {
        tc_typedef_add_member(ctx, td, m);
    }
}

static void geom_add_var_if_missing(TcContext *ctx, uint32_t td_idx, const char *name, TcType *ty) {
    if (geom_sdk_has_member(ctx, td_idx, name)) return;
    TcTypeDef *td = &ctx->typedefs[td_idx];
    if (tc_td_has_member_named(td, name, false, TC_MEM_VAR) ||
        tc_td_has_member_named(td, name, false, TC_MEM_LET)) return;
    tc_typedef_add_member(ctx, td, tc_make_builtin_prop(ctx, name, ty, true));
}

static void geom_add_static_let_if_missing(TcContext *ctx, uint32_t td_idx, const char *name, TcType *ty) {
    if (geom_sdk_has_member(ctx, td_idx, name)) return;
    TcTypeDef *td = &ctx->typedefs[td_idx];
    if (tc_td_has_member_named(td, name, true, TC_MEM_LET) ||
        tc_td_has_member_named(td, name, true, TC_MEM_VAR)) return;
    TcMemberDef m = tc_make_builtin_prop(ctx, name, ty, false);
    m.is_static = true;
    tc_typedef_add_member(ctx, td, m);
}

static void geom_add_pair_inits(TcContext *ctx, uint32_t td_idx, TcType *self_ty,
                                const char *l1, const char *l2) {
    TcType *cgf = tc_mk_prim(ctx, TC_PRIM_CGFLOAT);
    TcType *dbl = tc_mk_double(ctx);
    TcType *itg = tc_mk_int(ctx);
    TcType *tys[3] = { cgf, dbl, itg };
    geom_add_init_if_missing(ctx, td_idx, NULL, 0, self_ty);
    for (int k = 0; k < 3; k++) {
        TcFuncParamInfo *ps = tc_alloc_params(ctx, 2);
        ps[0] = tc_mk_p(ctx, l1, tys[k], false);
        ps[1] = tc_mk_p(ctx, l2, tys[k], false);
        geom_add_init_if_missing(ctx, td_idx, ps, 2, self_ty);
    }
}

static void init_builtin_geom_structs(TcContext *ctx) {
    TcType *cgf = tc_mk_prim(ctx, TC_PRIM_CGFLOAT);
    TcType *dbl = tc_mk_double(ctx);
    TcType *itg = tc_mk_int(ctx);

    /* Register all 7 typedef indices first (avoid pointer invalidation across add_typedef). */
    uint32_t sz_id = geom_ensure_type(ctx, "CoreGraphics", "CGSize", "CoreFoundation", "CoreGraphics");
    uint32_t pt_id = geom_ensure_type(ctx, "CoreGraphics", "CGPoint", "CoreFoundation", "CoreGraphics");
    uint32_t rc_id = geom_ensure_type(ctx, "CoreGraphics", "CGRect", "CoreFoundation", "CoreGraphics");
    uint32_t vc_id = geom_ensure_type(ctx, "CoreGraphics", "CGVector", "CoreFoundation", "CoreGraphics");
    uint32_t xf_id = geom_ensure_type(ctx, "CoreGraphics", "CGAffineTransform", "CoreFoundation", "CoreGraphics");
    uint32_t ui_id = geom_ensure_type(ctx, "UIKit", "UIEdgeInsets", "UIKit", NULL);
    uint32_t ei_id = geom_ensure_type(ctx, "SwiftUI", "EdgeInsets", "SwiftUI", NULL);

    TcType *sz_ty = tc_build_owner_self_type(ctx, &ctx->typedefs[sz_id], sz_id);
    TcType *pt_ty = tc_build_owner_self_type(ctx, &ctx->typedefs[pt_id], pt_id);
    TcType *rc_ty = tc_build_owner_self_type(ctx, &ctx->typedefs[rc_id], rc_id);
    TcType *vc_ty = tc_build_owner_self_type(ctx, &ctx->typedefs[vc_id], vc_id);
    TcType *xf_ty = tc_build_owner_self_type(ctx, &ctx->typedefs[xf_id], xf_id);
    TcType *ui_ty = tc_build_owner_self_type(ctx, &ctx->typedefs[ui_id], ui_id);
    TcType *ei_ty = tc_build_owner_self_type(ctx, &ctx->typedefs[ei_id], ei_id);

    /* CGSize */
    geom_add_var_if_missing(ctx, sz_id, "width", cgf);
    geom_add_var_if_missing(ctx, sz_id, "height", cgf);
    geom_add_static_let_if_missing(ctx, sz_id, "zero", sz_ty);
    geom_add_pair_inits(ctx, sz_id, sz_ty, "width", "height");

    /* CGPoint */
    geom_add_var_if_missing(ctx, pt_id, "x", cgf);
    geom_add_var_if_missing(ctx, pt_id, "y", cgf);
    geom_add_static_let_if_missing(ctx, pt_id, "zero", pt_ty);
    geom_add_pair_inits(ctx, pt_id, pt_ty, "x", "y");

    /* CGRect */
    geom_add_var_if_missing(ctx, rc_id, "origin", pt_ty);
    geom_add_var_if_missing(ctx, rc_id, "size", sz_ty);
    geom_add_static_let_if_missing(ctx, rc_id, "zero", rc_ty);
    geom_add_static_let_if_missing(ctx, rc_id, "null", rc_ty);
    geom_add_static_let_if_missing(ctx, rc_id, "infinite", rc_ty);
    if (!geom_sdk_has_member(ctx, rc_id, "width"))
        tc_typedef_add_member(ctx, &ctx->typedefs[rc_id], tc_make_builtin_prop(ctx, "width", cgf, false));
    if (!geom_sdk_has_member(ctx, rc_id, "height"))
        tc_typedef_add_member(ctx, &ctx->typedefs[rc_id], tc_make_builtin_prop(ctx, "height", cgf, false));
    if (!geom_sdk_has_member(ctx, rc_id, "minX")) {
        const char *mprops[] = { "minX", "midX", "maxX", "minY", "midY", "maxY" };
        for (size_t k = 0; k < sizeof(mprops) / sizeof(mprops[0]); k++) {
            if (!geom_sdk_has_member(ctx, rc_id, mprops[k]))
                tc_typedef_add_member(ctx, &ctx->typedefs[rc_id], tc_make_builtin_prop(ctx, mprops[k], cgf, false));
        }
    }
    geom_add_init_if_missing(ctx, rc_id, NULL, 0, rc_ty);
    {
        TcFuncParamInfo *ps = tc_alloc_params(ctx, 2);
        ps[0] = tc_mk_p(ctx, "origin", pt_ty, false);
        ps[1] = tc_mk_p(ctx, "size", sz_ty, false);
        geom_add_init_if_missing(ctx, rc_id, ps, 2, rc_ty);
    }
    {
        TcType *tys[3] = { cgf, dbl, itg };
        for (int k = 0; k < 3; k++) {
            TcFuncParamInfo *ps = tc_alloc_params(ctx, 4);
            ps[0] = tc_mk_p(ctx, "x", tys[k], false);
            ps[1] = tc_mk_p(ctx, "y", tys[k], false);
            ps[2] = tc_mk_p(ctx, "width", tys[k], false);
            ps[3] = tc_mk_p(ctx, "height", tys[k], false);
            geom_add_init_if_missing(ctx, rc_id, ps, 4, rc_ty);
        }
    }

    /* CGVector */
    geom_add_var_if_missing(ctx, vc_id, "dx", cgf);
    geom_add_var_if_missing(ctx, vc_id, "dy", cgf);
    geom_add_static_let_if_missing(ctx, vc_id, "zero", vc_ty);
    geom_add_pair_inits(ctx, vc_id, vc_ty, "dx", "dy");

    /* CGAffineTransform */
    {
        const char *fnames[] = { "a", "b", "c", "d", "tx", "ty" };
        for (size_t k = 0; k < 6; k++) geom_add_var_if_missing(ctx, xf_id, fnames[k], cgf);
        geom_add_static_let_if_missing(ctx, xf_id, "identity", xf_ty);
        geom_add_init_if_missing(ctx, xf_id, NULL, 0, xf_ty);
        TcFuncParamInfo *p6 = tc_alloc_params(ctx, 6);
        for (size_t k = 0; k < 6; k++) p6[k] = tc_mk_p(ctx, fnames[k], cgf, false);
        geom_add_init_if_missing(ctx, xf_id, p6, 6, xf_ty);
        TcFuncParamInfo *pt = tc_alloc_params(ctx, 2);
        pt[0] = tc_mk_p(ctx, "translationX", cgf, false);
        pt[1] = tc_mk_p(ctx, "y", cgf, false);
        geom_add_init_if_missing(ctx, xf_id, pt, 2, xf_ty);
        TcFuncParamInfo *ps = tc_alloc_params(ctx, 2);
        ps[0] = tc_mk_p(ctx, "scaleX", cgf, false);
        ps[1] = tc_mk_p(ctx, "y", cgf, false);
        geom_add_init_if_missing(ctx, xf_id, ps, 2, xf_ty);
        TcFuncParamInfo *pr = tc_alloc_params(ctx, 1);
        pr[0] = tc_mk_p(ctx, "rotationAngle", cgf, false);
        geom_add_init_if_missing(ctx, xf_id, pr, 1, xf_ty);
    }

    /* UIEdgeInsets */
    {
        const char *fnames[] = { "top", "left", "bottom", "right" };
        for (size_t k = 0; k < 4; k++) geom_add_var_if_missing(ctx, ui_id, fnames[k], cgf);
        geom_add_static_let_if_missing(ctx, ui_id, "zero", ui_ty);
        geom_add_init_if_missing(ctx, ui_id, NULL, 0, ui_ty);
        TcFuncParamInfo *p4 = tc_alloc_params(ctx, 4);
        for (size_t k = 0; k < 4; k++) p4[k] = tc_mk_p(ctx, fnames[k], cgf, false);
        geom_add_init_if_missing(ctx, ui_id, p4, 4, ui_ty);
    }

    /* EdgeInsets (SwiftUI) */
    {
        const char *fnames[] = { "top", "leading", "bottom", "trailing" };
        for (size_t k = 0; k < 4; k++) geom_add_var_if_missing(ctx, ei_id, fnames[k], cgf);
        geom_add_init_if_missing(ctx, ei_id, NULL, 0, ei_ty);
        TcFuncParamInfo *p4 = tc_alloc_params(ctx, 4);
        for (size_t k = 0; k < 4; k++) p4[k] = tc_mk_p(ctx, fnames[k], cgf, false);
        geom_add_init_if_missing(ctx, ei_id, p4, 4, ei_ty);
    }
}

/* Sequence transforms share the receiver's Element (a labeled tuple for
 * Dictionary). The output and accumulator are fresh parameters of each
 * method, independent of the receiver and neighboring calls. */
/* `where Element: P` on a member of the library. */
static AstWhereClause *element_where(TcContext *ctx, const char *protocol) {
    AstType *names = ARENA_ALLOC_N(&ctx->arena, AstType, 2);
    memset(names, 0, 2 * sizeof(*names));
    names[0].kind = names[1].kind = TYPE_NAMED;
    names[0].as.named.name.name = sv_from_cstr("Element");
    names[1].as.named.name.name = sv_from_cstr(protocol);
    AstWhereClause *where = ARENA_ALLOC(&ctx->arena, AstWhereClause);
    memset(where, 0, sizeof(*where));
    where->reqs = ARENA_ALLOC(&ctx->arena, AstGenericReq);
    memset(where->reqs, 0, sizeof(*where->reqs));
    where->reqs[0] = (AstGenericReq){.kind = REQ_CONFORM, .lhs = &names[0], .rhs = &names[1]};
    where->req_count = 1;
    return where;
}

static void add_sequence_transforms(TcContext *ctx, TcTypeDef *td,
                                    TcType *elem, TcType *filtered) {
    TcFuncParam inputs[2] = {{.type = elem}, {.type = elem}};
    const char *names[] = {"map", "compactMap", "flatMap"};
    for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); ++i) {
        TcGenParamInfo *gt = alloc_one_gen(ctx, "T");
        TcType *t = tc_mk_gen(ctx, gt->name, gt->id);
        TcType *array = tc_mk_array(ctx, t);
        TcType *result = i == 0 ? t : i == 1 ? tc_mk_opt(ctx, t) : array;
        TcFuncParamInfo *ps = tc_alloc_params(ctx, 1);
        ps[0] = tc_mk_p(ctx, "_", tc_mk_func(ctx, inputs, 1, result, true, false), false);
        tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, names[i], ps, 1, array,
                                                          gt, 1, false, false, false));
    }

    TcFuncParamInfo *predicate = tc_alloc_params(ctx, 1);
    predicate[0] = tc_mk_p(ctx, "_", tc_mk_func(ctx, inputs, 1, tc_mk_bool(ctx), true, false), false);
    tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "filter", predicate, 1, filtered,
                                                      NULL, 0, false, false, false));
    tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "allSatisfy", predicate, 1, tc_mk_bool(ctx),
                                                      NULL, 0, false, false, false));
    TcFuncParamInfo *body = tc_alloc_params(ctx, 1);
    body[0] = tc_mk_p(ctx, "_", tc_mk_func(ctx, inputs, 1, tc_mk_void(ctx), true, false), false);
    tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "forEach", body, 1, tc_mk_void(ctx),
                                                      NULL, 0, false, false, false));
    TcFuncParamInfo *order = tc_alloc_params(ctx, 1);
    order[0] = tc_mk_p(ctx, "by", tc_mk_func(ctx, inputs, 2, tc_mk_bool(ctx), true, false), false);
    tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "sorted", order, 1, tc_mk_array(ctx, elem),
                                                      NULL, 0, false, false, false));

    /* reduce(into:_:) borrows the accumulator inout, while the ordinary
     * overload requires the closure to return a new accumulator. */
    for (unsigned into = 0; into < 2; ++into) {
        TcGenParamInfo *gr = alloc_one_gen(ctx, "Result");
        TcType *r = tc_mk_gen(ctx, gr->name, gr->id);
        inputs[0].type = r;
        inputs[0].is_inout = into != 0;
        TcType *step = tc_mk_func(ctx, inputs, 2, into ? tc_mk_void(ctx) : r, true, false);
        TcFuncParamInfo *ps = tc_alloc_params(ctx, 2);
        ps[0] = tc_mk_p(ctx, into ? "into" : "_", r, false);
        ps[1] = tc_mk_p(ctx, "_", step, false);
        tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "reduce", ps, 2, r,
                                                          gr, 1, false, false, false));
    }
}

/* Model the protocol inheritance used by both generic constraints and
 * for-in. A wrapper may carry either its element or an entire base
 * collection, so its type arguments must survive until projection. */
static void builtin_parent(TcContext *ctx, TcTypeDef *td, const char *parent) {
    StrView *all = ARENA_ALLOC_N(&ctx->arena, StrView, td->inherit_count + 1u);
    if (td->inherit_count) memcpy(all, td->inherits, sizeof(*all) * td->inherit_count);
    all[td->inherit_count++] = sv_from_cstr(parent);
    td->inherits = all;
}

static void init_iteration_types(TcContext *ctx) {
    /* String and its slices use the same opaque position type. */
    uint32_t position = tc_add_typedef(ctx, sv_from_cstr("Swift"), sv_from_cstr("String.Index"),
                                       TC_NOM_STRUCT);
    ctx->typedefs[position].is_builtin = true;
    tc_parse_sdk_csv_inherits(ctx, position, "Comparable,Hashable,Sendable");
    static const struct { const char *name, *parent; } protocols[] = {
        {"Collection", "Sequence"}, {"BidirectionalCollection", "Collection"},
        {"RandomAccessCollection", "BidirectionalCollection"},
        {"MutableCollection", "Collection"}, {"RangeReplaceableCollection", "Collection"}
    };
    for (size_t i = 0; i < sizeof(protocols) / sizeof(protocols[0]); ++i) {
        uint32_t idx = tc_find_typedef_idx(ctx, sv_from_cstr(protocols[i].name));
        builtin_parent(ctx, &ctx->typedefs[idx], protocols[i].parent);
    }
    static const struct { const char *name, *parent; } sequences[] = {
        {"ArraySlice", "RandomAccessCollection"}, {"ContiguousArray", "RandomAccessCollection"},
        {"ArraySlice", "RangeReplaceableCollection"}, {"ContiguousArray", "RangeReplaceableCollection"},
        {"AnySequence", "Sequence"}, {"AnyIterator", "Sequence"},
        {"AnyCollection", "Collection"}, {"AnyBidirectionalCollection", "BidirectionalCollection"},
        {"AnyRandomAccessCollection", "RandomAccessCollection"},
        {"CollectionOfOne", "RandomAccessCollection"}, {"EmptyCollection", "RandomAccessCollection"},
        {"Repeated", "RandomAccessCollection"}, {"StrideTo", "Sequence"},
        {"StrideThrough", "Sequence"}, {"IndexingIterator", "Sequence"},
        {"ReversedCollection", "BidirectionalCollection"}, {"Slice", "Collection"},
        {"EnumeratedSequence", "Sequence"}, {"Zip2Sequence", "Sequence"}
    };
    for (size_t i = 0; i < sizeof(sequences) / sizeof(sequences[0]); ++i) {
        uint32_t idx = tc_add_typedef(ctx, sv_from_cstr("Swift"), sv_from_cstr(sequences[i].name),
                                      TC_NOM_STRUCT);
        TcTypeDef *td = &ctx->typedefs[idx];
        td->is_builtin = true;
        td->gen_param_count = sv_eq_cstr(td->name, "Zip2Sequence") ? 2 : 1;
        td->gen_params = ARENA_ALLOC_N(&ctx->arena, TcGenParamInfo, td->gen_param_count);
        for (uint32_t j = 0; j < td->gen_param_count; ++j) {
            td->gen_params[j].id = ctx->next_gen_id++;
            td->gen_params[j].name = sv_from_cstr(j ? "Sequence2" :
                td->gen_param_count == 2 ? "Sequence1" : "Element");
        }
        builtin_parent(ctx, td, sequences[i].parent);
    }
}

static TcGenParamInfo *core_gen(TcContext *ctx, const char *name, const char *protocol);

TcType *tc_iteration_type(TcContext *ctx, const char *name, TcType *element) {
    StrView n = sv_from_cstr(name);
    return tc_mk_nominal(ctx, sv_from_cstr("Swift"), n, &element, 1, tc_find_typedef_idx(ctx, n));
}

static void init_iteration_functions(TcContext *ctx) {
    uint32_t array = tc_find_typedef_idx(ctx, sv_from_cstr("Array"));
    TcTypeDef *td = &ctx->typedefs[array];
    TcType *e = tc_mk_gen(ctx, td->gen_params[0].name, td->gen_params[0].id);
    TcType *indices = tc_iteration_type(ctx, "Range", tc_mk_int(ctx));
    tc_typedef_add_member(ctx, td, tc_make_builtin_prop(ctx, "indices", indices, false));
    TcType *iterator = tc_iteration_type(ctx, "IndexingIterator", tc_mk_array(ctx, e));
    tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "makeIterator", NULL, 0, iterator,
                                               NULL, 0, false, false, false));

    TcGenParamInfo *g = alloc_one_gen(ctx, "Element");
    TcType *element = tc_mk_gen(ctx, g->name, g->id);
    TcFuncParamInfo *params = tc_alloc_params(ctx, 2);
    params[0] = tc_mk_p(ctx, "_", element, false);
    params[1] = tc_mk_p(ctx, "count", tc_mk_int(ctx), false);
    tc_scope_add_func(ctx, &ctx->global_scope, sv_from_cstr("repeatElement"), params, 2,
                      tc_iteration_type(ctx, "Repeated", element), g, 1, false, false, false, false, false);
    const TcPrimKind bounds[] = {TC_PRIM_INT, TC_PRIM_DOUBLE, TC_PRIM_FLOAT};
    for (size_t i = 0; i < sizeof(bounds) / sizeof(bounds[0]); ++i) {
        for (unsigned through = 0; through < 2; ++through) {
            TcType *bound = tc_mk_prim(ctx, bounds[i]);
            TcFuncParamInfo *ps = tc_alloc_params(ctx, 3);
            ps[0] = tc_mk_p(ctx, "from", bound, false);
            ps[1] = tc_mk_p(ctx, through ? "through" : "to", bound, false);
            ps[2] = tc_mk_p(ctx, "by", bound, false);
            tc_scope_add_func(ctx, &ctx->global_scope, sv_from_cstr("stride"), ps, 3,
                              tc_iteration_type(ctx, through ? "StrideThrough" : "StrideTo", bound),
                              NULL, 0, false, false, false, false, false);
        }
    }
    /* The other types that have a distance, which can be of another type. */
    for (unsigned through = 0; through < 2; ++through) {
        TcGenParamInfo *t = core_gen(ctx, "T", "Strideable");
        TcType *bound = tc_mk_gen(ctx, t->name, t->id);
        TcFuncParamInfo *ps = tc_alloc_params(ctx, 3);
        ps[0] = tc_mk_p(ctx, "from", bound, false);
        ps[1] = tc_mk_p(ctx, through ? "through" : "to", bound, false);
        ps[2] = tc_mk_p(ctx, "by", tc_intern_projection(ctx, bound, sv_from_cstr("Stride")), false);
        /* Behind the others, which know that a step of 0.25 makes the literals beside it doubles. */
        tc_scope_add_func(ctx, &ctx->global_scope, sv_from_cstr("stride"), ps, 3,
                          tc_iteration_type(ctx, through ? "StrideThrough" : "StrideTo", bound),
                          t, 1, false, false, false, false, false)->is_disfavored = true;
    }
}

/* A freestanding check may lack a module describing the priority type.
 * Prefer the source or imported definition when one is available. */
void tc_init_task_priority(TcContext *ctx) {
    StrView name = sv_from_cstr("TaskPriority");
    StrView module = sv_from_cstr("_Concurrency");
    if (tc_find_typedef_idx(ctx, name) != TC_NO_INDEX ||
        tc_sdk_find_and_register_type(ctx, module, name) != TC_NO_INDEX) return;
    uint32_t idx = tc_add_typedef(ctx, module, name, TC_NOM_STRUCT);
    TcTypeDef *td = &ctx->typedefs[idx];
    td->is_builtin = true;
    TcType *type = tc_mk_nominal(ctx, module, name, NULL, 0, idx);
    const char *protocols[] = {"RawRepresentable", "Equatable", "Comparable", "Sendable",
                               "Codable", "Encodable", "Decodable"};
    td->inherit_count = sizeof(protocols) / sizeof(protocols[0]);
    td->inherits = ARENA_ALLOC_N(&ctx->arena, StrView, td->inherit_count);
    for (uint32_t i = 0; i < td->inherit_count; ++i)
        td->inherits[i] = sv_from_cstr(protocols[i]);
    const char *levels[] = {"high", "medium", "low", "userInitiated", "utility", "background",
                            "userInteractive", "default"};
    for (size_t i = 0; i < sizeof(levels) / sizeof(levels[0]); ++i) {
        TcMemberDef level = tc_make_builtin_prop(ctx, levels[i], type, false);
        level.is_static = true;
        tc_typedef_add_member(ctx, td, level);
    }
    TcType *raw = tc_mk_prim(ctx, TC_PRIM_UINT8);
    tc_typedef_add_member(ctx, td, tc_make_builtin_prop(ctx, "rawValue", raw, false));
    TcFuncParamInfo *param = tc_alloc_params(ctx, 1);
    param[0] = tc_mk_p(ctx, "rawValue", raw, false);
    TcMemberDef init = tc_make_builtin_fn(ctx, "init", param, 1, type, NULL, 0, false, false, false);
    init.kind = TC_MEM_INIT;
    tc_typedef_add_member(ctx, td, init);
}

static TcGenParamInfo bounded_gen(TcContext *ctx, const char *name, const char *protocol) {
    TcGenParamInfo g = {.name = sv_from_cstr(name), .id = ctx->next_gen_id++};
    if (!protocol) return g;
    AstType *bound = ARENA_ALLOC(&ctx->arena, AstType);
    bound->kind = TYPE_NAMED;
    bound->as.named.name.name = sv_from_cstr(protocol);
    g.constraint = bound;
    return g;
}

static TcGenParamInfo *core_gen(TcContext *ctx, const char *name, const char *protocol) {
    TcGenParamInfo *g = ARENA_ALLOC(&ctx->arena, TcGenParamInfo);
    *g = bounded_gen(ctx, name, protocol);
    return g;
}

/* The table has the declaration but not the default arguments and
 * requirements, which are the reason to describe the function here. */
static void core_function(TcContext *ctx, const char *name, const TcFuncParamInfo *params, uint32_t count,
                          TcType *ret, TcGenParamInfo *gens, uint32_t gen_count) {
    TcFuncParamInfo *ps = tc_alloc_params(ctx, count);
    memcpy(ps, params, sizeof(*ps) * count);
    TcSymbol *sym = tc_scope_add_func(ctx, &ctx->global_scope, sv_from_cstr(name), ps, count, ret, gens, gen_count,
                                      false, false, false, false, ret->kind == TC_TY_PRIM && ret->as.prim == TC_PRIM_NEVER);
    size_t n = 0;
    const SdkSwiftV2 *v2 = ctx->opts.sdk_v2;
    const SdkV2Func *fs = v2 ? sdk_v2_find_funcs(v2, "Swift", name, &n) : NULL;
    for (size_t i = 0; i < n; ++i) {
        const char *label = sdk_v2_str(v2, fs[i].param_labels_off);
        uint32_t k = 0;
        for (; k < count; ++k) {
            size_t len = strcspn(label, ":");
            if (!len || !sv_eq(ps[k].label, sv_make(label, (uint32_t)len))) break;
            label += len + (label[len] != 0);
        }
        if (k != count || *label) continue;
        sym->origin = TC_ORIGIN_SDK;
        sym->library = &fs[i];
        return;
    }
}

static TcFuncParamInfo lazy_param(TcContext *ctx, TcType *value, bool has_default) {
    TcFuncParamInfo p = tc_mk_p(ctx, "_", tc_mk_func(ctx, NULL, 0, value, false, false), has_default);
    p.facts.autoclosure = true;
    return p;
}

/* The free functions whose defaults or requirements matter to a call. */
static void init_core_functions(TcContext *ctx) {
    TcType *none = tc_mk_void(ctx), *text = tc_mk_string(ctx), *never = tc_mk_never(ctx);
    TcPrimKind fixed;
    TcType *file = tc_lookup_prim_kind(sv_from_cstr("StaticString"), &fixed) ? tc_mk_prim(ctx, fixed)
        : tc_mk_nominal(ctx, sv_from_cstr("Swift"), sv_from_cstr("StaticString"), NULL, 0,
                        tc_find_typedef_idx(ctx, sv_from_cstr("StaticString")));
    TcFuncParamInfo items = tc_mk_p(ctx, "_", tc_mk_any(ctx), false);
    items.is_variadic = true;
    TcFuncParamInfo separator = tc_mk_p(ctx, "separator", text, true);
    TcFuncParamInfo terminator = tc_mk_p(ctx, "terminator", text, true);
    TcFuncParamInfo where[] = {tc_mk_p(ctx, "file", file, true),
                               tc_mk_p(ctx, "line", tc_mk_prim(ctx, TC_PRIM_UINT), true)};
    static const char *const printers[] = {"print", "debugPrint"};
    for (unsigned i = 0; i < 2; ++i) {
        core_function(ctx, printers[i], (TcFuncParamInfo[]){items, separator, terminator}, 3, none, NULL, 0);
        TcGenParamInfo *g = core_gen(ctx, "Target", "TextOutputStream");
        TcFuncParamInfo to = tc_mk_p(ctx, "to", tc_mk_gen(ctx, g->name, g->id), false);
        to.is_inout = true;
        core_function(ctx, printers[i], (TcFuncParamInfo[]){items, separator, terminator, to}, 4, none, g, 1);
    }
    static const char *const stops[] = {"fatalError", "preconditionFailure", "assertionFailure"};
    for (unsigned i = 0; i < 3; ++i)
        core_function(ctx, stops[i], (TcFuncParamInfo[]){lazy_param(ctx, text, true), where[0], where[1]}, 3,
                      i < 2 ? never : none, NULL, 0);
    static const char *const checks[] = {"assert", "precondition"};
    for (unsigned i = 0; i < 2; ++i)
        core_function(ctx, checks[i], (TcFuncParamInfo[]){lazy_param(ctx, tc_mk_bool(ctx), false),
                      lazy_param(ctx, text, true), where[0], where[1]}, 4, none, NULL, 0);
    static const char *const extremes[] = {"min", "max"};
    for (unsigned i = 0; i < 2; ++i) {
        TcGenParamInfo *g = core_gen(ctx, "T", "Comparable"), *h = core_gen(ctx, "T", "Comparable");
        TcFuncParamInfo x = tc_mk_p(ctx, "_", tc_mk_gen(ctx, g->name, g->id), false);
        core_function(ctx, extremes[i], (TcFuncParamInfo[]){x, x}, 2, x.type, g, 1);
        TcFuncParamInfo y = tc_mk_p(ctx, "_", tc_mk_gen(ctx, h->name, h->id), false), rest = y;
        rest.is_variadic = true;
        core_function(ctx, extremes[i], (TcFuncParamInfo[]){y, y, y, rest}, 4, y.type, h, 1);
    }
    {
        TcGenParamInfo *g = core_gen(ctx, "T", NULL);
        TcFuncParamInfo x = tc_mk_p(ctx, "_", tc_mk_gen(ctx, g->name, g->id), false);
        x.is_inout = true;
        core_function(ctx, "swap", (TcFuncParamInfo[]){x, x}, 2, none, g, 1);
    }
    {
        TcGenParamInfo *g = core_gen(ctx, "T", "SignedNumeric");
        AstType *both = ARENA_ALLOC(&ctx->arena, AstType);
        both->kind = TYPE_COMPOSITION;
        both->as.comp.types = ARENA_ALLOC_N(&ctx->arena, AstType *, 2);
        both->as.comp.types[0] = (AstType *)bounded_gen(ctx, "T", "Comparable").constraint;
        both->as.comp.types[1] = (AstType *)g->constraint;
        both->as.comp.type_count = 2;
        g->constraint = both;
        TcFuncParamInfo x = tc_mk_p(ctx, "_", tc_mk_gen(ctx, g->name, g->id), false);
        core_function(ctx, "abs", &x, 1, x.type, g, 1);
    }
    {
        TcGenParamInfo *gs = ARENA_ALLOC_N(&ctx->arena, TcGenParamInfo, 2);
        gs[0] = bounded_gen(ctx, "Sequence1", "Sequence");
        gs[1] = bounded_gen(ctx, "Sequence2", "Sequence");
        TcType *inputs[] = {tc_mk_gen(ctx, gs[0].name, gs[0].id), tc_mk_gen(ctx, gs[1].name, gs[1].id)};
        StrView zip = sv_from_cstr("Zip2Sequence");
        TcType *zipped = tc_mk_nominal(ctx, sv_from_cstr("Swift"), zip, inputs, 2, tc_find_typedef_idx(ctx, zip));
        core_function(ctx, "zip", (TcFuncParamInfo[]){tc_mk_p(ctx, "_", inputs[0], false),
                      tc_mk_p(ctx, "_", inputs[1], false)}, 2, zipped, gs, 2);
    }
    core_function(ctx, "readLine", (TcFuncParamInfo[]){tc_mk_p(ctx, "strippingNewline", tc_mk_bool(ctx), true)}, 1,
                  tc_mk_opt(ctx, text), NULL, 0);
}

void tc_init_builtin_stdlib(TcContext *ctx) {
    tc_add_import(ctx, sv_from_cstr("Swift"));
    if (ctx->opts.sdk_v2 && sdk_v2_find_module(ctx->opts.sdk_v2, "_Concurrency", NULL))
        tc_add_import(ctx, sv_from_cstr("_Concurrency"));

    /* Core stdlib primitives */
    const char *prims[] = {
        "Int", "Int8", "Int16", "Int32", "Int64",
        "UInt", "UInt8", "UInt16", "UInt32", "UInt64",
        "Double", "Float", "CGFloat", "Bool", "String",
        "Character", "Substring", "StaticString", "Void", "Never",
    };
    for (size_t i = 0; i < sizeof(prims) / sizeof(prims[0]); i++) {
        uint32_t idx = tc_add_typedef(ctx, sv_from_cstr("Swift"), sv_from_cstr(prims[i]), TC_NOM_STRUCT);
        ctx->typedefs[idx].is_builtin = true;
    }

    /* Void() constructs the empty tuple. */
    uint32_t unit = tc_find_typedef_idx(ctx, sv_from_cstr("Void"));
    TcMemberDef init = tc_make_builtin_fn(ctx, "init", NULL, 0, tc_mk_void(ctx), NULL, 0,
                                      false, false, false);
    init.kind = TC_MEM_INIT;
    tc_typedef_add_member(ctx, &ctx->typedefs[unit], init);

    /* Core stdlib protocols */
    const char *protos[] = {
        "Equatable", "Hashable", "Comparable", "Codable", "Encodable", "Decodable",
        "CaseIterable", "RawRepresentable",
        "CustomStringConvertible", "Error", "Sendable", "Copyable", "Numeric",
        "BinaryInteger", "FloatingPoint", "AdditiveArithmetic", "Sequence", "Collection",
        "BidirectionalCollection", "RandomAccessCollection", "MutableCollection",
        "RangeReplaceableCollection", "IteratorProtocol",
    };
    for (size_t i = 0; i < sizeof(protos) / sizeof(protos[0]); i++) {
        uint32_t idx = tc_add_typedef(ctx, sv_from_cstr("Swift"), sv_from_cstr(protos[i]), TC_NOM_PROTOCOL);
        ctx->typedefs[idx].is_builtin = true;
    }

    TcTypeDef *codable = &ctx->typedefs[tc_find_typedef_idx(ctx, sv_from_cstr("Codable"))];
    codable->inherits = ARENA_ALLOC_N(&ctx->arena, StrView, 2);
    codable->inherits[0] = sv_from_cstr("Decodable");
    codable->inherits[1] = sv_from_cstr("Encodable");
    codable->inherit_count = 2;

    TcTypeDef *error = &ctx->typedefs[tc_find_typedef_idx(ctx, sv_from_cstr("Error"))];
    error->inherits = ARENA_ALLOC_N(&ctx->arena, StrView, 1);
    error->inherits[0] = sv_from_cstr("Sendable");
    error->inherit_count = 1;

    init_iteration_types(ctx);

    /* Wave-21D: UnicodeScalar & StaticString builtin members */
    {
        uint32_t us_id = tc_find_typedef_idx(ctx, sv_from_cstr("UnicodeScalar"));
        if (us_id == TC_NO_INDEX) {
            us_id = tc_add_typedef(ctx, sv_from_cstr("Swift"), sv_from_cstr("UnicodeScalar"), TC_NOM_STRUCT);
            ctx->typedefs[us_id].is_builtin = true;
        }
        TcTypeDef *ustd = &ctx->typedefs[us_id];
        TcType *us_ty = tc_mk_nominal(ctx, sv_from_cstr("Swift"), sv_from_cstr("Unicode.Scalar"), NULL, 0, us_id);
        tc_typedef_add_member(ctx, ustd, tc_make_builtin_prop(ctx, "value", tc_mk_prim(ctx, TC_PRIM_UINT32), false));
        TcFuncParamInfo *up = tc_alloc_params(ctx, 1);
        up[0] = tc_mk_p(ctx, "_", tc_mk_prim(ctx, TC_PRIM_UINT32), false);
        TcMemberDef um = tc_make_builtin_fn(ctx, "init", up, 1, tc_mk_opt(ctx, us_ty), NULL, 0, false, false, false);
        um.kind = TC_MEM_INIT;
        um.is_failable_init = true;
        tc_typedef_add_member(ctx, ustd, um);
        TcFuncParamInfo *up8 = tc_alloc_params(ctx, 1);
        up8[0] = tc_mk_p(ctx, "_", tc_mk_prim(ctx, TC_PRIM_UINT8), false);
        TcMemberDef um8 = tc_make_builtin_fn(ctx, "init", up8, 1, us_ty, NULL, 0, false, false, false);
        um8.kind = TC_MEM_INIT;
        tc_typedef_add_member(ctx, ustd, um8);

        uint32_t ss_id = tc_find_typedef_idx(ctx, sv_from_cstr("StaticString"));
        if (ss_id != TC_NO_INDEX) {
            TcTypeDef *sstd = &ctx->typedefs[ss_id];
            tc_typedef_add_member(ctx, sstd, tc_make_builtin_prop(ctx, "utf8CodeUnitCount", tc_mk_int(ctx), false));
            tc_typedef_add_member(ctx, sstd, tc_make_builtin_prop(ctx, "hasPointerRepresentation", tc_mk_bool(ctx), false));
            tc_typedef_add_member(ctx, sstd, tc_make_builtin_prop(ctx, "isASCII", tc_mk_bool(ctx), false));
        }
    }

    /* Numeric initializers & bounds for ALL integer and floating-point types */
    const char *num_types[] = {
        "Int", "Int8", "Int16", "Int32", "Int64",
        "UInt", "UInt8", "UInt16", "UInt32", "UInt64",
        "Double", "Float", "CGFloat"
    };
    const char *all_int_srcs[] = {
        "Int", "Int8", "Int16", "Int32", "Int64",
        "UInt", "UInt8", "UInt16", "UInt32", "UInt64"
    };
    for (size_t i = 0; i < sizeof(num_types) / sizeof(num_types[0]); i++) {
        uint32_t tid = tc_find_typedef_idx(ctx, sv_from_cstr(num_types[i]));
        TcTypeDef *td = &ctx->typedefs[tid];
        TcPrimKind pk;
        tc_lookup_prim_kind(sv_from_cstr(num_types[i]), &pk);
        TcType *self_ty = tc_mk_prim(ctx, pk);

        if (tc_prim_is_int(pk)) {
            for (size_t j = 0; j < sizeof(all_int_srcs) / sizeof(all_int_srcs[0]); j++) {
                TcPrimKind spk;
                tc_lookup_prim_kind(sv_from_cstr(all_int_srcs[j]), &spk);
                TcFuncParamInfo *ps = tc_alloc_params(ctx, 1);
                ps[0] = tc_mk_p(ctx, "_", tc_mk_prim(ctx, spk), false);
                TcMemberDef m = tc_make_builtin_fn(ctx, "init", ps, 1, self_ty, NULL, 0, false, false, false);
                m.kind = TC_MEM_INIT;
                tc_typedef_add_member(ctx, td, m);

                TcFuncParamInfo *tp = tc_alloc_params(ctx, 1);
                tp[0] = tc_mk_p(ctx, "truncatingIfNeeded", tc_mk_prim(ctx, spk), false);
                TcMemberDef tm = tc_make_builtin_fn(ctx, "init", tp, 1, self_ty, NULL, 0, false, false, false);
                tm.kind = TC_MEM_INIT;
                tc_typedef_add_member(ctx, td, tm);

                TcFuncParamInfo *ep = tc_alloc_params(ctx, 1);
                ep[0] = tc_mk_p(ctx, "exactly", tc_mk_prim(ctx, spk), false);
                TcMemberDef em = tc_make_builtin_fn(ctx, "init", ep, 1, tc_mk_opt(ctx, self_ty), NULL, 0, false, false, false);
                em.kind = TC_MEM_INIT;
                em.is_failable_init = true;
                tc_typedef_add_member(ctx, td, em);
            }
            if (pk == TC_PRIM_UINT8) {
                TcFuncParamInfo *ap = tc_alloc_params(ctx, 1);
                ap[0] = tc_mk_p(ctx, "ascii", tc_mk_string(ctx), false);
                TcMemberDef am = tc_make_builtin_fn(ctx, "init", ap, 1, self_ty, NULL, 0, false, false, false);
                am.kind = TC_MEM_INIT;
                tc_typedef_add_member(ctx, td, am);
            }
            /* Also allow Int/UInt/etc. from Double/Float/CGFloat */
            const char *fsrcs[] = { "Double", "Float", "CGFloat" };
            for (size_t j = 0; j < 3; j++) {
                TcPrimKind spk;
                tc_lookup_prim_kind(sv_from_cstr(fsrcs[j]), &spk);
                TcFuncParamInfo *ps = tc_alloc_params(ctx, 1);
                ps[0] = tc_mk_p(ctx, "_", tc_mk_prim(ctx, spk), false);
                TcMemberDef m = tc_make_builtin_fn(ctx, "init", ps, 1, self_ty, NULL, 0, false, false, false);
                m.kind = TC_MEM_INIT;
                tc_typedef_add_member(ctx, td, m);
            }
        } else {
            /* init<Source: BinaryInteger>(_ value: Source) */
            TcFuncParamInfo *whole = tc_alloc_params(ctx, 1);
            TcGenParamInfo *source = core_gen(ctx, "Source", "BinaryInteger");
            whole[0] = tc_mk_p(ctx, "_", tc_mk_gen(ctx, source->name, source->id), false);
            TcMemberDef any_width = tc_make_builtin_fn(ctx, "init", whole, 1, self_ty, source, 1, false, false, false);
            any_width.kind = TC_MEM_INIT;
            tc_typedef_add_member(ctx, td, any_width);
            const char *srcs[] = { "Int", "Double", "Float", "CGFloat" };
            for (size_t j = 0; j < 4; j++) {
                TcPrimKind spk;
                tc_lookup_prim_kind(sv_from_cstr(srcs[j]), &spk);
                TcFuncParamInfo *ps = tc_alloc_params(ctx, 1);
                ps[0] = tc_mk_p(ctx, "_", tc_mk_prim(ctx, spk), false);
                TcMemberDef m = tc_make_builtin_fn(ctx, "init", ps, 1, self_ty, NULL, 0, false, false, false);
                m.kind = TC_MEM_INIT;
                tc_typedef_add_member(ctx, td, m);
            }
        }
        /* Failable init from String */
        TcFuncParamInfo *ps = tc_alloc_params(ctx, 1);
        ps[0] = tc_mk_p(ctx, "_", tc_mk_string(ctx), false);
        TcMemberDef m = tc_make_builtin_fn(ctx, "init", ps, 1, tc_mk_opt(ctx, self_ty), NULL, 0, false, false, false);
        m.kind = TC_MEM_INIT;
        m.is_failable_init = true;
        tc_typedef_add_member(ctx, td, m);

        /* Int(_: String, radix: Int) */
        if (tc_prim_is_int(pk)) {
            TcFuncParamInfo *rp = tc_alloc_params(ctx, 2);
            rp[0] = tc_mk_p(ctx, "_", tc_mk_string(ctx), false);
            rp[1] = tc_mk_p(ctx, "radix", tc_mk_int(ctx), true);
            TcMemberDef rm = tc_make_builtin_fn(ctx, "init", rp, 2, tc_mk_opt(ctx, self_ty), NULL, 0, false, false, false);
            rm.kind = TC_MEM_INIT;
            rm.is_failable_init = true;
            tc_typedef_add_member(ctx, td, rm);
        }
        /* The same from part of a string. */
        for (uint32_t count = 1; count <= (tc_prim_is_int(pk) ? 2u : 1u); ++count) {
            TcFuncParamInfo *part = tc_alloc_params(ctx, 2);
            part[0] = tc_mk_p(ctx, "_", tc_mk_prim(ctx, TC_PRIM_SUBSTRING), false);
            part[1] = tc_mk_p(ctx, "radix", tc_mk_int(ctx), true);
            TcMemberDef sliced = tc_make_builtin_fn(ctx, "init", part, count, tc_mk_opt(ctx, self_ty),
                                                    NULL, 0, false, false, false);
            sliced.kind = TC_MEM_INIT;
            sliced.is_failable_init = true;
            tc_typedef_add_member(ctx, td, sliced);
        }
        tc_typedef_add_member(ctx, td, tc_make_builtin_prop(ctx, "description", tc_mk_string(ctx), false));
        /* Static numeric bounds */
        TcMemberDef mx = tc_make_builtin_prop(ctx, "max", self_ty, false);
        mx.is_static = true;
        tc_typedef_add_member(ctx, td, mx);
        TcMemberDef mn = tc_make_builtin_prop(ctx, "min", self_ty, false);
        mn.is_static = true;
        tc_typedef_add_member(ctx, td, mn);
        if (tc_prim_is_float(pk)) {
            TcMemberDef z = tc_make_builtin_prop(ctx, "zero", self_ty, false);
            z.is_static = true;
            tc_typedef_add_member(ctx, td, z);
            TcMemberDef inf = tc_make_builtin_prop(ctx, "infinity", self_ty, false);
            inf.is_static = true;
            tc_typedef_add_member(ctx, td, inf);
            tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "rounded", NULL, 0, self_ty, NULL, 0, false, false, false));
        }
    }

    /* Bool */
    {
        TcTypeDef *td = &ctx->typedefs[tc_find_typedef_idx(ctx, sv_from_cstr("Bool"))];
        tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "toggle", NULL, 0, tc_mk_void(ctx), NULL, 0, false, true, false));
        tc_typedef_add_member(ctx, td, tc_make_builtin_prop(ctx, "description", tc_mk_string(ctx), false));
    }

    /* Substring */
    {
        uint32_t sid = tc_find_typedef_idx(ctx, sv_from_cstr("Substring"));
        if (sid != TC_NO_INDEX) {
            TcTypeDef *td = &ctx->typedefs[sid];
            /* The filter of a Substring makes a String. */
            add_sequence_transforms(ctx, td, tc_mk_prim(ctx, TC_PRIM_CHARACTER), tc_mk_string(ctx));
            tc_typedef_add_member(ctx, td, tc_make_builtin_prop(ctx, "count", tc_mk_int(ctx), false));
            tc_typedef_add_member(ctx, td, tc_make_builtin_prop(ctx, "isEmpty", tc_mk_bool(ctx), false));
            tc_typedef_add_member(ctx, td, tc_make_builtin_prop(ctx, "description", tc_mk_string(ctx), false));
            tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "uppercased", NULL, 0, tc_mk_string(ctx), NULL, 0, false, false, false));
            tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "lowercased", NULL, 0, tc_mk_string(ctx), NULL, 0, false, false, false));
            tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "sorted", NULL, 0, tc_mk_array(ctx, tc_mk_prim(ctx, TC_PRIM_CHARACTER)), NULL, 0, false, false, false));
        }
    }

    /* String */
    {
        TcTypeDef *td = &ctx->typedefs[tc_find_typedef_idx(ctx, sv_from_cstr("String"))];
        add_sequence_transforms(ctx, td, tc_mk_prim(ctx, TC_PRIM_CHARACTER), tc_mk_string(ctx));
        tc_typedef_add_member(ctx, td, tc_make_builtin_prop(ctx, "count", tc_mk_int(ctx), false));
        tc_typedef_add_member(ctx, td, tc_make_builtin_prop(ctx, "isEmpty", tc_mk_bool(ctx), false));
        /* The library declares a view with positions of its own. */
        if (!ctx->opts.sdk_v2)
            tc_typedef_add_member(ctx, td, tc_make_builtin_prop(ctx, "utf8", tc_mk_array(ctx, tc_mk_prim(ctx, TC_PRIM_UINT8)), true));
        tc_typedef_add_member(ctx, td, tc_make_builtin_prop(ctx, "description", tc_mk_string(ctx), false));
        tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "uppercased", NULL, 0, tc_mk_string(ctx), NULL, 0, false, false, false));
        tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "lowercased", NULL, 0, tc_mk_string(ctx), NULL, 0, false, false, false));
        tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "sorted", NULL, 0, tc_mk_array(ctx, tc_mk_prim(ctx, TC_PRIM_CHARACTER)), NULL, 0, false, false, false));
        {
            TcFuncParamInfo *ps = tc_alloc_params(ctx, 1);
            ps[0] = tc_mk_p(ctx, "_", tc_mk_string(ctx), false);
            tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "hasPrefix", ps, 1, tc_mk_bool(ctx), NULL, 0, false, false, false));
            tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "hasSuffix", ps, 1, tc_mk_bool(ctx), NULL, 0, false, false, false));
            tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "contains", ps, 1, tc_mk_bool(ctx), NULL, 0, false, false, false));
            tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "append", ps, 1, tc_mk_void(ctx), NULL, 0, false, true, false));
        }
        {
            TcFuncParamInfo *ps = tc_alloc_params(ctx, 1);
            ps[0] = tc_mk_p(ctx, "separator", tc_mk_prim(ctx, TC_PRIM_CHARACTER), false);
            tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "split", ps, 1, tc_mk_array(ctx, tc_mk_prim(ctx, TC_PRIM_SUBSTRING)), NULL, 0, false, false, false));
        }
        {
            TcGenParamInfo *gt = alloc_one_gen(ctx, "T");
            TcFuncParamInfo *ps = tc_alloc_params(ctx, 1);
            ps[0] = tc_mk_p(ctx, "_", tc_mk_gen(ctx, gt->name, gt->id), false);
            TcMemberDef m = tc_make_builtin_fn(ctx, "init", ps, 1, tc_mk_string(ctx), gt, 1, false, false, false);
            m.kind = TC_MEM_INIT;
            tc_typedef_add_member(ctx, td, m);
        }
        {
            TcMemberDef m = tc_make_builtin_fn(ctx, "init", NULL, 0, tc_mk_string(ctx), NULL, 0, false, false, false);
            m.kind = TC_MEM_INIT;
            tc_typedef_add_member(ctx, td, m);
        }
    }

    /* Array<Element> */
    {
        uint32_t idx = tc_add_typedef(ctx, sv_from_cstr("Swift"), sv_from_cstr("Array"), TC_NOM_STRUCT);
        TcTypeDef *td = &ctx->typedefs[idx];
        td->is_builtin = true;
        td->gen_params = alloc_one_gen(ctx, "Element");
        td->gen_param_count = 1;
        TcType *elem = tc_mk_gen(ctx, td->gen_params[0].name, td->gen_params[0].id);
        TcType *arr_e = tc_mk_array(ctx, elem);
        TcType *slice = tc_iteration_type(ctx, "ArraySlice", elem);

        tc_typedef_add_member(ctx, td, tc_make_builtin_prop(ctx, "count", tc_mk_int(ctx), false));
        tc_typedef_add_member(ctx, td, tc_make_builtin_prop(ctx, "isEmpty", tc_mk_bool(ctx), false));
        tc_typedef_add_member(ctx, td, tc_make_builtin_prop(ctx, "first", tc_mk_opt(ctx, elem), false));
        tc_typedef_add_member(ctx, td, tc_make_builtin_prop(ctx, "last", tc_mk_opt(ctx, elem), false));
        tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "removeLast", NULL, 0, elem, NULL, 0, false, true, false));
        tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "removeFirst", NULL, 0, elem, NULL, 0, false, true, false));
        tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "removeAll", NULL, 0, tc_mk_void(ctx), NULL, 0, false, true, false));
        if (!ctx->opts.sdk_v2) tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "reversed", NULL, 0, arr_e, NULL, 0, false, false, false));
        tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "sorted", NULL, 0, arr_e, NULL, 0, false, false, false));
        tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "sort", NULL, 0, tc_mk_void(ctx), NULL, 0, false, true, false));
        tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "min", NULL, 0, tc_mk_opt(ctx, elem), NULL, 0, false, false, false));
        tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "max", NULL, 0, tc_mk_opt(ctx, elem), NULL, 0, false, false, false));
        {
            TcFuncParam cmp_fps[2] = { { .type = elem },
                                       { .type = elem } };
            TcFuncParamInfo *cp = tc_alloc_params(ctx, 1);
            cp[0] = tc_mk_p(ctx, "by", tc_mk_func(ctx, cmp_fps, 2, tc_mk_bool(ctx), true, false), false);
            tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "sort", cp, 1, tc_mk_void(ctx), NULL, 0, false, true, false));
            tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "min", cp, 1, tc_mk_opt(ctx, elem), NULL, 0, false, false, false));
            tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "max", cp, 1, tc_mk_opt(ctx, elem), NULL, 0, false, false, false));
        }
        {
            TcFuncParamInfo *of_p = tc_alloc_params(ctx, 1);
            of_p[0] = tc_mk_p(ctx, "of", elem, false);
            tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "firstIndex", of_p, 1, tc_mk_opt(ctx, tc_mk_int(ctx)), NULL, 0, false, false, false));
            tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "lastIndex", of_p, 1, tc_mk_opt(ctx, tc_mk_int(ctx)), NULL, 0, false, false, false));
        }

        {
            TcFuncParamInfo *ps = tc_alloc_params(ctx, 1);
            ps[0] = tc_mk_p(ctx, "_", elem, false);
            tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "append", ps, 1, tc_mk_void(ctx), NULL, 0, false, true, false));
            tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "contains", ps, 1, tc_mk_bool(ctx), NULL, 0, false, false, false));
        }
        {
            TcFuncParamInfo *ps = tc_alloc_params(ctx, 1);
            ps[0] = tc_mk_p(ctx, "contentsOf", arr_e, false);
            tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "append", ps, 1, tc_mk_void(ctx), NULL, 0, false, true, false));
        }
        {
            TcFuncParamInfo *ps = tc_alloc_params(ctx, 1);
            ps[0] = tc_mk_p(ctx, "at", tc_mk_int(ctx), false);
            tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "remove", ps, 1, elem, NULL, 0, false, true, false));
        }
        {
            TcFuncParamInfo *ps = tc_alloc_params(ctx, 2);
            ps[0] = tc_mk_p(ctx, "_", elem, false);
            ps[1] = tc_mk_p(ctx, "at", tc_mk_int(ctx), false);
            tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "insert", ps, 2, tc_mk_void(ctx), NULL, 0, false, true, false));
        }
        if (!ctx->opts.sdk_v2) {
            /* The library declares them for slices, which the table knows. */
            TcFuncParamInfo *ps = tc_alloc_params(ctx, 1);
            ps[0] = tc_mk_p(ctx, "_", tc_mk_int(ctx), false);
            tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "prefix", ps, 1, slice, NULL, 0, false, false, false));
            tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "suffix", ps, 1, slice, NULL, 0, false, false, false));
            TcFuncParamInfo *dp = tc_alloc_params(ctx, 1);
            dp[0] = tc_mk_p(ctx, "_", tc_mk_int(ctx), true);
            tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "dropFirst", dp, 1, slice, NULL, 0, false, false, false));
            tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "dropLast", dp, 1, slice, NULL, 0, false, false, false));
            /* Any sequence can also give these as an array, which is taken where the context asks. */
            TcMemberDef ends[2] = {tc_make_builtin_fn(ctx, "suffix", ps, 1, arr_e, NULL, 0, false, false, false),
                                   tc_make_builtin_fn(ctx, "dropLast", dp, 1, arr_e, NULL, 0, false, false, false)};
            for (uint32_t i = 0; i < 2; ++i) {
                ends[i].is_disfavored = true;
                tc_typedef_add_member(ctx, td, ends[i]);
            }
        }
        {
            TcFuncParamInfo *ps = tc_alloc_params(ctx, 1);
            ps[0] = tc_mk_p(ctx, "separator", tc_mk_string(ctx), true);
            TcMemberDef text = tc_make_builtin_fn(ctx, "joined", ps, 1, tc_mk_string(ctx), NULL, 0, false, false, false);
            text.extension_where = element_where(ctx, "StringProtocol");
            tc_typedef_add_member(ctx, td, text);
            /* An array of sequences has another one. Its result is a type of the library. */
            TcMemberDef flat = tc_make_builtin_fn(ctx, "joined", NULL, 0, tc_mk_error(ctx), NULL, 0, false, false, false);
            flat.extension_where = element_where(ctx, "Sequence");
            flat.is_disfavored = true;
            if (!ctx->opts.sdk_v2) tc_typedef_add_member(ctx, td, flat);
        }
        add_sequence_transforms(ctx, td, elem, arr_e);
        {
            TcFuncParam fp = { .type = elem };
            TcFuncParamInfo *ps = tc_alloc_params(ctx, 1);
            ps[0] = tc_mk_p(ctx, "where", tc_mk_func(ctx, &fp, 1, tc_mk_bool(ctx), true, false), false);
            tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "first", ps, 1, tc_mk_opt(ctx, elem), NULL, 0, false, false, false));
            tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "contains", ps, 1, tc_mk_bool(ctx), NULL, 0, false, false, false));
            tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "last", ps, 1, tc_mk_opt(ctx, elem), NULL, 0, false, false, false));
            tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "firstIndex", ps, 1, tc_mk_opt(ctx, tc_mk_int(ctx)), NULL, 0, false, false, false));
            tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "lastIndex", ps, 1, tc_mk_opt(ctx, tc_mk_int(ctx)), NULL, 0, false, false, false));
            tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "removeAll", ps, 1, tc_mk_void(ctx), NULL, 0, false, true, false));
        }
        /* enumerated() -> [(offset: Int, element: Element)] */
        {
            TcTupleElem te[2] = { { sv_from_cstr("offset"), tc_mk_int(ctx) }, { sv_from_cstr("element"), elem } };
            if (!ctx->opts.sdk_v2) tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "enumerated", NULL, 0, tc_mk_array(ctx, tc_mk_tuple(ctx, te, 2)), NULL, 0, false, false, false));
        }
        /* Array.init(), Array.init(repeating:count:) */
        {
            TcMemberDef m = tc_make_builtin_fn(ctx, "init", NULL, 0, arr_e, NULL, 0, false, false, false);
            m.kind = TC_MEM_INIT;
            tc_typedef_add_member(ctx, td, m);
            TcFuncParamInfo *ps = tc_alloc_params(ctx, 2);
            ps[0] = tc_mk_p(ctx, "repeating", elem, false);
            ps[1] = tc_mk_p(ctx, "count", tc_mk_int(ctx), false);
            TcMemberDef m2 = tc_make_builtin_fn(ctx, "init", ps, 2, arr_e, NULL, 0, false, false, false);
            m2.kind = TC_MEM_INIT;
            tc_typedef_add_member(ctx, td, m2);
        }
    }

    /* Dictionary<Key, Value> */
    {
        uint32_t idx = tc_add_typedef(ctx, sv_from_cstr("Swift"), sv_from_cstr("Dictionary"), TC_NOM_STRUCT);
        TcTypeDef *td = &ctx->typedefs[idx];
        td->is_builtin = true;
        td->gen_params = ARENA_ALLOC_N(&ctx->arena, TcGenParamInfo, 2);
        td->gen_param_count = 2;
        td->gen_params[0] = (TcGenParamInfo){ .name = sv_from_cstr("Key"), .id = ctx->next_gen_id++ };
        td->gen_params[1] = (TcGenParamInfo){ .name = sv_from_cstr("Value"), .id = ctx->next_gen_id++ };
        TcType *k = tc_mk_gen(ctx, td->gen_params[0].name, td->gen_params[0].id);
        TcType *v = tc_mk_gen(ctx, td->gen_params[1].name, td->gen_params[1].id);
        TcTupleElem kv[2] = { { sv_from_cstr("key"), k }, { sv_from_cstr("value"), v } };
        TcType *kv_tup = tc_mk_tuple(ctx, kv, 2);

        tc_typedef_add_member(ctx, td, tc_make_builtin_prop(ctx, "count", tc_mk_int(ctx), false));
        tc_typedef_add_member(ctx, td, tc_make_builtin_prop(ctx, "isEmpty", tc_mk_bool(ctx), false));
        tc_typedef_add_member(ctx, td, tc_make_builtin_prop(ctx, "keys", tc_mk_array(ctx, k), false));
        tc_typedef_add_member(ctx, td, tc_make_builtin_prop(ctx, "values", tc_mk_array(ctx, v), true));
        tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "removeAll", NULL, 0, tc_mk_void(ctx), NULL, 0, false, true, false));
        {
            TcFuncParamInfo *ps = tc_alloc_params(ctx, 1);
            ps[0] = tc_mk_p(ctx, "forKey", k, false);
            tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "removeValue", ps, 1, tc_mk_opt(ctx, v), NULL, 0, false, true, false));
        }
        {
            TcFuncParamInfo *ps = tc_alloc_params(ctx, 2);
            ps[0] = tc_mk_p(ctx, "_", v, false);
            ps[1] = tc_mk_p(ctx, "forKey", k, false);
            tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "updateValue", ps, 2, tc_mk_opt(ctx, v), NULL, 0, false, true, false));
        }
        {
            TcFuncParam fps[2] = { { .type = v }, { .type = v } };
            TcType *comb_ty = tc_mk_func(ctx, fps, 2, v, true, false);
            TcFuncParamInfo *ps = tc_alloc_params(ctx, 2);
            ps[0] = tc_mk_p(ctx, "_", tc_mk_dict(ctx, k, v), false);
            ps[1] = tc_mk_p(ctx, "uniquingKeysWith", comb_ty, false);
            tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "merging", ps, 2, tc_mk_dict(ctx, k, v), NULL, 0, false, false, false));
            TcFuncParamInfo *mps = tc_alloc_params(ctx, 2);
            mps[0] = tc_mk_p(ctx, "_", tc_mk_dict(ctx, k, v), false);
            mps[1] = tc_mk_p(ctx, "uniquingKeysWith", comb_ty, false);
            tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "merge", mps, 2, tc_mk_void(ctx), NULL, 0, false, true, false));
        }
        {
            TcMemberDef m = tc_make_builtin_fn(ctx, "init", NULL, 0, tc_mk_dict(ctx, k, v), NULL, 0, false, false, false);
            m.kind = TC_MEM_INIT;
            tc_typedef_add_member(ctx, td, m);
        }
        add_sequence_transforms(ctx, td, kv_tup, tc_mk_dict(ctx, k, v));
        {
            TcGenParamInfo *gt = alloc_one_gen(ctx, "T");
            TcType *t_ty = tc_mk_gen(ctx, gt->name, gt->id);
            TcFuncParam fp = { .type = v };
            TcFuncParamInfo *ps = tc_alloc_params(ctx, 1);
            ps[0] = tc_mk_p(ctx, "_", tc_mk_func(ctx, &fp, 1, t_ty, true, false), false);
            tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "mapValues", ps, 1, tc_mk_dict(ctx, k, t_ty), gt, 1, false, false, false));
        }
        {
            TcGenParamInfo *gt = alloc_one_gen(ctx, "T");
            TcType *t_ty = tc_mk_gen(ctx, gt->name, gt->id);
            TcFuncParam fp = { .type = v };
            TcFuncParamInfo *ps = tc_alloc_params(ctx, 1);
            ps[0] = tc_mk_p(ctx, "_", tc_mk_func(ctx, &fp, 1, tc_mk_opt(ctx, t_ty), true, false), false);
            tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "compactMapValues", ps, 1, tc_mk_dict(ctx, k, t_ty), gt, 1, false, false, false));
        }
    }

    /* Set<Element> */
    {
        uint32_t idx = tc_add_typedef(ctx, sv_from_cstr("Swift"), sv_from_cstr("Set"), TC_NOM_STRUCT);
        TcTypeDef *td = &ctx->typedefs[idx];
        td->is_builtin = true;
        td->gen_params = alloc_one_gen(ctx, "Element");
        td->gen_param_count = 1;
        TcType *elem = tc_mk_gen(ctx, td->gen_params[0].name, td->gen_params[0].id);
        TcType *set_e = tc_mk_set(ctx, elem);
        TcType *arr_e = tc_mk_array(ctx, elem);
        add_sequence_transforms(ctx, td, elem, set_e);
        tc_typedef_add_member(ctx, td, tc_make_builtin_prop(ctx, "count", tc_mk_int(ctx), false));
        tc_typedef_add_member(ctx, td, tc_make_builtin_prop(ctx, "isEmpty", tc_mk_bool(ctx), false));
        tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "sorted", NULL, 0, arr_e, NULL, 0, false, false, false));
        TcFuncParamInfo *ps = tc_alloc_params(ctx, 1);
        ps[0] = tc_mk_p(ctx, "_", elem, false);
        TcTupleElem ins_te[2] = {
            { sv_from_cstr("inserted"), tc_mk_bool(ctx) },
            { sv_from_cstr("memberAfterInsert"), elem },
        };
        tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "insert", ps, 1, tc_mk_tuple(ctx, ins_te, 2), NULL, 0, false, true, false));
        tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "remove", ps, 1, tc_mk_opt(ctx, elem), NULL, 0, false, true, false));
        tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "contains", ps, 1, tc_mk_bool(ctx), NULL, 0, false, false, false));
        tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "removeAll", NULL, 0, tc_mk_void(ctx), NULL, 0, false, true, false));
        /* Set algebra: union, intersection, subtracting, symmetricDifference, isSubset, isSuperset, isDisjoint */
        {
            const char *alg_fns[] = { "union", "intersection", "subtracting", "symmetricDifference" };
            for (size_t i = 0; i < sizeof(alg_fns) / sizeof(alg_fns[0]); i++) {
                TcFuncParamInfo *sps = tc_alloc_params(ctx, 1);
                sps[0] = tc_mk_p(ctx, "_", set_e, false);
                tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, alg_fns[i], sps, 1, set_e, NULL, 0, false, false, false));
                TcFuncParamInfo *aps = tc_alloc_params(ctx, 1);
                aps[0] = tc_mk_p(ctx, "_", arr_e, false);
                TcMemberDef am = tc_make_builtin_fn(ctx, alg_fns[i], aps, 1, set_e, NULL, 0, false, false, false);
                am.is_disfavored = true;
                tc_typedef_add_member(ctx, td, am);
            }
            const char *mut_fns[] = { "formUnion", "formIntersection", "subtract" };
            for (size_t i = 0; i < sizeof(mut_fns) / sizeof(mut_fns[0]); i++) {
                TcFuncParamInfo *sps = tc_alloc_params(ctx, 1);
                sps[0] = tc_mk_p(ctx, "_", set_e, false);
                tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, mut_fns[i], sps, 1, tc_mk_void(ctx), NULL, 0, false, true, false));
                TcFuncParamInfo *aps = tc_alloc_params(ctx, 1);
                aps[0] = tc_mk_p(ctx, "_", arr_e, false);
                TcMemberDef am = tc_make_builtin_fn(ctx, mut_fns[i], aps, 1, tc_mk_void(ctx), NULL, 0, false, true, false);
                am.is_disfavored = true;
                tc_typedef_add_member(ctx, td, am);
            }
            TcFuncParamInfo *sub_s = tc_alloc_params(ctx, 1);
            sub_s[0] = tc_mk_p(ctx, "of", set_e, false);
            tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "isSubset", sub_s, 1, tc_mk_bool(ctx), NULL, 0, false, false, false));
            tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "isSuperset", sub_s, 1, tc_mk_bool(ctx), NULL, 0, false, false, false));
            TcFuncParamInfo *sub_a = tc_alloc_params(ctx, 1);
            sub_a[0] = tc_mk_p(ctx, "of", arr_e, false);
            TcMemberDef sa1 = tc_make_builtin_fn(ctx, "isSubset", sub_a, 1, tc_mk_bool(ctx), NULL, 0, false, false, false);
            sa1.is_disfavored = true;
            tc_typedef_add_member(ctx, td, sa1);
            TcMemberDef sa2 = tc_make_builtin_fn(ctx, "isSuperset", sub_a, 1, tc_mk_bool(ctx), NULL, 0, false, false, false);
            sa2.is_disfavored = true;
            tc_typedef_add_member(ctx, td, sa2);
            TcFuncParamInfo *dis_s = tc_alloc_params(ctx, 1);
            dis_s[0] = tc_mk_p(ctx, "with", set_e, false);
            tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "isDisjoint", dis_s, 1, tc_mk_bool(ctx), NULL, 0, false, false, false));
            TcFuncParamInfo *dis_a = tc_alloc_params(ctx, 1);
            dis_a[0] = tc_mk_p(ctx, "with", arr_e, false);
            TcMemberDef da = tc_make_builtin_fn(ctx, "isDisjoint", dis_a, 1, tc_mk_bool(ctx), NULL, 0, false, false, false);
            da.is_disfavored = true;
            tc_typedef_add_member(ctx, td, da);
        }
        TcMemberDef m = tc_make_builtin_fn(ctx, "init", NULL, 0, set_e, NULL, 0, false, false, false);
        m.kind = TC_MEM_INIT;
        tc_typedef_add_member(ctx, td, m);
        {
            TcFuncParamInfo *ips = tc_alloc_params(ctx, 1);
            ips[0] = tc_mk_p(ctx, "_", arr_e, false);
            TcMemberDef m2 = tc_make_builtin_fn(ctx, "init", ips, 1, set_e, NULL, 0, false, false, false);
            m2.kind = TC_MEM_INIT;
            tc_typedef_add_member(ctx, td, m2);
        }
    }

    /* Optional<Wrapped> */
    {
        uint32_t idx = tc_add_typedef(ctx, sv_from_cstr("Swift"), sv_from_cstr("Optional"), TC_NOM_ENUM);
        TcTypeDef *td = &ctx->typedefs[idx];
        td->is_builtin = true;
        td->gen_params = alloc_one_gen(ctx, "Wrapped");
        td->gen_param_count = 1;
        TcType *w = tc_mk_gen(ctx, td->gen_params[0].name, td->gen_params[0].id);
        {
            TcMemberDef c = {0};
            c.name = sv_from_cstr("none");
            c.kind = TC_MEM_CASE;
            c.is_static = true;
            c.type = tc_mk_opt(ctx, w);
            c.ret_type = tc_mk_opt(ctx, w);
            tc_typedef_add_member(ctx, td, c);
        }
        {
            TcMemberDef c = {0};
            c.name = sv_from_cstr("some");
            c.kind = TC_MEM_CASE;
            c.is_static = true;
            c.params = tc_alloc_params(ctx, 1);
            c.params[0] = tc_mk_p(ctx, "_", w, false);
            c.param_count = 1;
            c.ret_type = tc_mk_opt(ctx, w);
            tc_typedef_add_member(ctx, td, c);
        }
        {
            TcFuncParamInfo *ps = tc_alloc_params(ctx, 1);
            ps[0] = tc_mk_p(ctx, "_", w, false);
            TcMemberDef m = tc_make_builtin_fn(ctx, "init", ps, 1, tc_mk_opt(ctx, w), NULL, 0, false, false, false);
            m.kind = TC_MEM_INIT;
            tc_typedef_add_member(ctx, td, m);
        }
        {
            TcGenParamInfo *gu = alloc_one_gen(ctx, "U");
            TcType *u = tc_mk_gen(ctx, gu->name, gu->id);
            TcFuncParam fp = { .type = w };
            TcFuncParamInfo *ps = tc_alloc_params(ctx, 1);
            ps[0] = tc_mk_p(ctx, "_", tc_mk_func(ctx, &fp, 1, u, true, false), false);
            tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "map", ps, 1, tc_mk_opt(ctx, u), gu, 1, false, false, false));

            TcFuncParamInfo *ps2 = tc_alloc_params(ctx, 1);
            ps2[0] = tc_mk_p(ctx, "_", tc_mk_func(ctx, &fp, 1, tc_mk_opt(ctx, u), true, false), false);
            tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "flatMap", ps2, 1, tc_mk_opt(ctx, u), gu, 1, false, false, false));
        }
    }

    /* Result<Success, Failure> */
    {
        uint32_t idx = tc_add_typedef(ctx, sv_from_cstr("Swift"), sv_from_cstr("Result"), TC_NOM_ENUM);
        TcTypeDef *td = &ctx->typedefs[idx];
        td->is_builtin = true;
        td->gen_params = ARENA_ALLOC_N(&ctx->arena, TcGenParamInfo, 2);
        td->gen_param_count = 2;
        td->gen_params[0] = (TcGenParamInfo){ .name = sv_from_cstr("Success"), .id = ctx->next_gen_id++ };
        td->gen_params[1] = (TcGenParamInfo){ .name = sv_from_cstr("Failure"), .id = ctx->next_gen_id++ };
        TcType *ok = tc_mk_gen(ctx, td->gen_params[0].name, td->gen_params[0].id);
        TcType *err = tc_mk_gen(ctx, td->gen_params[1].name, td->gen_params[1].id);
        TcType *gargs[2] = { ok, err };
        TcType *res_ty = tc_mk_nominal(ctx, sv_from_cstr("Swift"), sv_from_cstr("Result"), gargs, 2, idx);
        {
            TcMemberDef c = {0};
            c.name = sv_from_cstr("success");
            c.kind = TC_MEM_CASE;
            c.is_static = true;
            c.params = tc_alloc_params(ctx, 1);
            c.params[0] = tc_mk_p(ctx, "_", ok, false);
            c.param_count = 1;
            c.ret_type = res_ty;
            tc_typedef_add_member(ctx, td, c);
        }
        {
            TcMemberDef c = {0};
            c.name = sv_from_cstr("failure");
            c.kind = TC_MEM_CASE;
            c.is_static = true;
            c.params = tc_alloc_params(ctx, 1);
            c.params[0] = tc_mk_p(ctx, "_", err, false);
            c.param_count = 1;
            c.ret_type = res_ty;
            tc_typedef_add_member(ctx, td, c);
        }
        {
            TcMemberDef get = tc_make_builtin_fn(ctx, "get", NULL, 0, ok, NULL, 0, false, false, true);
            get.thrown = err;
            tc_typedef_add_member(ctx, td, get);
        }
        /* map<NewSuccess>(_ transform: (Success) -> NewSuccess) -> Result<NewSuccess, Failure> */
        {
            TcGenParamInfo *gn = alloc_one_gen(ctx, "NewSuccess");
            TcType *ns = tc_mk_gen(ctx, gn->name, gn->id);
            TcType *new_args[2] = { ns, err };
            TcType *new_res = tc_mk_nominal(ctx, sv_from_cstr("Swift"), sv_from_cstr("Result"), new_args, 2, idx);
            TcFuncParam fp = { .type = ok };
            TcFuncParamInfo *ps = tc_alloc_params(ctx, 1);
            ps[0] = tc_mk_p(ctx, "_", tc_mk_func(ctx, &fp, 1, ns, false, false), false);
            tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "map", ps, 1, new_res, gn, 1, false, false, false));
        }
        /* flatMap<NewSuccess>(_ transform: (Success) -> Result<NewSuccess, Failure>) -> Result<NewSuccess, Failure> */
        {
            TcGenParamInfo *gn = alloc_one_gen(ctx, "NewSuccess");
            TcType *ns = tc_mk_gen(ctx, gn->name, gn->id);
            TcType *new_args[2] = { ns, err };
            TcType *new_res = tc_mk_nominal(ctx, sv_from_cstr("Swift"), sv_from_cstr("Result"), new_args, 2, idx);
            TcFuncParam fp = { .type = ok };
            TcFuncParamInfo *ps = tc_alloc_params(ctx, 1);
            ps[0] = tc_mk_p(ctx, "_", tc_mk_func(ctx, &fp, 1, new_res, false, false), false);
            tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "flatMap", ps, 1, new_res, gn, 1, false, false, false));
        }
        /* mapError<NewFailure>(_ transform: (Failure) -> NewFailure) -> Result<Success, NewFailure> */
        {
            TcGenParamInfo *gn = alloc_one_gen(ctx, "NewFailure");
            TcType *nf = tc_mk_gen(ctx, gn->name, gn->id);
            TcType *new_args[2] = { ok, nf };
            TcType *new_res = tc_mk_nominal(ctx, sv_from_cstr("Swift"), sv_from_cstr("Result"), new_args, 2, idx);
            TcFuncParam fp = { .type = err };
            TcFuncParamInfo *ps = tc_alloc_params(ctx, 1);
            ps[0] = tc_mk_p(ctx, "_", tc_mk_func(ctx, &fp, 1, nf, false, false), false);
            tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "mapError", ps, 1, new_res, gn, 1, false, false, false));
        }
        /* flatMapError<NewFailure>(_ transform: (Failure) -> Result<Success, NewFailure>) -> Result<Success, NewFailure> */
        {
            TcGenParamInfo *gn = alloc_one_gen(ctx, "NewFailure");
            TcType *nf = tc_mk_gen(ctx, gn->name, gn->id);
            TcType *new_args[2] = { ok, nf };
            TcType *new_res = tc_mk_nominal(ctx, sv_from_cstr("Swift"), sv_from_cstr("Result"), new_args, 2, idx);
            TcFuncParam fp = { .type = err };
            TcFuncParamInfo *ps = tc_alloc_params(ctx, 1);
            ps[0] = tc_mk_p(ctx, "_", tc_mk_func(ctx, &fp, 1, new_res, false, false), false);
            tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "flatMapError", ps, 1, new_res, gn, 1, false, false, false));
        }
    }

    /* Range<Bound>, ClosedRange<Bound> */
    const char *ranges[] = { "Range", "ClosedRange" };
    for (size_t i = 0; i < 2; i++) {
        uint32_t idx = tc_add_typedef(ctx, sv_from_cstr("Swift"), sv_from_cstr(ranges[i]), TC_NOM_STRUCT);
        TcTypeDef *td = &ctx->typedefs[idx];
        td->is_builtin = true;
        td->gen_params = alloc_one_gen(ctx, "Bound");
        td->gen_param_count = 1;
        TcType *b = tc_mk_gen(ctx, td->gen_params[0].name, td->gen_params[0].id);
        tc_typedef_add_member(ctx, td, tc_make_builtin_prop(ctx, "lowerBound", b, false));
        tc_typedef_add_member(ctx, td, tc_make_builtin_prop(ctx, "upperBound", b, false));
        tc_typedef_add_member(ctx, td, tc_make_builtin_prop(ctx, "isEmpty", tc_mk_bool(ctx), false));
        tc_typedef_add_member(ctx, td, tc_make_builtin_prop(ctx, "count", tc_mk_int(ctx), false));
        tc_typedef_add_member(ctx, td, tc_make_builtin_prop(ctx, "first", tc_mk_opt(ctx, b), false));
        tc_typedef_add_member(ctx, td, tc_make_builtin_prop(ctx, "last", tc_mk_opt(ctx, b), false));
        add_sequence_transforms(ctx, td, b, tc_mk_array(ctx, b));
        TcFuncParamInfo *ps = tc_alloc_params(ctx, 1);
        ps[0] = tc_mk_p(ctx, "_", b, false);
        tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "contains", ps, 1, tc_mk_bool(ctx), NULL, 0, false, false, false));
    }

    const char *partial[] = { "PartialRangeFrom", "PartialRangeThrough", "PartialRangeUpTo" };
    for (size_t i = 0; i < 3; i++) {
        uint32_t idx = tc_add_typedef(ctx, sv_from_cstr("Swift"), sv_from_cstr(partial[i]), TC_NOM_STRUCT);
        TcTypeDef *td = &ctx->typedefs[idx];
        td->is_builtin = true;
        td->gen_params = alloc_one_gen(ctx, "Bound");
        td->gen_param_count = 1;
        TcType *b = tc_mk_gen(ctx, td->gen_params[0].name, td->gen_params[0].id);
        tc_typedef_add_member(ctx, td, tc_make_builtin_prop(ctx, i ? "upperBound" : "lowerBound", b, false));
        TcFuncParamInfo *ps = tc_alloc_params(ctx, 1);
        ps[0] = tc_mk_p(ctx, "_", b, false);
        tc_typedef_add_member(ctx, td, tc_make_builtin_fn(ctx, "contains", ps, 1, tc_mk_bool(ctx), NULL, 0, false, false, false));
    }

    init_iteration_functions(ctx);

    /* KeyPath class hierarchy: AnyKeyPath <- PartialKeyPath<Root> <- KeyPath<Root, Value>
       <- WritableKeyPath<Root, Value> <- ReferenceWritableKeyPath<Root, Value> */
    {
        uint32_t akp = tc_add_typedef(ctx, sv_from_cstr("Swift"), sv_from_cstr("AnyKeyPath"), TC_NOM_CLASS);
        ctx->typedefs[akp].is_builtin = true;
        ctx->typedefs[akp].inherits = ARENA_ALLOC_N(&ctx->arena, StrView, 1);
        ctx->typedefs[akp].inherits[0] = sv_from_cstr("Hashable");
        ctx->typedefs[akp].inherit_count = 1;

        uint32_t pkp = tc_add_typedef(ctx, sv_from_cstr("Swift"), sv_from_cstr("PartialKeyPath"), TC_NOM_CLASS);
        ctx->typedefs[pkp].is_builtin = true;
        ctx->typedefs[pkp].gen_params = alloc_one_gen(ctx, "Root");
        ctx->typedefs[pkp].gen_param_count = 1;
        ctx->typedefs[pkp].inherits = ARENA_ALLOC_N(&ctx->arena, StrView, 1);
        ctx->typedefs[pkp].inherits[0] = sv_from_cstr("AnyKeyPath");
        ctx->typedefs[pkp].inherit_count = 1;

        const char *kp2_names[] = { "KeyPath", "WritableKeyPath", "ReferenceWritableKeyPath" };
        const char *kp2_supers[] = { "PartialKeyPath", "KeyPath", "WritableKeyPath" };
        for (size_t i = 0; i < 3; i++) {
            uint32_t idx = tc_add_typedef(ctx, sv_from_cstr("Swift"), sv_from_cstr(kp2_names[i]), TC_NOM_CLASS);
            ctx->typedefs[idx].is_builtin = true;
            ctx->typedefs[idx].gen_params = ARENA_ALLOC_N(&ctx->arena, TcGenParamInfo, 2);
            ctx->typedefs[idx].gen_param_count = 2;
            ctx->typedefs[idx].gen_params[0] = (TcGenParamInfo){ .name = sv_from_cstr("Root"), .id = ctx->next_gen_id++ };
            ctx->typedefs[idx].gen_params[1] = (TcGenParamInfo){ .name = sv_from_cstr("Value"), .id = ctx->next_gen_id++ };
            ctx->typedefs[idx].inherits = ARENA_ALLOC_N(&ctx->arena, StrView, 1);
            ctx->typedefs[idx].inherits[0] = sv_from_cstr(kp2_supers[i]);
            ctx->typedefs[idx].inherit_count = 1;
        }
    }

    init_core_functions(ctx);

    init_builtin_geom_structs(ctx);

    for (uint32_t i = 0; i < ctx->typedef_count; ++i) {
        const TcTypeDef *td = &ctx->typedefs[i];
        tc_place_gens(ctx, NULL, 0, td->gen_params, td->gen_param_count);
        for (uint32_t j = 0; j < td->member_count; ++j)
            tc_place_gens(ctx, td->gen_params, td->gen_param_count, td->members[j].gen_params, td->members[j].gen_param_count);
    }
    for (const TcSymbol *sym = ctx->global_scope.syms; sym; sym = sym->next)
        tc_place_gens(ctx, NULL, 0, sym->gen_params, sym->gen_param_count);
}
