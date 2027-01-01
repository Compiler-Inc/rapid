/*
 * typecheck_built.c: bodies with a result builder. TcOptions.build makes ordinary statements of the written ones, with
 * the calls of the builder in them and a `return` at the end. Those statements are checked in place of the written body,
 * once for each overload that is tried, and tc_built_body hands them out. Expressions stay the ones of the source.
 *
 * Two forms in them cannot be written. `let $__b` without type and value gets ONE type from all assignments to it, in
 * the order in which they stand: buildEither(first:) leaves the part of the other branch open, and that one fills it in.
 * A `$__b` of type [_] gets its element from `append`.
 */
#include "typecheck_internal.h"

#define NOT_KNOWN (TC_NO_INDEX - 1u)

/* One written body with one builder. */
struct TcBuiltBody {
    const void *key;               /* see tc_body_key */
    uint32_t builder;              /* entry of its type; TC_NO_INDEX: an explicit return turns the builder off,
                                      NOT_KNOWN: which one it is could not be found out */
    const AstStmt *tree;           /* STMT_DO, or NULL: `why` */
    const char *why;
    AstExpr **names;               /* where the tree names the builder */
    uint32_t name_count, name_cap;
    bool kept;                     /* the one that was checked last, and not on trial */
    struct TcBuiltBody *next;
};

/* A short subscript has no accessor in the source tree. Each pass can give
 * it a temporary getter, but all of them share the declaration itself. */
const void *tc_body_owner(const AstDecl *decl, const AstAccessor *accessor) {
    if (decl && decl->kind == DECL_SUBSCRIPT && !decl->as.func_decl.accessor_count) return decl;
    return accessor ? (const void *)accessor : decl;
}

/* A body without statements has no array of its own. */
const void *tc_body_key(AstStmt *const *body, uint32_t count, const void *owner) {
    return count ? (const void *)body : owner;
}

static uint32_t bucket_of(const TcContext *ctx, const void *key) {
    uint64_t h = (uint64_t)(uintptr_t)key * 0x9E3779B97F4A7C15ull;
    return (uint32_t)(h >> 32) & (ctx->built_cap - 1u);
}

static struct TcBuiltBody *first_of(const TcContext *ctx, const void *key) {
    return ctx->built_cap ? ctx->built[bucket_of(ctx, key)] : NULL;
}

static void put(TcContext *ctx, struct TcBuiltBody *b) {
    struct TcBuiltBody **bucket = &ctx->built[bucket_of(ctx, b->key)];
    b->next = *bucket;
    *bucket = b;
}

static void grow(TcContext *ctx) {
    struct TcBuiltBody **old = ctx->built;
    const uint32_t cap = ctx->built_cap;
    ctx->built_cap = cap ? cap * 2u : 64u;
    ctx->built = ARENA_ALLOC_N(&ctx->arena, struct TcBuiltBody *, ctx->built_cap);
    memset(ctx->built, 0, sizeof(*ctx->built) * ctx->built_cap);
    for (uint32_t i = 0; i < cap; ++i)
        for (struct TcBuiltBody *b = old[i], *next; b; b = next) {
            next = b->next;
            put(ctx, b);
        }
}

static struct TcBuiltBody *entry(TcContext *ctx, const void *key, uint32_t builder, bool *made) {
    *made = false;
    for (struct TcBuiltBody *b = first_of(ctx, key); b; b = b->next)
        if (b->key == key && b->builder == builder) return b;
    if (ctx->built_count >= ctx->built_cap) grow(ctx);
    struct TcBuiltBody *b = ARENA_ALLOC(&ctx->arena, struct TcBuiltBody);
    *b = (struct TcBuiltBody){.key = key, .builder = builder};
    put(ctx, b);
    ++ctx->built_count;
    *made = true;
    return b;
}

static void keep(TcContext *ctx, const void *key, struct TcBuiltBody *kept) {
    if (ctx->silent) return;
    for (struct TcBuiltBody *b = first_of(ctx, key); b; b = b->next)
        if (b->key == key) b->kept = b == kept;
}

void tc_note_plain_body(TcContext *ctx, const void *key, bool returns) {
    if (ctx->silent || !ctx->opts.build) return;
    bool made;
    keep(ctx, key, returns ? entry(ctx, key, TC_NO_INDEX, &made) : NULL);
}

void tc_refuse_body(TcContext *ctx, const void *key, const char *why) {
    if (ctx->silent || !ctx->opts.build) return;
    bool made;
    struct TcBuiltBody *b = entry(ctx, key, NOT_KNOWN, &made);
    b->why = why;
    keep(ctx, key, b);
}

TcBodyState tc_built_body(const TcContext *ctx, const void *key, AstStmt *const **body, uint32_t *count, const char **why) {
    for (const struct TcBuiltBody *b = first_of(ctx, key); b; b = b->next) {
        if (b->key != key || !b->kept) continue;
        if (b->builder == TC_NO_INDEX) return TC_BODY_RETURNS;
        if (why) *why = b->why;
        if (!b->tree) return TC_BODY_REFUSED;
        *body = b->tree->as.do_stmt.body;
        *count = b->tree->as.do_stmt.body_count;
        return TC_BODY_BUILT;
    }
    return TC_BODY_PLAIN;
}

/* ---- What TcOptions.build asks ---- */

typedef struct Job {
    TcContext *ctx;
    TcType *builder;
    struct TcBuiltBody *out;
} Job;

/* All of them: a builder of the library has more than a hundred of one name. */
static const TcMemberDef *methods(TcContext *ctx, const TcType *builder, const char *name, uint32_t *count) {
    return tc_all_members(ctx, builder->as.nominal.type_def_idx, sv_from_cstr(name), true, false, count);
}

static bool has_method(void *data, const char *name, const char *label) {
    Job *job = data;
    uint32_t n;
    const TcMemberDef *found = methods(job->ctx, job->builder, name, &n);
    for (uint32_t i = 0; i < n; ++i)
        if (found[i].kind == TC_MEM_FUNC &&
            (!label || (found[i].param_count && sv_eq_cstr(found[i].params[0].label, label)))) return true;
    return false;
}

static AstExpr *spell(void *data, SrcLoc loc) {
    Job *job = data;
    struct TcBuiltBody *b = job->out;
    if (b->name_count == b->name_cap) {
        const uint32_t cap = b->name_cap ? b->name_cap * 2u : 8u;
        AstExpr **more = ARENA_ALLOC_N(&job->ctx->arena, AstExpr *, cap);
        if (b->name_count) memcpy(more, b->names, sizeof(*more) * b->name_count);
        b->names = more;
        b->name_cap = cap;
    }
    AstExpr *name = ARENA_ALLOC(&job->ctx->arena, AstExpr);
    memset(name, 0, sizeof(*name));
    name->kind = EXPR_TYPE;
    name->loc = loc;
    return b->names[b->name_count++] = name;
}

/* How many components buildBlock takes at most, and whether it takes none. */
static uint32_t block_arity(TcContext *ctx, const TcType *builder, bool *zero) {
    uint32_t n, most = 0;
    const TcMemberDef *found = methods(ctx, builder, "buildBlock", &n);
    for (uint32_t i = 0; i < n; ++i) {
        if (found[i].kind != TC_MEM_FUNC) continue;
        bool any = tc_takes_pack(ctx, &found[i]);
        for (uint32_t k = 0; k < found[i].param_count; ++k) any |= found[i].params[k].is_variadic;
        *zero |= any || !found[i].param_count;
        if (any) return UINT32_MAX;
        if (found[i].param_count > most) most = found[i].param_count;
    }
    return most;
}

static void rewrite(TcContext *ctx, struct TcBuiltBody *b, TcType *builder, AstStmt *const *body, uint32_t count,
                    SrcLoc loc) {
    Job job = {ctx, builder, b};
    TcBuildJob what = {.body = body, .count = count, .loc = loc, .has = has_method, .spell = spell, .data = &job};
    what.block_arity = block_arity(ctx, builder, &what.block_arity_zero);
    b->why = "a body could not be rewritten for its result builder";
    b->tree = ctx->opts.build(ctx->opts.build_data, &ctx->arena, &what, &b->why);
    if (b->tree) b->why = NULL;
}

/* ---- Checking ---- */

/* The names of ds_apply_builder. No declaration of a program can have such a name. */
static bool is_made_name(StrView name) {
    static const char stem[] = "$__builder";
    return name.len >= sizeof(stem) && !memcmp(name.ptr, stem, sizeof(stem) - 1u);
}

bool tc_is_made_variable(const TcContext *ctx, const AstPattern *p) {
    return ctx->opts.build && p && p->kind == PAT_IDENT && is_made_name(p->as.ident.name);
}

/* `$__b = value`, at the end of a branch. */
bool tc_joins_branches(const TcContext *ctx) {
    const AstExpr *call = ctx->current_expr;
    if (!ctx->joining || !call || call->kind != EXPR_CALL || call->as.call.callee->kind != EXPR_MEMBER) return false;
    const AstExpr *base = call->as.call.callee->as.member.base;
    if (!base || base->kind != EXPR_TYPE) return false;
    for (uint32_t i = ctx->joining->name_count; i; --i)
        if (ctx->joining->names[i - 1u] == base) return true;
    return false;
}

/* The branch before gave `$__b` its own type. The variable takes what both branches convert to. */
static bool widen_made(TcContext *ctx, StrView name, TcType *before, TcType *got) {
    const TcSymbol *made = tc_lookup_var_only(ctx, name);
    TcType *type = made ? made->type : NULL, *joined = tc_join_branches(ctx, before, got);
    if (!joined || !type || type->kind != TC_TY_VAR) return false;
    for (TcType *next; (next = ctx->tvars[type->as.var.id].bound) != NULL && next->kind == TC_TY_VAR;) type = next;
    tc_trail_push(ctx, type->as.var.id);
    ctx->tvars[type->as.var.id].bound = joined;
    return true;
}

bool tc_assign_made(TcContext *ctx, const AstExpr *assign) {
    const AstExpr *target = assign->as.op_expr.lhs, *value = assign->as.op_expr.rhs;
    if (!ctx->opts.build || !target || target->kind != EXPR_IDENT || !is_made_name(target->as.ident.name)) return false;
    const AstExpr *outer = ctx->init_flow.target;
    ctx->init_flow.target = target;
    TcType *whole = tc_check_expr(ctx, target, NULL, true);
    ctx->init_flow.target = outer;
    const struct TcBuiltBody *joining = ctx->joining;
    ctx->joining = ctx->checked_body;
    TcType *known = tc_resolve(ctx, whole);
    /* The branch before helps with literals; one of another class has its own type.
     * In silent/trial mode, check once against `whole` and keep it if it succeeds instead of checking twice. */
    TcType *got = NULL;
    if (known->kind == TC_TY_VAR) {
        got = tc_check_expr(ctx, value, NULL, false);
    } else if (ctx->silent) {
        const uint32_t tmark = tc_trail_mark(ctx), tvars = ctx->tvar_count;
        const bool failed = ctx->spec_had_error;
        const int32_t tcost = ctx->spec_cost;
        const uint32_t dots = ctx->dot_resolutions, overloads = ctx->overload_resolutions;
        ctx->spec_had_error = false;
        got = tc_check_expr(ctx, value, whole, false);
        if (got && !ctx->spec_had_error) {
            ctx->spec_had_error = failed;
        } else {
            tc_trail_rollback(ctx, tmark);
            tc_drop_tvars(ctx, tvars);
            ctx->spec_had_error = failed;
            ctx->spec_cost = tcost;
            ctx->dot_resolutions = dots;
            ctx->overload_resolutions = overloads;
            got = tc_check_expr(ctx, value, NULL, false);
        }
    } else {
        const bool alone = !tc_try_context(ctx, value, whole);
        got = tc_check_expr(ctx, value, alone ? NULL : whole, false);
    }
    ctx->joining = joining;
    tc_init_write(ctx, target);
    int32_t cost = 0;
    const uint32_t mark = tc_trail_mark(ctx);
    if (tc_unify(ctx, got, whole, &cost)) return true;
    tc_trail_rollback(ctx, mark);
    if (!widen_made(ctx, target->as.ident.name, whole, got))
        tc_diag_emit(ctx, TC_DIAG_ERROR, value->loc, "branches have mismatching types '%s' and '%s'",
                     tc_ty_str(ctx, whole), tc_ty_str(ctx, got));
    return true;
}

void tc_check_built_body(TcContext *ctx, const void *key, TcType *builder, AstStmt *const *body, uint32_t count,
                         SrcLoc loc) {
    builder = tc_unwrap_alias(ctx, tc_resolve(ctx, builder));
    const uint32_t tid = builder->kind == TC_TY_NOMINAL ? builder->as.nominal.type_def_idx : NOT_KNOWN;
    bool made;
    struct TcBuiltBody *b = entry(ctx, key, tid, &made);
    if (made && builder->kind != TC_TY_NOMINAL) b->why = "the type of a result builder is not known";
    else if (made) rewrite(ctx, b, builder, body, count, loc);
    keep(ctx, key, b);
    if (!b->tree) {
        if (builder->kind == TC_TY_NOMINAL) tc_diag_emit(ctx, TC_DIAG_ERROR, loc, "result builder '%s': %s",
                                                         tc_ty_str(ctx, builder), b->why);
        else (void)tc_assignable(ctx, tc_mk_unknown(ctx), ctx->cur_ret_type, NULL);
        return;
    }
    /* The arguments of the builder can be another type with each overload. */
    TcType *named = tc_mk_meta(ctx, builder);
    for (uint32_t i = 0; i < b->name_count; ++i) tc_ensure_expr_slot(ctx, b->names[i])->val = named;
    struct TcBuild *building = ctx->building;
    const struct TcBuiltBody *around = ctx->checked_body, *joining = ctx->joining;
    ctx->building = NULL;
    ctx->checked_body = b;
    ctx->joining = NULL;
    tc_check_stmts(ctx, b->tree->as.do_stmt.body, b->tree->as.do_stmt.body_count);
    ctx->building = building;
    ctx->checked_body = around;
    ctx->joining = joining;
}
