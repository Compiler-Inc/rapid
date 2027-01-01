#define _POSIX_C_SOURCE 200809L

#include "typecheck_image.h"

/* Bounds of type parameters: what a body may assume about them, which
 * associated types P<A> fixes, and superclasses with arguments. */

static uint32_t bound_def(TcContext *ctx, StrView name) {
    return ctx->opts.image ? tc_image_named_def(ctx, name) : tc_find_typedef_idx(ctx, name);
}

static const AstType *named_bound(TcContext *ctx, StrView name) {
    AstType *type = ARENA_ALLOC(&ctx->arena, AstType);
    type->kind = TYPE_NAMED;
    type->as.named.name.name = name;
    return type;
}

/* What an alias says, read where it is used. */
typedef struct AliasUse {
    TcContext *ctx;
    const AstGenericClause *params;
    AstType *const *args;
    StrView module;                      /* of an alias outside of any type, else empty */
} AliasUse;

static AstType *put_args(const AliasUse *use, AstType *at);

/* The list itself if nothing in it changes. */
static AstType **put_in_all(const AliasUse *use, AstType **list, uint32_t count) {
    AstType **made = list;
    for (uint32_t i = 0; i < count; ++i) {
        AstType *put = put_args(use, list[i]);
        if (put == list[i]) continue;
        if (made == list) {
            made = ARENA_ALLOC_N(&use->ctx->arena, AstType *, count);
            memcpy(made, list, count * sizeof(*made));
        }
        made[i] = put;
    }
    return made;
}

static AstType *put_args(const AliasUse *use, AstType *at) {
    if (!at) return NULL;
    AstType to = *at;
    switch (at->kind) {
        case TYPE_NAMED: {
            StrView name = at->as.named.name.name;
            uint32_t id;
            for (uint32_t i = 0; !at->as.named.base && i < use->params->param_count; ++i)
                if (sv_eq(use->params->params[i].name.name, name)) return use->args[i];
            to.as.named.base = put_args(use, at->as.named.base);
            to.as.named.generic_args = put_in_all(use, at->as.named.generic_args, at->as.named.generic_arg_count);
            /* `<Item, T: IntHolder>` with `typealias IntHolder = Holder<Item>`: the alias means another Item. */
            if (!to.as.named.base && use->module.len && !at->as.named.name.module.len && tc_lookup_active_gen(use->ctx, name, &id))
                to.as.named.base = (AstType *)named_bound(use->ctx, use->module);
            if (to.as.named.base == at->as.named.base && to.as.named.generic_args == at->as.named.generic_args) return at;
            break;
        }
        case TYPE_OPTIONAL: case TYPE_IUO: case TYPE_ARRAY: case TYPE_OPAQUE: case TYPE_EXISTENTIAL:
        case TYPE_SUPPRESSED: case TYPE_PACK_EXPANSION: case TYPE_PACK_ELEMENT:
            if ((to.as.unary.inner = put_args(use, at->as.unary.inner)) == at->as.unary.inner) return at;
            break;
        case TYPE_DICT:
            to.as.dict.key = put_args(use, at->as.dict.key);
            to.as.dict.value = put_args(use, at->as.dict.value);
            if (to.as.dict.key == at->as.dict.key && to.as.dict.value == at->as.dict.value) return at;
            break;
        case TYPE_INLINE_ARRAY:
            if ((to.as.inline_array.elem_type = put_args(use, at->as.inline_array.elem_type)) == at->as.inline_array.elem_type) return at;
            break;
        case TYPE_TUPLE: {
            bool same = true;
            to.as.tuple.elems = ARENA_ALLOC_N(&use->ctx->arena, AstTupleTypeElem, at->as.tuple.elem_count + 1u);
            for (uint32_t i = 0; i < at->as.tuple.elem_count; ++i) {
                to.as.tuple.elems[i] = at->as.tuple.elems[i];
                to.as.tuple.elems[i].type = put_args(use, at->as.tuple.elems[i].type);
                same &= to.as.tuple.elems[i].type == at->as.tuple.elems[i].type;
            }
            if (same) return at;
            break;
        }
        case TYPE_FUNC:
            to.as.func.params = put_in_all(use, at->as.func.params, at->as.func.param_count);
            to.as.func.throws_type = put_args(use, at->as.func.throws_type);
            to.as.func.ret_type = put_args(use, at->as.func.ret_type);
            if (to.as.func.params == at->as.func.params && to.as.func.throws_type == at->as.func.throws_type &&
                to.as.func.ret_type == at->as.func.ret_type) return at;
            break;
        case TYPE_COMPOSITION:
            if ((to.as.comp.types = put_in_all(use, at->as.comp.types, at->as.comp.type_count)) == at->as.comp.types) return at;
            break;
        case TYPE_ATTRIBUTED:
            if ((to.as.attributed.inner = put_args(use, at->as.attributed.inner)) == at->as.attributed.inner) return at;
            break;
        case TYPE_METATYPE:
            if ((to.as.metatype.base = put_args(use, at->as.metatype.base)) == at->as.metatype.base) return at;
            break;
        default: return at;
    }
    AstType *made = ARENA_ALLOC(&use->ctx->arena, AstType);
    *made = to;
    return made;
}

/* The type behind the alias that `named` names, with the arguments written there. */
static const AstType *behind_alias(TcContext *ctx, const AstDecl *d, uint32_t idx, const AstType *named) {
    if (!d || d->kind != DECL_TYPEALIAS || !d->as.alias_decl.aliased_type) return NULL;
    const AstGenericClause *params = &d->as.alias_decl.generics;
    if (params->param_count != named->as.named.generic_arg_count) return NULL;
    for (uint32_t i = 0; i < params->param_count; ++i) if (params->params[i].is_pack) return NULL;
    AliasUse use = {ctx, params, named->as.named.generic_args, sv_empty()};
    if (idx != TC_NO_INDEX && ctx->typedefs[idx].parent == 0) {
        use.module = ctx->typedefs[idx].module;
        /* The types of the module being checked are all noted under this name. */
        if (sv_eq_cstr(use.module, "Main")) use.module = ctx->opts.module_name ? sv_from_cstr(ctx->opts.module_name) : sv_empty();
    }
    return put_args(&use, d->as.alias_decl.aliased_type);
}

typedef struct AliasSeen { const AstDecl *decl; const struct AliasSeen *next; } AliasSeen;

static bool alias_in(const AliasSeen *list, const AstDecl *decl) {
    while (list && list->decl != decl) list = list->next;
    return list != NULL;
}

/* `open` are the aliases around this place: one that is behind itself has no end. What is behind an alias without arguments,
 * once more, adds nothing, and is in `seen`: `A2 = A1 & A1`, `A3 = A2 & A2` would double at each level. */
static uint32_t bound_parts(TcContext *ctx, const AstType *bound, const AstType **out, uint32_t count, uint32_t limit,
                            const AliasSeen *open, const AliasSeen **seen) {
    if (!bound) return count;
    if (bound->kind == TYPE_COMPOSITION) {
        for (uint32_t i = 0; i < bound->as.comp.type_count; ++i)
            count = bound_parts(ctx, bound->as.comp.types[i], out, count, limit, open, seen);
        return count;
    }
    if (bound->kind != TYPE_NAMED) return count;
    /* A nested type alias is stored with the owner's associated types,
     * separately from the module's type declarations. */
    StrView name = bound->as.named.name.name;
    const TcAssociated *member = !bound->as.named.base && ctx->cur_owner_idx < ctx->typedef_count
        ? tc_visible_associated(ctx, ctx->cur_owner_idx, name) : NULL;
    uint32_t idx = member ? TC_NO_INDEX : tc_find_typedef_idx(ctx, name);
    const AstDecl *d = member ? member->decl : idx != TC_NO_INDEX ? ctx->typedefs[idx].ast_decl : NULL;
    const AstType *next = alias_in(open, d) ? NULL : behind_alias(ctx, d, idx, bound);
    if (!next || (next->kind != TYPE_NAMED && next->kind != TYPE_COMPOSITION)) {
        if (count < limit) out[count++] = bound;
        return count;
    }
    if (!bound->as.named.generic_arg_count) {
        if (alias_in(*seen, d)) return count;
        AliasSeen *s = TC_SCRATCH_N(ctx, AliasSeen, 1);
        *s = (AliasSeen){d, *seen};
        *seen = s;
    }
    return bound_parts(ctx, next, out, count, limit, &(AliasSeen){d, open}, seen);
}

/* Split A & B, also behind an alias, into the protocols and classes named. */
uint32_t tc_bound_parts(TcContext *ctx, const AstType *bound, const AstType **out, uint32_t count, uint32_t limit) {
    const AliasSeen *seen = NULL;
    return bound_parts(ctx, bound, out, count, limit, NULL, &seen);
}

/* P<Int> also says Self.Element == Int. Returns how many associated types
 * `args` arguments fix, and their names. */
uint32_t tc_protocol_primary(TcContext *ctx, uint32_t idx, uint32_t args, StrView out[TC_MAX_PRIMARY]) {
    uint32_t n = 0;
    if (!args || idx >= ctx->typedef_count || ctx->typedefs[idx].kind != TC_NOM_PROTOCOL) return 0;
    if (ctx->opts.image) {
        while (n < args && n < TC_MAX_PRIMARY && (out[n] = tc_image_primary(ctx, idx, n)).len) ++n;
        return n;
    }
    const AstDecl *d = ctx->typedefs[idx].ast_decl;
    if (d) {
        for (; n < d->as.type_decl.generics.param_count && n < args && n < TC_MAX_PRIMARY; ++n)
            out[n] = d->as.type_decl.generics.params[n].name.name;
        return n;
    }
    /* The table lists the primary associated types of a protocol as its parameters. */
    if (!ctx->typedefs[idx].is_builtin && ctx->typedefs[idx].is_from_sdk) {
        for (; n < ctx->typedefs[idx].gen_param_count && n < args && n < TC_MAX_PRIMARY; ++n)
            out[n] = ctx->typedefs[idx].gen_params[n].name;
        return n;
    }
    if (!ctx->typedefs[idx].is_builtin || !tc_nominal_is_subtype_of(ctx, idx, sv_from_cstr("Sequence"), 0)) return 0;
    out[0] = sv_from_cstr("Element");
    return 1;
}

uint32_t tc_primary_names(TcContext *ctx, const AstType *bound, StrView out[TC_MAX_PRIMARY]) {
    if (!bound || bound->kind != TYPE_NAMED || !bound->as.named.generic_arg_count) return 0;
    return tc_protocol_primary(ctx, bound_def(ctx, bound->as.named.name.name),
                               bound->as.named.generic_arg_count, out);
}

/* ---- Bounds inside a body ---- */

static bool bound_includes(const AstType *whole, const AstType *part) {
    if (whole == part) return true;
    if (!whole || whole->kind != TYPE_COMPOSITION) return false;
    for (uint32_t i = 0; i < whole->as.comp.type_count; ++i)
        if (bound_includes(whole->as.comp.types[i], part)) return true;
    return false;
}

static const AstType *both_bounds(TcContext *ctx, const AstType *a, const AstType *b) {
    AstType *both = ARENA_ALLOC(&ctx->arena, AstType);
    both->kind = TYPE_COMPOSITION;
    both->as.comp.type_count = 2;
    both->as.comp.types = ARENA_ALLOC_N(&ctx->arena, AstType *, 2);
    both->as.comp.types[0] = (AstType *)a;
    both->as.comp.types[1] = (AstType *)b;
    return both;
}

static bool plain_bound(const AstType *bound) {
    return bound && bound->kind == TYPE_NAMED && !bound->as.named.generic_arg_count && !bound->as.named.base;
}

static void add_bound(TcContext *ctx, TcGenParamInfo *gps, uint32_t count, TcType *subject, const AstType *bound) {
    if (bound && bound->kind == TYPE_COMPOSITION) {
        for (uint32_t i = 0; i < bound->as.comp.type_count; ++i)
            add_bound(ctx, gps, count, subject, bound->as.comp.types[i]);
        return;
    }
    const bool mod_qual = bound && bound->kind == TYPE_NAMED && !bound->as.named.generic_arg_count &&
                          bound->as.named.base && bound->as.named.base->kind == TYPE_NAMED &&
                          !bound->as.named.base->as.named.base && !bound->as.named.base->as.named.generic_arg_count &&
                          ((ctx->opts.module_name && sv_eq_cstr(bound->as.named.base->as.named.name.name, ctx->opts.module_name)) ||
                           sv_eq_cstr(bound->as.named.base->as.named.name.name, "Swift"));
    if (!plain_bound(bound) && !mod_qual) return;
    subject = tc_resolve(ctx, subject);
    for (uint32_t i = 0; subject->kind == TC_TY_GEN_PARAM && i < count; ++i) {
        if (gps[i].id != subject->as.gen_param.id || gps[i].is_pack) continue;
        const AstType *have = gps[i].constraint;
        if (!have) gps[i].constraint = bound;
        else if (!tc_entails_bound(ctx, have, bound->as.named.name.name)) gps[i].constraint = both_bounds(ctx, have, bound);
        return;
    }
}

/* A signature that mentions Box<T> says that T is what Box asks of its argument, even if the
 * function does not repeat it. */
void tc_imply_bounds(TcContext *ctx, TcGenParamInfo *gps, uint32_t count, TcType *ty, unsigned depth) {
    if (!count || !ty || depth > 8u) return;
    ty = tc_resolve(ctx, ty);
    switch (ty->kind) {
        case TC_TY_OPTIONAL: case TC_TY_ARRAY: case TC_TY_SET: case TC_TY_METATYPE:
            tc_imply_bounds(ctx, gps, count, ty->as.inner, depth + 1u);
            return;
        case TC_TY_DICT:
            tc_imply_bounds(ctx, gps, count, ty->as.dict.key, depth + 1u);
            tc_imply_bounds(ctx, gps, count, ty->as.dict.val, depth + 1u);
            return;
        case TC_TY_TUPLE:
            for (uint32_t i = 0; i < ty->as.tuple.count; ++i)
                tc_imply_bounds(ctx, gps, count, ty->as.tuple.elems[i].type, depth + 1u);
            return;
        case TC_TY_FUNC:
            for (uint32_t i = 0; i < ty->as.func.param_count; ++i)
                tc_imply_bounds(ctx, gps, count, ty->as.func.params[i].type, depth + 1u);
            tc_imply_bounds(ctx, gps, count, ty->as.func.ret, depth + 1u);
            return;
        case TC_TY_NOMINAL: break;
        default: return;
    }
    uint32_t tid = ty->as.nominal.type_def_idx, n = ty->as.nominal.type_arg_count;
    if (tid >= ctx->typedef_count) return;
    TcTypeDef td = ctx->typedefs[tid];
    const AstDecl *d = td.kind != TC_NOM_PROTOCOL ? td.ast_decl : NULL;
    const AstWhereClause *where = NULL;
    if (d) where = d->kind == DECL_TYPEALIAS ? &d->as.alias_decl.where_clause : &d->as.type_decl.where_clause;
    for (uint32_t i = 0; i < n; ++i) {
        TcType *arg = ty->as.nominal.type_args[i];
        tc_imply_bounds(ctx, gps, count, arg, depth + 1u);
        if (!d || i >= td.gen_param_count) continue;
        add_bound(ctx, gps, count, arg, td.gen_params[i].constraint);
        for (uint32_t k = 0; k < where->req_count; ++k) {
            const AstGenericReq *r = &where->reqs[k];
            if (r->kind == REQ_CONFORM && plain_bound(r->lhs) &&
                sv_eq(r->lhs->as.named.name.name, td.gen_params[i].name)) add_bound(ctx, gps, count, arg, r->rhs);
        }
    }
}

/* The class C<U> among the bounds of a parameter: it says something about U like a parameter of that type. */
static TcType *bounding_class(TcContext *ctx, const AstType *part) {
    if (part->kind != TYPE_NAMED || !part->as.named.generic_arg_count) return NULL;
    bool silent = ctx->silent, failed = ctx->spec_had_error;
    ctx->silent = true;
    TcType *t = tc_unwrap_alias(ctx, tc_resolve(ctx, tc_resolve_ast_type(ctx, part)));
    ctx->silent = silent;
    ctx->spec_had_error = failed;
    return t->kind == TC_TY_NOMINAL && t->as.nominal.type_def_idx < ctx->typedef_count &&
           ctx->typedefs[t->as.nominal.type_def_idx].kind == TC_NOM_CLASS ? t : NULL;
}

void tc_imply_class_bounds(TcContext *ctx, TcGenParamInfo *gps, uint32_t count, const AstWhereClause *where) {
    const AstType *parts[16];
    for (uint32_t i = 0; ctx->opts.image && count && i < count + where->req_count; ++i) {
        const AstType *bound = i < count ? gps[i].constraint
                             : where->reqs[i - count].kind == REQ_CONFORM ? where->reqs[i - count].rhs : NULL;
        for (uint32_t k = 0, n = bound ? tc_bound_parts(ctx, bound, parts, 0, 16u) : 0; k < n; ++k)
            tc_imply_bounds(ctx, gps, count, bounding_class(ctx, parts[k]), 0);
    }
}

/* Record the bound against the canonical ID. Dependent members use the
 * same lexical lifetime as ordinary parameters, including for nested calls. */
static void body_bound(TcContext *ctx, TcType *subject, const AstType *bound) {
    subject = tc_apply_body_eqs(ctx, subject);
    if (!subject || subject->kind != TC_TY_GEN_PARAM) return;
    for (uint32_t i = ctx->active_gen_count; i; --i) {
        TcGenParamInfo *gp = &ctx->active_gens[i - 1];
        if (gp->id != subject->as.gen_param.id) continue;
        if (!bound || bound_includes(gp->constraint, bound)) return;
        if (!gp->constraint) {
            gp->constraint = bound;
            return;
        }
        gp->constraint = both_bounds(ctx, gp->constraint, bound);
        return;
    }
    if (ctx->active_gen_count < 64u)
        ctx->active_gens[ctx->active_gen_count++] = (TcGenParamInfo){
            .name = subject->as.gen_param.name, .id = subject->as.gen_param.id, .constraint = bound};
}

static void assume_type(TcContext *ctx, TcType *type, unsigned depth);

static void note_home(TcContext *ctx, TcType *member, const AstType *bound, TcType *self, uint32_t proto) {
    member = tc_apply_body_eqs(ctx, member);
    if (member && member->kind == TC_TY_GEN_PARAM && ctx->bound_home_count < 64u)
        ctx->bound_homes[ctx->bound_home_count++] = (TcBoundHome){bound, self, member->as.gen_param.id, proto};
}

/* The type that `at` names in `part`, one of the bounds of a parameter. */
static TcType *bound_type(TcContext *ctx, uint32_t param, const AstType *part, const AstType *at) {
    for (uint32_t i = ctx->bound_home_count; i; --i) {
        TcBoundHome home = ctx->bound_homes[i - 1u];
        if (home.param != param || !bound_includes(home.bound, part)) continue;
        TcType *type = tc_requirement_subject(ctx, home.self, home.proto, at);
        return type ? type : tc_mk_unknown(ctx);
    }
    return tc_resolve_bound_type(ctx, part, at);
}

TcType *tc_resolve_bound_type(TcContext *ctx, const AstType *part, const AstType *at) {
    /* An inherited parameter keeps the scope of its declaration. A nested
     * type may introduce a same-named alias for use in its own members. */
    uint32_t owner = ctx->cur_owner_idx;
    while (owner < ctx->typedef_count && ctx->typedefs[owner].outer_gens) {
        const TcTypeDef *td = &ctx->typedefs[owner];
        uint32_t parent = td->parent ? td->parent : td->lexical;
        if (!parent || parent - 1u >= owner) break;
        owner = parent - 1u;
        td = &ctx->typedefs[owner];
        for (uint32_t i = td->outer_gens; i < td->gen_param_count; ++i)
            if (bound_includes(td->gen_params[i].constraint, part))
                return tc_clause_type(ctx, owner, at, td->file, false);
    }
    return tc_resolve_ast_type(ctx, at);
}

static void imply_bound(TcContext *ctx, TcType *subject, const AstType *bound, unsigned depth);

/* A use of Box<T> implies its positive requirements on T. Suppressing a default on the
 * container parameter allows more arguments, without suppressing the caller's own defaults. */
static void imply_argument_bound(TcContext *ctx, TcType *subject, const AstType *bound, unsigned depth) {
    if (!bound || bound->kind == TYPE_SUPPRESSED) return;
    if (bound->kind == TYPE_COMPOSITION) {
        for (uint32_t i = 0; i < bound->as.comp.type_count; ++i)
            imply_argument_bound(ctx, subject, bound->as.comp.types[i], depth);
    } else imply_bound(ctx, subject, bound, depth);
}

/* What a clause of the type `tid` asks for, with the arguments in `sub` for its parameters. Of a clause in the library only
 * what it says about the parameters themselves is taken: names in it are not to be looked up from here. */
static void assume_clause(TcContext *ctx, uint32_t tid, const AstWhereClause *where, const TcSubst *sub, unsigned depth) {
    const bool own = ctx->typedefs[tid].ast_decl != NULL;
    const uint32_t file = ctx->cur_file, home = ctx->typedefs[tid].file;
    const bool silent = ctx->silent, failed = ctx->spec_had_error;
    for (uint32_t i = 0; i < where->req_count; ++i) {
        const AstGenericReq *r = &where->reqs[i];
        if (!r->lhs || !r->rhs || r->lhs->kind == TYPE_SELF || r->rhs->kind == TYPE_SUPPRESSED) continue;
        if (!own && (r->kind != REQ_CONFORM || !plain_bound(r->lhs))) continue;
        TcTypeScope saved;
        ctx->silent = true;                 /* a bad clause is reported where it stands */
        if (own) ctx->cur_file = home;
        tc_enter_type(ctx, tid, &saved);
        TcType *lhs = tc_repeated(tc_resolve_ast_type(ctx, r->lhs));
        TcType *rhs = r->kind == REQ_SAME_TYPE ? tc_resolve_ast_type(ctx, r->rhs) : NULL;
        tc_leave_type(ctx, &saved);
        ctx->cur_file = file;
        ctx->silent = silent;
        ctx->spec_had_error = failed;
        lhs = tc_subst(ctx, lhs, sub, 0);
        if (rhs) tc_body_match(ctx, lhs, tc_subst(ctx, rhs, sub, 0), 0);
        else imply_argument_bound(ctx, lhs, r->rhs, depth + 1u);
    }
}

/* `extension Row: Shown where Cell: Shown`: if a parameter is Shown and equal to Row<T>, T is Shown too. */
static void assume_condition(TcContext *ctx, TcType *type, const AstType *bound, unsigned depth) {
    const AstType *parts[16];
    uint32_t tid = tc_get_type_def_for_type(ctx, type), n = tc_bound_parts(ctx, bound, parts, 0, 16u);
    if (tid >= ctx->typedef_count) return;
    for (const TcConditionalConformance *c = ctx->typedefs[tid].conditional; c; c = c->next) {
        bool wanted = false;
        for (uint32_t i = 0; i < n; ++i)
            wanted |= parts[i]->kind == TYPE_NAMED &&
                      (sv_eq(c->protocol, parts[i]->as.named.name.name) ||
                       tc_nominal_is_subtype_of(ctx, tc_find_typedef_idx(ctx, c->protocol), parts[i]->as.named.name.name, 0));
        TcSubst sub = {.self_type = type};
        tc_bind_type_args(ctx, &sub, type, tid);
        if (wanted) assume_clause(ctx, tid, c->where, &sub, depth);
    }
}

/* What was known of a parameter holds for the type that it is equal to. */
static void carry_bound(TcContext *ctx, uint32_t from, TcType *to) {
    const AstType *bound = NULL;
    for (uint32_t i = ctx->active_gen_count; i && !bound; --i)
        if (ctx->active_gens[i - 1u].id == from) bound = ctx->active_gens[i - 1u].constraint;
    if (!bound) return;
    if (to->kind != TC_TY_GEN_PARAM) {
        imply_bound(ctx, to, bound, 0);
        return;
    }
    for (uint32_t i = 0, n = ctx->bound_home_count; i < n; ++i)
        if (ctx->bound_homes[i].param == from)
            note_home(ctx, to, ctx->bound_homes[i].bound, ctx->bound_homes[i].self, ctx->bound_homes[i].proto);
    body_bound(ctx, to, bound);
}

void tc_body_equal(TcContext *ctx, TcType *lhs, TcType *rhs) {
    lhs = tc_apply_body_eqs(ctx, lhs);
    rhs = tc_apply_body_eqs(ctx, rhs);
    if (!lhs || !rhs || ctx->body_eq_count >= 32u) return;
    /* Choose a concrete type when possible, or the earlier generic ID, so that
     * reversing an equality gives the same type. */
    if (rhs->kind == TC_TY_GEN_PARAM &&
        (lhs->kind != TC_TY_GEN_PARAM || lhs->as.gen_param.id < rhs->as.gen_param.id)) {
        TcType *tmp = lhs;
        lhs = rhs;
        rhs = tmp;
    }
    if (lhs->kind == TC_TY_GEN_PARAM &&
        (rhs->kind != TC_TY_GEN_PARAM || lhs->as.gen_param.id != rhs->as.gen_param.id)) {
        ctx->body_eqs[ctx->body_eq_count++] = (TcSubstPair){lhs->as.gen_param.id, rhs};
        carry_bound(ctx, lhs->as.gen_param.id, rhs);
    }
}

/* Two spellings of one type: Pair<A, Int> and Pair<String, B> say that A is String and B is Int. */
void tc_body_match(TcContext *ctx, TcType *a, TcType *b, unsigned depth) {
    a = tc_apply_body_eqs(ctx, tc_unwrap_alias(ctx, tc_resolve(ctx, a)));
    b = tc_apply_body_eqs(ctx, tc_unwrap_alias(ctx, tc_resolve(ctx, b)));
    if (a->kind == TC_TY_ERROR || b->kind == TC_TY_ERROR || depth > 8u) return;
    if (a->kind == TC_TY_GEN_PARAM || b->kind == TC_TY_GEN_PARAM) {
        tc_body_equal(ctx, a, b);
        return;
    }
    uint32_t tid = tc_get_type_def_for_type(ctx, a);
    if (tid == TC_NO_INDEX || tid != tc_get_type_def_for_type(ctx, b)) return;
    TcTypeArgs left, right;
    tc_extract_type_args(ctx, a, &left);
    tc_extract_type_args(ctx, b, &right);
    if (left.count != right.count) return;
    for (uint32_t i = 0; i < left.count; ++i) tc_body_match(ctx, left.items[i], right.items[i], depth + 1u);
}

static uint32_t protocol_closure(TcContext *ctx, uint32_t proto, uint32_t *list, uint32_t n, uint32_t max) {
    for (uint32_t i = 0; i < n; ++i)
        if (list[i] == proto) return n;
    if (n == max || proto >= ctx->typedef_count || ctx->typedefs[proto].kind != TC_NOM_PROTOCOL) return n;
    list[n++] = proto;
    for (uint32_t i = 0; i < ctx->typedefs[proto].inherit_count; ++i)
        n = protocol_closure(ctx, tc_find_typedef_idx(ctx, ctx->typedefs[proto].inherits[i]), list, n, max);
    return n;
}

/* An alias in one protocol and an equally named alias or associated type in another are the same
 * type in whatever conforms to both. */
static void assume_same_names(TcContext *ctx, TcType *subject, uint32_t proto) {
    uint32_t list[32], n = protocol_closure(ctx, proto, list, 0, 32u);
    TcSubst sub = {.self_type = subject};
    for (uint32_t i = 0; n > 1u && i < n; ++i) {
        for (TcAssociated *a = ctx->typedefs[list[i]].associated; a; a = a->next) {
            if (a->decl->kind != DECL_TYPEALIAS || (a->where && a->where->req_count)) continue;
            for (uint32_t k = 0; k < n; ++k) {
                TcAssociated *b = k == i ? NULL : tc_lookup_associated(&ctx->typedefs[list[k]], a->decl->as.alias_decl.name.name);
                if (!b || (b->decl->kind == DECL_TYPEALIAS && k < i) || (b->where && b->where->req_count)) continue;
                TcType *one = tc_associated_type(ctx, list[i], a), *other = tc_associated_type(ctx, list[k], b);
                if (one && other) tc_body_match(ctx, tc_subst(ctx, one, &sub, 0), tc_subst(ctx, other, &sub, 0), 0);
            }
        }
    }
}

/* A type with the equalities of the current body applied all the way down. */
TcType *tc_body_type(TcContext *ctx, TcType *ty) {
    if ((!ctx->body_eq_count && !ctx->fixed_self) || !ty) return ty;
    TcSubst body = {.self_type = ctx->fixed_self, .keeps_members = ctx->fixed_self && ctx->fixed_self->kind == TC_TY_GEN_PARAM};
    for (uint32_t i = 0; i < ctx->body_eq_count; ++i)
        tc_subst_add(&body, ctx->body_eqs[i].gen_id, tc_apply_body_eqs(ctx, ctx->body_eqs[i].replacement));
    return tc_subst(ctx, ty, &body, 0);
}

static void assume_protocol(TcContext *ctx, TcType *subject, uint32_t proto, unsigned depth);

/* What a bound says about the dependent members of its subject. */
static void assume_bound(TcContext *ctx, TcType *subject, const AstType *bound, unsigned depth) {
    const AstType *parts[16];
    StrView names[TC_MAX_PRIMARY];
    uint32_t count = tc_bound_parts(ctx, bound, parts, 0, 16u);
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t idx = parts[i]->kind == TYPE_NAMED ? bound_def(ctx, parts[i]->as.named.name.name) : TC_NO_INDEX;
        if (idx == TC_NO_INDEX || ctx->typedefs[idx].kind != TC_NOM_PROTOCOL) continue;
        /* Collection.Index is Comparable, but need not be Hashable. */
        if (!ctx->opts.image && tc_entails_bound(ctx, parts[i], sv_from_cstr("Collection")))
            body_bound(ctx, tc_project_type(ctx, subject, sv_from_cstr("Index")),
                       named_bound(ctx, sv_from_cstr("Comparable")));
        assume_protocol(ctx, subject, idx, depth);
        if (!depth) assume_same_names(ctx, subject, idx);
        uint32_t primary = tc_primary_names(ctx, parts[i], names);
        for (uint32_t k = 0; k < primary; ++k)
            tc_body_equal(ctx, tc_project_type(ctx, subject, names[k]),
                       bound_type(ctx, subject->kind == TC_TY_GEN_PARAM ? subject->as.gen_param.id : 0, parts[i],
                                  parts[i]->as.named.generic_args[k]));
    }
}

static void assume_where(TcContext *ctx, TcType *subject, uint32_t proto, const AstWhereClause *where) {
    for (uint32_t i = 0; i < where->req_count; ++i) {
        const AstGenericReq *r = &where->reqs[i];
        TcType *lhs = r->lhs && r->rhs ? tc_requirement_subject(ctx, subject, proto, r->lhs) : NULL;
        if (!lhs) continue;
        if (r->kind == REQ_SAME_TYPE) {
            TcType *rhs = tc_requirement_subject(ctx, subject, proto, r->rhs);
            tc_body_equal(ctx, lhs, rhs);
            assume_type(ctx, rhs, 0);
        } else {
            note_home(ctx, lhs, r->rhs, subject, proto);
            body_bound(ctx, lhs, r->rhs);
        }
    }
}

/* The requirements of a protocol hold for whatever conforms to it. Record
 * them for `subject`: a parameter, a dependent member or Self. */
static void assume_protocol(TcContext *ctx, TcType *subject, uint32_t proto, unsigned depth) {
    if (ctx->opts.image) return; /* read where they are asked for */
    if (depth > 3u || ctx->active_gen_count > 56u) return;
    uint32_t id = subject->kind == TC_TY_GEN_PARAM ? subject->as.gen_param.id : TC_NO_INDEX;
    for (uint32_t i = 0; i < ctx->assumed_count; ++i)
        if (id != TC_NO_INDEX && ctx->assumed[i].subject == id && ctx->assumed[i].proto == proto &&
            ctx->assumed[i].depth <= depth) return;
    if (ctx->assumed_count < 64u) ctx->assumed[ctx->assumed_count++] = (TcAssumed){id, proto, depth};
    for (uint32_t i = 0; i < ctx->typedefs[proto].inherit_count; ++i) {
        uint32_t parent = tc_find_typedef_idx(ctx, ctx->typedefs[proto].inherits[i]);
        if (parent != TC_NO_INDEX && parent != proto && ctx->typedefs[parent].kind == TC_NOM_PROTOCOL)
            assume_protocol(ctx, subject, parent, depth + 1u);
    }
    /* Equalities come first: they can say that a member is a type which is known already, as in
     * `associatedtype Next: Link where Next.Back == Self`. */
    for (TcAssociated *a = ctx->typedefs[proto].associated; a; a = a->next)
        if (a->decl->kind == DECL_ASSOCIATEDTYPE) assume_where(ctx, subject, proto, &a->decl->as.alias_decl.where_clause);
    const AstDecl *d = ctx->typedefs[proto].ast_decl;
    if (d && d->kind == DECL_PROTOCOL) assume_where(ctx, subject, proto, &d->as.type_decl.where_clause);
    for (TcAssociated *a = ctx->typedefs[proto].associated; a; a = a->next) {
        d = a->decl;
        if (d->kind != DECL_ASSOCIATEDTYPE) continue;
        TcType *member = tc_project_type(ctx, subject, d->as.alias_decl.name.name);
        body_bound(ctx, member, NULL);
        for (uint32_t i = 0; i < d->as.alias_decl.inherit_count; ++i) {
            note_home(ctx, member, d->as.alias_decl.inherits[i], subject, proto);
            body_bound(ctx, member, d->as.alias_decl.inherits[i]);
            if (member && member->kind == TC_TY_GEN_PARAM)
                assume_bound(ctx, member, d->as.alias_decl.inherits[i], depth + 1u);
        }
    }
}

/* Library protocols are read when they are first named, and a requirement can
 * be the only place that names one. */
void tc_find_bound(TcContext *ctx, const AstType *bound) {
    if (bound && bound->kind == TYPE_COMPOSITION)
        for (uint32_t i = 0; i < bound->as.comp.type_count; ++i) tc_find_bound(ctx, bound->as.comp.types[i]);
    if (!bound || bound->kind != TYPE_NAMED || bound->as.named.base) return;
    if (tc_find_typedef_idx(ctx, bound->as.named.name.name) == TC_NO_INDEX)
        (void)tc_sdk_find_and_register_type(ctx, sv_empty(), bound->as.named.name.name);
}

void tc_note_bounds(TcContext *ctx, const AstWhereClause *where) {
    if (!ctx->opts.image) return; /* only its reader looks for equal members */
    unsigned max_depth = 0;
    for (uint32_t i = 0; i < where->req_count; ++i) {
        const AstGenericReq *r = &where->reqs[i];
        if (r->kind != REQ_CONFORM || !r->lhs || r->lhs->kind != TYPE_NAMED) continue;
        unsigned d = 0;
        for (const AstType *p = r->lhs->as.named.base; p && p->kind == TYPE_NAMED; p = p->as.named.base) d++;
        if (d > max_depth) max_depth = d;
    }
    for (unsigned depth = 0; depth <= max_depth; ++depth) /* what a member is follows from the bounds of the parameter */
        for (uint32_t i = 0; i < where->req_count; ++i) {
            const AstGenericReq *r = &where->reqs[i];
            if (r->kind != REQ_CONFORM || !r->lhs || !r->rhs || r->lhs->kind != TYPE_NAMED) continue;
            unsigned d = 0;
            for (const AstType *p = r->lhs->as.named.base; p && p->kind == TYPE_NAMED; p = p->as.named.base) d++;
            if (d != depth) continue;
            tc_find_bound(ctx, r->rhs);
            body_bound(ctx, tc_resolve_ast_type(ctx, r->lhs), r->rhs);
        }
}

/* Bare parameters come before same-type requirements. Other subjects, including
 * `repeat each T`, need at least the first pass after them. */
static unsigned body_bound_depth(const AstType *lhs) {
    if (lhs->kind != TYPE_NAMED) return 1;
    if (!lhs->as.named.base) return 0;
    unsigned depth = 0;
    for (const AstType *p = lhs->as.named.base; p && p->kind == TYPE_NAMED; p = p->as.named.base) ++depth;
    return depth ? depth : 1;
}

/* Keep body constraints in the lexical scope. They cannot leak into the
 * requirements of another overload which happens to reuse the same names. */
void tc_apply_body_bounds(TcContext *ctx, const AstWhereClause *where) {
    if (!where) return;
    /* Apply bare parameter conformances first so associated types in
     * same-type requirements (e.g. `where Base: AsyncSequence, Base.Element == ByteBuffer`)
     * already see the protocol conformance when resolved. */
    unsigned max_depth = 0;
    for (uint32_t i = 0; i < where->req_count; ++i) {
        const AstGenericReq *r = &where->reqs[i];
        if (r->kind != REQ_CONFORM || !r->lhs || !r->rhs || r->lhs->kind == TYPE_SELF) continue;
        const unsigned depth = body_bound_depth(r->lhs);
        if (!depth) {
            tc_find_bound(ctx, r->rhs);
            imply_bound(ctx, tc_unwrap_alias(ctx, tc_repeated(tc_resolve_ast_type(ctx, r->lhs))), r->rhs, 0);
        } else if (depth > max_depth) max_depth = depth;
    }
    /* Process same-type requirements before member conformances so the order
     * of bounds in a where clause does not affect their canonical subject;
     * defer any whose subjects need a member conformance (e.g. `T.Value: P, T.Value.Wrapped == U`). */
    bool deferred[64];
    bool any_deferred = false;
    memset(deferred, 0, sizeof(deferred));
    for (uint32_t i = 0; i < where->req_count; ++i) {
        const AstGenericReq *r = &where->reqs[i];
        if (r->kind != REQ_SAME_TYPE || !r->lhs || !r->rhs || r->lhs->kind == TYPE_SELF) continue;
        bool saved_silent = ctx->silent, saved_spec_err = ctx->spec_had_error;
        ctx->silent = true;
        ctx->spec_had_error = false;
        TcType *lhs = tc_repeated(tc_resolve_ast_type(ctx, r->lhs));
        TcType *rhs = tc_resolve_ast_type(ctx, r->rhs);
        bool failed = ctx->spec_had_error || lhs->kind == TC_TY_ERROR || rhs->kind == TC_TY_ERROR;
        ctx->silent = saved_silent;
        ctx->spec_had_error = saved_spec_err;
        if (i < 64u && failed) {
            deferred[i] = true;
            any_deferred = true;
            continue;
        }
        tc_body_match(ctx, lhs, rhs, 0);
    }
    for (unsigned depth = 1; depth <= max_depth; ++depth) {
        for (uint32_t i = 0; i < where->req_count; ++i) {
            const AstGenericReq *r = &where->reqs[i];
            if (r->kind != REQ_CONFORM || !r->lhs || !r->rhs || r->lhs->kind == TYPE_SELF) continue;
            if (body_bound_depth(r->lhs) != depth) continue;
            tc_find_bound(ctx, r->rhs);
            imply_bound(ctx, tc_unwrap_alias(ctx, tc_repeated(tc_resolve_ast_type(ctx, r->lhs))), r->rhs, 0);
        }
    }
    if (any_deferred) {
        for (uint32_t i = 0; i < where->req_count && i < 64u; ++i) {
            if (!deferred[i]) continue;
            const AstGenericReq *r = &where->reqs[i];
            tc_body_match(ctx, tc_repeated(tc_resolve_ast_type(ctx, r->lhs)), tc_resolve_ast_type(ctx, r->rhs), 0);
        }
    }
    /* `where T: Store<U>` and `where T.Items == Store<U>` say that U is what Store asks of it. */
    for (uint32_t i = 0; i < where->req_count; ++i) {
        const AstGenericReq *r = &where->reqs[i];
        if (!r->lhs || !r->rhs || r->rhs->kind != TYPE_NAMED || !r->rhs->as.named.generic_arg_count) continue;
        uint32_t idx = bound_def(ctx, r->rhs->as.named.name.name);
        if (r->kind == REQ_SAME_TYPE || (idx != TC_NO_INDEX && ctx->typedefs[idx].kind == TC_NOM_CLASS))
            assume_type(ctx, tc_resolve_ast_type(ctx, r->rhs), 0);
    }
}

static TcType *bound_class(TcContext *ctx, uint32_t id, const AstType *bound, bool match);

/* A parameter that must be a class with some arguments: other classes that it must be fix these
 * arguments, and the class fixes the associated types that the parameter has as a conforming type. */
static void assume_classes(TcContext *ctx) {
    for (uint32_t i = 0, n = ctx->active_gen_count; i < n; ++i) {
        TcGenParamInfo gp = ctx->active_gens[i];
        TcType *class = gp.constraint ? bound_class(ctx, gp.id, gp.constraint, !ctx->opts.image) : NULL;
        if (!class) continue;
        const AstType *parts[16];
        uint32_t list[32], count = 0, m = tc_bound_parts(ctx, gp.constraint, parts, 0, 16u);
        for (uint32_t k = 0; k < m; ++k)
            if (parts[k]->kind == TYPE_NAMED)
                count = protocol_closure(ctx, bound_def(ctx, parts[k]->as.named.name.name), list, count, 32u);
        TcType *cur = class;
        uint32_t ctid = tc_get_type_def_for_type(ctx, cur);
        for (unsigned depth = 0; ctid < ctx->typedef_count && depth < 16u; ++depth) {
            for (uint32_t j = 0; j < ctx->typedefs[ctid].inherit_count; ++j)
                count = protocol_closure(ctx, tc_find_typedef_idx(ctx, ctx->typedefs[ctid].inherits[j]), list, count, 32u);
            TcType *super = ctx->opts.image ? tc_image_superclass(ctx, cur, ctid) : tc_superclass(ctx, ctid);
            if (!super) break;
            cur = tc_unwrap_alias(ctx, tc_resolve(ctx, super));
            ctid = tc_get_type_def_for_type(ctx, cur);
        }
        TcType *gp_ty = tc_mk_gen(ctx, gp.name, gp.id);
        for (uint32_t k = 0; k < count; ++k)
            for (TcAssociated *a = ctx->typedefs[list[k]].associated; a; a = a->next) {
                if (a->decl->kind != DECL_ASSOCIATEDTYPE) continue;
                StrView name = a->decl->as.alias_decl.name.name;
                TcType *own = tc_project_type(ctx, class, name);
                if (own && tc_resolve(ctx, own)->kind != TC_TY_ERROR && !tc_type_has_unknown(ctx, own, 0))
                    tc_body_equal(ctx, tc_intern_projection(ctx, gp_ty, name), own);
            }
    }
}

/* A constrained Self has one projection for each associated type name,
 * even when both protocols declare it independently. */
static void join_self_members(TcContext *ctx, uint32_t owner) {
    const uint32_t *protocols;
    bool unknown;
    uint32_t count = tc_image_protocols(ctx, owner, &protocols, &unknown);
    for (uint32_t i = 0; !unknown && i < count; ++i) {
        for (TcAssociated *a = ctx->typedefs[protocols[i]].associated; a; a = a->next) {
            if (a->decl->kind != DECL_ASSOCIATEDTYPE || !a->type) continue;
            const TcAssociated *common = tc_image_associated(ctx, owner, a->decl->as.alias_decl.name.name);
            if (common && common != a) tc_body_equal(ctx, a->type, common->type);
        }
    }
}

/* Both the extension and an individual method can add requirements on Self.
 * Compose them for this body only, leaving the protocol's other members unchanged. */
static uint32_t constrained_self(TcContext *ctx, uint32_t owner, const AstWhereClause *where, const AstWhereClause *method) {
    const AstDecl *d = ctx->typedefs[owner].ast_decl;
    const AstWhereClause *clauses[] = {where, method, d && d->kind == DECL_PROTOCOL ? &d->as.type_decl.where_clause : NULL};
    if (ctx->typedefs[owner].part_count) return owner; /* a local function in such a body */
    uint32_t capacity = 1;
    for (unsigned c = 0; c < 3; ++c) if (clauses[c]) capacity += clauses[c]->req_count;
    if (capacity == 1) return owner;
    AstType **parts = TC_SCRATCH_N(ctx, AstType *, capacity), both = {.kind = TYPE_COMPOSITION};
    uint32_t count = 1;
    for (unsigned c = 0; c < 3; ++c) {
        for (uint32_t i = 0; clauses[c] && i < clauses[c]->req_count; ++i) {
            const AstGenericReq *r = &clauses[c]->reqs[i];
            if (r->kind == REQ_CONFORM && r->lhs && r->lhs->kind == TYPE_SELF && r->rhs) parts[count++] = (AstType *)r->rhs;
        }
    }
    if (count == 1) return owner;
    parts[0] = (AstType *)named_bound(ctx, ctx->typedefs[owner].name);
    both.as.comp.types = parts;
    both.as.comp.type_count = count;
    uint32_t idx = tc_bound_typedef(ctx, &both);
    return idx == TC_NO_INDEX ? owner : idx;
}

TcType *tc_wide_self(TcContext *ctx) {
    const AstDecl *decl = ctx->typed_decl;
    const AstWhereClause *method = decl && (decl->kind == DECL_FUNC || decl->kind == DECL_INIT || decl->kind == DECL_SUBSCRIPT)
                                     ? &decl->as.func_decl.where_clause : NULL;
    TcType *self = (ctx->self_where || (method && method->req_count)) && ctx->cur_self_type
                    ? tc_resolve(ctx, ctx->cur_self_type) : NULL;
    if (self && self->kind == TC_TY_METATYPE) self = tc_resolve(ctx, self->as.inner);
    uint32_t owner = self && self->kind == TC_TY_NOMINAL ? self->as.nominal.type_def_idx : TC_NO_INDEX;
    if (owner >= ctx->typedef_count || ctx->typedefs[owner].kind != TC_NOM_PROTOCOL) return NULL;
    const AstWhereClause *where = ctx->self_where;
    ctx->self_where = NULL;                                      /* its own names are not looked up in what it asks for */
    ctx->typed_decl = NULL;
    const AstWhereClause *clauses[] = {where, method};
    for (unsigned c = 0; c < 2; ++c)
        for (uint32_t i = 0; clauses[c] && i < clauses[c]->req_count; ++i)
            if (clauses[c]->reqs[i].kind == REQ_CONFORM) tc_find_bound(ctx, clauses[c]->reqs[i].rhs);
    uint32_t idx = constrained_self(ctx, owner, where, method);
    ctx->typed_decl = decl;
    ctx->self_where = where;
    return idx == owner ? NULL : tc_mk_nominal(ctx, sv_empty(), sv_from_cstr("Self"), NULL, 0, idx);
}

/* Widening Self to P & Q can choose a different declaration for P.Item.
 * Keep the bounds and equalities already recorded for that member. */
static void carry_self_members(TcContext *ctx, uint32_t owner, uint32_t wide) {
    const uint32_t n = ctx->active_gen_count, count = n + ctx->body_eq_count;
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t id = i < n ? ctx->active_gens[i].id : ctx->body_eqs[i - n].gen_id;
        const TcAssociated *member = id < ctx->gen_slot_cap ? ctx->gen_slots[id].associated : NULL;
        if (!member || !member->type) continue;
        StrView name = member->decl->as.alias_decl.name.name;
        if (tc_image_associated(ctx, owner, name) != member) continue;
        const TcAssociated *common = tc_image_associated(ctx, wide, name);
        if (!common || !common->type || common == member) continue;
        if (i < n) carry_bound(ctx, id, common->type);
        tc_body_equal(ctx, member->type, common->type);
    }
}

/* Open the scope in which the body of a member sees the requirements of its
 * type, its extension and its own where clause. Returns the type of self, and
 * updates the owner when those requirements say more about it. */
TcType *tc_enter_bounds(TcContext *ctx, TcBodyScope *saved, TcType *self, uint32_t *owner,
                        const AstWhereClause *extension, const TcGenParamInfo *gens, uint32_t gen_count,
                        const AstWhereClause *where) {
    /* The extension's requirements refer to the enclosing type's parameters
     * and associated types, even if a method later shadows their names. */
    const bool defer_gens = ctx->opts.image && extension && *owner < ctx->typedef_count;
    saved->gens = defer_gens ? ctx->active_gen_count : tc_push_gen_params(ctx, gens, gen_count);
    saved->eqs = ctx->body_eq_count;
    saved->homes = ctx->bound_home_count;
    saved->assumed = ctx->assumed_count;
    saved->self = ctx->cur_self_type;
    saved->owner = ctx->cur_owner_idx;
    saved->fixed_self = ctx->fixed_self;
    saved->self_where = ctx->self_where;
    if (extension) ctx->self_where = extension;
    saved->rules = ctx->body_rules;
    if (!ctx->body_rules) ctx->body_rules = tc_image_type_rules(ctx, *owner); /* an extension that the program writes */
    ctx->cur_owner_idx = *owner;
    for (uint32_t i = 0; i < saved->gens; ++i) saved->bounds[i] = ctx->active_gens[i].constraint;
    for (uint32_t i = 0; ctx->body_rules && i < ctx->body_rules->count; ++i)
        if (ctx->body_rules->items[i].kind == SDK_REQ_SAME_TYPE)
            tc_body_equal(ctx, ctx->body_rules->items[i].subject, ctx->body_rules->items[i].other);
    bool meta = self && self->kind == TC_TY_METATYPE;
    TcType *instance = meta ? self->as.inner : self;
    ctx->cur_self_type = instance;
    /* Sendable is no part of the type definition that stands for Self. */
    saved->self_sendable = ctx->self_sendable;
    saved->self_sendable_metatype = ctx->self_sendable_metatype;
    if (extension) { ctx->self_sendable = false; ctx->self_sendable_metatype = false; }
    saved->self_object = ctx->self_object;
    if (extension) ctx->self_object = false;
    const AstWhereClause *clauses[] = {extension, where};
    for (unsigned c = 0; ctx->opts.image && c < 2u; ++c)
        for (uint32_t i = 0; clauses[c] && i < clauses[c]->req_count; ++i) {
            const AstGenericReq *r = &clauses[c]->reqs[i];
            if (r->kind != REQ_CONFORM || !r->lhs || r->lhs->kind != TYPE_SELF || !r->rhs) continue;
            if (tc_image_bounds_class(ctx, r->rhs)) ctx->self_object = true;
            if (tc_entails_bound(ctx, r->rhs, sv_from_cstr("Sendable"))) ctx->self_sendable = true;
            if (tc_entails_bound(ctx, r->rhs, sv_from_cstr("SendableMetatype"))) ctx->self_sendable_metatype = true;
        }
    for (uint32_t i = 0; extension && i < extension->req_count; ++i) {
        const AstGenericReq *r = &extension->reqs[i];
        if (r->kind == REQ_CONFORM && r->lhs && r->lhs->kind == TYPE_SELF && r->rhs) {
            if (tc_entails_bound(ctx, r->rhs, sv_from_cstr("Sendable"))) ctx->self_sendable = true;
            if (tc_entails_bound(ctx, r->rhs, sv_from_cstr("SendableMetatype"))) ctx->self_sendable_metatype = true;
        }
    }
    if (*owner < ctx->typedef_count) {
        /* A nested type shares the parameters of the types around it, and
         * what those require of them. */
        uint32_t t = *owner;
        for (unsigned guard = 0; t < ctx->typedef_count && guard < 16u; ++guard) {
            const AstDecl *d = ctx->typedefs[t].ast_decl;
            if (d && d->kind != DECL_TYPEALIAS) tc_apply_body_bounds(ctx, &d->as.type_decl.where_clause);
            if (!ctx->typedefs[t].outer_gens) break;
            tc_apply_body_bounds(ctx, ctx->typedefs[t].where_around);
            uint32_t next = ctx->typedefs[t].parent ? ctx->typedefs[t].parent : ctx->typedefs[t].lexical;
            if (!next) break;
            t = next - 1u;
        }
        uint32_t eqs_before_ext = ctx->body_eq_count;
        tc_apply_body_bounds(ctx, extension);
        if (ctx->body_eq_count > eqs_before_ext) {
            const AstDecl *d = ctx->typedefs[*owner].ast_decl;
            if (d && d->kind != DECL_TYPEALIAS) tc_apply_body_bounds(ctx, &d->as.type_decl.where_clause);
        }
        if (ctx->typedefs[*owner].kind == TC_NOM_PROTOCOL) {
            ctx->fixed_self = NULL;
            uint32_t idx = constrained_self(ctx, *owner, extension, where);
            assume_protocol(ctx, instance, *owner, 0);
            if (idx != *owner) {
                instance = tc_mk_nominal(ctx, sv_empty(), sv_from_cstr("Self"), NULL, 0, idx);
                /* The signature and the body refer to the same Self, including inside a callback type. */
                if (ctx->opts.image) {
                    ctx->fixed_self = instance;
                    carry_self_members(ctx, *owner, idx);
                }
                *owner = idx;
                assume_protocol(ctx, instance, idx, 0);
                if (ctx->opts.image) join_self_members(ctx, idx);
            }
            if (!ctx->opts.image) assume_same_names(ctx, instance, *owner);
            if (defer_gens) (void)tc_push_gen_params(ctx, gens, gen_count);
            const AstWhereClause *self_clauses[] = {extension, where};
            for (unsigned c = 0; c < 2u; ++c)
                for (uint32_t i = 0; self_clauses[c] && i < self_clauses[c]->req_count; ++i) {
                    const AstGenericReq *r = &self_clauses[c]->reqs[i];
                    if (r->kind != REQ_SAME_TYPE || !r->lhs || r->lhs->kind != TYPE_SELF) continue;
                    TcType *fixed = tc_resolve_ast_type(ctx, r->rhs);
                    uint32_t def = tc_get_type_def_for_type(ctx, fixed);
                    if (def == TC_NO_INDEX && ctx->opts.image && tc_resolve(ctx, fixed)->kind == TC_TY_GEN_PARAM)
                        tc_body_equal(ctx, tc_resolve(ctx, fixed), instance);
                    if (def == TC_NO_INDEX) continue;
                    instance = fixed;
                    *owner = def;
                    if (ctx->opts.image) ctx->fixed_self = fixed;
                }
        } else if (defer_gens) (void)tc_push_gen_params(ctx, gens, gen_count);
    } else {
        tc_apply_body_bounds(ctx, extension);
    }
    TcType *fixed = ctx->opts.image ? tc_image_fixed_self(ctx, instance) : NULL;
    uint32_t def = fixed ? tc_get_type_def_for_type(ctx, fixed) : TC_NO_INDEX;
    if (def != TC_NO_INDEX) {
        instance = fixed;
        *owner = def;
        ctx->fixed_self = fixed;
    } else if (fixed) {
        tc_body_equal(ctx, fixed, instance);
    }
    ctx->cur_self_type = instance;
    tc_apply_body_bounds(ctx, where);
    /* The bounds of parameters say something about their dependent members too. */
    for (uint32_t i = 0, direct = ctx->active_gen_count; i < direct; ++i) {
        TcGenParamInfo gp = ctx->active_gens[i];
        tc_find_bound(ctx, gp.constraint);
        if (!gp.constraint) continue;
        /* A same-type constraint on the root may have resolved an associated
         * type without an explicit equality for the member itself. */
        if (ctx->body_eq_count && gp.id < ctx->gen_slot_cap && ctx->gen_slots[gp.id].projection) {
            TcType *member = ctx->gen_slots[gp.id].projection->type;
            TcType *concrete = tc_apply_body_eqs(ctx, member);
            if (concrete != member) imply_bound(ctx, concrete, gp.constraint, 0);
        }
        assume_bound(ctx, tc_mk_gen(ctx, gp.name, gp.id), gp.constraint, 0);
        if (ctx->opts.image) tc_image_join_classes(ctx, tc_mk_gen(ctx, gp.name, gp.id));
        const AstType *parts[16];                                /* `C: Keyed<T>`: T is what the class asks for */
        uint32_t count = tc_bound_parts(ctx, gp.constraint, parts, 0, 16u);
        for (uint32_t k = 0; k < count; ++k) {
            if (parts[k]->kind != TYPE_NAMED || !parts[k]->as.named.generic_arg_count) continue;
            uint32_t idx = bound_def(ctx, parts[k]->as.named.name.name);
            if (idx != TC_NO_INDEX && ctx->typedefs[idx].kind == TC_NOM_CLASS)
                assume_type(ctx, bound_type(ctx, gp.id, parts[k], parts[k]), 0);
        }
    }
    assume_classes(ctx);
    instance = tc_body_type(ctx, instance);
    ctx->cur_self_type = saved->self;
    ctx->cur_owner_idx = saved->owner;
    return meta ? tc_mk_meta(ctx, instance) : instance;
}

/* `subject` stands where a type asks for `bound`. A container has a protocol
 * of this kind when its elements have it. */
static void imply_bound(TcContext *ctx, TcType *subject, const AstType *bound, unsigned depth) {
    subject = subject && depth < 8u ? tc_resolve(ctx, subject) : NULL;
    if (!subject) return;
    if (subject->kind == TC_TY_GEN_PARAM) {
        tc_find_bound(ctx, bound);
        body_bound(ctx, subject, bound);
        return;
    }
    StrView sendable = sv_from_cstr("Sendable");
    if (subject->kind == TC_TY_ARRAY || subject->kind == TC_TY_OPTIONAL) {
        static const char *const passed[] = {"Sendable", "Equatable", "Hashable", "Codable", "Encodable", "Decodable"};
        for (size_t i = 0; i < sizeof(passed) / sizeof(*passed); ++i)
            if (tc_entails_bound(ctx, bound, sv_from_cstr(passed[i])))
                imply_bound(ctx, subject->as.inner, named_bound(ctx, sv_from_cstr(passed[i])), depth + 1u);
    } else if (subject->kind == TC_TY_TUPLE && tc_entails_bound(ctx, bound, sendable)) {
        for (uint32_t i = 0; i < subject->as.tuple.count; ++i)
            imply_bound(ctx, subject->as.tuple.elems[i].type, named_bound(ctx, sendable), depth + 1u);
    } else if (subject->kind == TC_TY_NOMINAL || subject->kind == TC_TY_DICT || subject->kind == TC_TY_SET) {
        assume_condition(ctx, subject, bound, depth);
        if (!tc_entails_bound(ctx, bound, sendable)) return;
        if (subject->kind == TC_TY_NOMINAL && sv_eq_cstr(subject->as.nominal.name, "Self")) ctx->self_sendable = true;
        /* A conditional conformance can constrain just some of the arguments.
         * An unconditional one says nothing about them. */
        if (!ctx->opts.image) return;
        uint32_t tid = tc_get_type_def_for_type(ctx, subject), proto = bound_def(ctx, sendable);
        SdkDeclId id = tc_image_id(ctx, tid), wanted = tc_image_id(ctx, proto);
        SdkConformance c;
        SdkDecl by;
        if (id == SDK_NONE || wanted == SDK_NONE || !sdk_find_conformance(ctx->opts.image, id, wanted, &c) ||
            !c.is_conditional || c.is_unavailable || !sdk_decl(ctx->opts.image, c.decl, &by) ||
            tc_image_reads_module(ctx, by.module) != TC_IMAGE_YES) return;
        const TcImageRules *rules = tc_image_added_rules(ctx, c.decl, tid);
        TcSubst sub = {.self_type = subject};
        tc_bind_type_args(ctx, &sub, subject, tid);
        for (uint32_t i = 0; rules && i < rules->count; ++i) {
            const TcImageRule *r = &rules->items[i];
            if (r->kind == SDK_REQ_CONFORMS && r->def == proto)
                imply_bound(ctx, tc_subst(ctx, r->subject, &sub, 0), named_bound(ctx, sendable), depth + 1u);
        }
    }
}

/* A function that takes or returns Box<T> requires of T what Box does,
 * without saying so. */
static void assume_type(TcContext *ctx, TcType *type, unsigned depth) {
    type = type && depth < 8u ? tc_resolve(ctx, type) : NULL;
    if (!type) return;
    switch (type->kind) {
        case TC_TY_ARRAY: case TC_TY_OPTIONAL: case TC_TY_METATYPE:
            assume_type(ctx, type->as.inner, depth + 1u);
            break;
        case TC_TY_SET:
            imply_bound(ctx, type->as.inner, named_bound(ctx, sv_from_cstr("Hashable")), 0);
            assume_type(ctx, type->as.inner, depth + 1u);
            break;
        case TC_TY_DICT:
            imply_bound(ctx, type->as.dict.key, named_bound(ctx, sv_from_cstr("Hashable")), 0);
            assume_type(ctx, type->as.dict.key, depth + 1u);
            assume_type(ctx, type->as.dict.val, depth + 1u);
            break;
        case TC_TY_TUPLE:
            for (uint32_t i = 0; i < type->as.tuple.count; ++i) assume_type(ctx, type->as.tuple.elems[i].type, depth + 1u);
            break;
        case TC_TY_FUNC:
            for (uint32_t i = 0; i < type->as.func.param_count; ++i) assume_type(ctx, type->as.func.params[i].type, depth + 1u);
            assume_type(ctx, type->as.func.ret, depth + 1u);
            break;
        case TC_TY_NOMINAL: {
            uint32_t tid = type->as.nominal.type_def_idx;
            const AstWhereClause *where = NULL;
            TcSubst sub = {.self_type = type};
            for (uint32_t i = 0; tid < ctx->typedef_count && i < type->as.nominal.type_arg_count; ++i) {
                const TcTypeDef *td = &ctx->typedefs[tid];
                const AstDecl *d = td->ast_decl;
                TcType *arg = type->as.nominal.type_args[i];
                assume_type(ctx, arg, depth + 1u);
                td = &ctx->typedefs[tid];
                if (!d && ctx->opts.image) d = sdk_ast(ctx->opts.image, tc_image_id(ctx, tid));
                if (!d || d->kind == DECL_TYPEALIAS || i >= td->gen_param_count) continue;
                TcGenParamInfo gp = td->gen_params[i];
                imply_argument_bound(ctx, arg, gp.constraint, 0);
                tc_subst_add(&sub, gp.id, arg);
                where = &d->as.type_decl.where_clause;
            }
            if (where) assume_clause(ctx, tid, where, &sub, depth);
            break;
        }
        default: break;
    }
}

/* `infers`: the function has parameters or a clause of its own. Without them its signature is the one of the type or extension
 * around it, and `func box() -> Box<T>` is an error where Box asks more of T than they say. */
void tc_assume_signature(TcContext *ctx, const TcFuncParamInfo *params, uint32_t count, TcType *ret, bool infers) {
    for (uint32_t i = 0; infers && i < count; ++i) assume_type(ctx, params[i].type, 0);
    if (infers) assume_type(ctx, ret, 0);
    const AstType *parts[16];
    for (uint32_t i = 0, all = ctx->opts.image ? ctx->active_gen_count : 0; i < all; ++i)
        for (uint32_t k = 0, n = ctx->active_gens[i].constraint ? tc_bound_parts(ctx, ctx->active_gens[i].constraint, parts, 0, 16u) : 0; k < n; ++k)
            assume_type(ctx, bounding_class(ctx, parts[k]), 0);
}

void tc_leave_bounds(TcContext *ctx, const TcBodyScope *saved) {
    ctx->body_rules = saved->rules;
    ctx->body_eq_count = saved->eqs;
    ctx->bound_home_count = saved->homes;
    ctx->assumed_count = saved->assumed;
    ctx->fixed_self = saved->fixed_self;
    ctx->self_where = saved->self_where;
    ctx->self_sendable = saved->self_sendable;
    ctx->self_sendable_metatype = saved->self_sendable_metatype;
    ctx->self_object = saved->self_object;
    ctx->cur_self_type = saved->self;
    ctx->cur_owner_idx = saved->owner;
    for (uint32_t i = 0; i < saved->gens; ++i) ctx->active_gens[i].constraint = saved->bounds[i];
    tc_pop_gen_params(ctx, saved->gens);
}

/* ---- Superclasses ---- */

/* The superclass written in a class declaration, with its arguments. */
TcType *tc_superclass(TcContext *ctx, uint32_t idx) {
    const AstDecl *d = ctx->typedefs[idx].ast_decl;
    if (ctx->typedefs[idx].superclass_read || !d || d->kind != DECL_CLASS) return ctx->typedefs[idx].superclass;
    ctx->typedefs[idx].superclass_read = true;
    TcType *super = NULL;
    TcTypeScope saved = {ctx->cur_self_type, ctx->cur_owner_idx, ctx->active_gen_count, ctx->in_extension};
    uint32_t file = ctx->cur_file;
    bool silent = ctx->silent, failed = ctx->spec_had_error;
    ctx->cur_file = ctx->typedefs[idx].file;
    ctx->silent = true; /* a bad clause was reported where it was read first */
    const TcTypeDef *td = &ctx->typedefs[idx];
    uint32_t outer = td->parent ? td->parent - 1u : td->lexical ? td->lexical - 1u : TC_NO_INDEX;
    ctx->cur_self_type = outer != TC_NO_INDEX ? tc_build_owner_self_type(ctx, &ctx->typedefs[outer], outer) : NULL;
    ctx->cur_owner_idx = outer;
    ctx->in_extension = false;
    tc_push_gen_params(ctx, td->gen_params, td->gen_param_count);
    for (uint32_t i = 0; i < d->as.type_decl.inherit_count && !super; ++i) {
        TcType *ty = tc_unwrap_alias(ctx, tc_resolve_ast_type(ctx, d->as.type_decl.inherits[i]));
        if (ty->kind == TC_TY_NOMINAL && ty->as.nominal.type_def_idx < ctx->typedef_count &&
            ty->as.nominal.type_def_idx != idx && ctx->typedefs[ty->as.nominal.type_def_idx].kind == TC_NOM_CLASS)
            super = ty;
    }
    tc_leave_type(ctx, &saved);
    ctx->cur_file = file;
    ctx->silent = silent;
    ctx->spec_had_error = failed;
    return ctx->typedefs[idx].superclass = super;
}

/* The class that bounds a type parameter, the most derived one if there are several. `match` also
 * notes what the others say about its arguments. */
static TcType *bound_class(TcContext *ctx, uint32_t id, const AstType *bound, bool match) {
    const AstType *parts[16];
    TcType *best = NULL;
    uint32_t count = tc_bound_parts(ctx, bound, parts, 0, 16u);
    for (uint32_t k = 0; k < count; ++k) {
        uint32_t idx = parts[k]->kind == TYPE_NAMED ? tc_find_typedef_idx(ctx, parts[k]->as.named.name.name) : TC_NO_INDEX;
        if (idx == TC_NO_INDEX || ctx->typedefs[idx].kind != TC_NOM_CLASS) continue;
        TcType *type = tc_unwrap_alias(ctx, bound_type(ctx, id, parts[k], parts[k]));
        uint32_t have = best ? tc_get_type_def_for_type(ctx, best) : TC_NO_INDEX;
        TcType *super = have == TC_NO_INDEX || type->kind != TC_TY_NOMINAL ? NULL : tc_as_superclass(ctx, type, have);
        if (match && super) tc_body_match(ctx, super, best, 0);
        else if (match && best && (super = tc_as_superclass(ctx, best, idx))) tc_body_match(ctx, super, type, 0);
        if (!best || (super && have != idx && tc_as_superclass(ctx, type, have))) best = type;
    }
    return best;
}

/* View a class type as one of its superclasses: IntBox as Box<Int>. */
TcType *tc_as_superclass(TcContext *ctx, TcType *ty, uint32_t target) {
    ty = tc_unwrap_alias(ctx, tc_resolve(ctx, ty));
    for (unsigned depth = 0; depth < 32u; ++depth) {
        TcType *bound = ctx->opts.image ? tc_image_class_bound(ctx, ty) : NULL;
        if (bound) ty = tc_unwrap_alias(ctx, tc_resolve(ctx, bound));
        uint32_t idx = tc_get_type_def_for_type(ctx, ty);
        if (idx >= ctx->typedef_count || ctx->typedefs[idx].kind != TC_NOM_CLASS) return NULL;
        if (ty->kind == TC_TY_GEN_PARAM) {
            const AstType *bound = NULL;
            for (uint32_t i = ctx->active_gen_count; i && !bound; --i)
                if (ctx->active_gens[i - 1u].id == ty->as.gen_param.id) bound = ctx->active_gens[i - 1u].constraint;
            ty = bound ? bound_class(ctx, ty->as.gen_param.id, bound, false) : NULL;
            if (!ty) return NULL;
            continue;
        }
        if (idx == target) return ty;
        /* Source declarations use the full substitution list even with an image loaded. */
        if (ctx->opts.image && (tc_image_id(ctx, idx) != SDK_NONE || ctx->typedefs[idx].is_from_rmod)) {
            TcType *above = tc_image_superclass(ctx, ty, idx);
            if (!above) return NULL;
            ty = tc_unwrap_alias(ctx, tc_resolve(ctx, above));
            continue;
        }
        TcType *super = tc_superclass(ctx, idx);
        if (!super || super->kind == TC_TY_ERROR) return NULL;
        TcSubst sub = {.self_type = ctx->opts.image ? ty : NULL};
        tc_bind_type_args(ctx, &sub, ty, idx);
        ty = tc_unwrap_alias(ctx, tc_resolve(ctx, tc_subst(ctx, super, &sub, 0)));
    }
    return NULL;
}

/* The receiver as the class that declares `m`, when that class is generic. */
TcType *tc_declaring_class(TcContext *ctx, TcType *receiver, const TcMemberDef *m) {
    if (!receiver || m->owner_type_idx >= ctx->typedef_count) return NULL;
    const TcTypeDef *td = &ctx->typedefs[m->owner_type_idx];
    if (td->kind != TC_NOM_CLASS || !td->gen_param_count || (!td->ast_decl && !td->image_id)) return NULL;
    receiver = tc_unwrap_alias(ctx, tc_resolve(ctx, receiver));
    if (receiver->kind == TC_TY_NOMINAL && receiver->as.nominal.type_def_idx == m->owner_type_idx) return NULL;
    return tc_as_superclass(ctx, receiver, m->owner_type_idx);
}

/* The table writes the primary associated types of a protocol as its
 * parameters. For a value of type T: P they are T.Element and so on. */
void tc_receiver_args(TcContext *ctx, TcType *receiver, uint32_t tid, TcTypeArgs *args) {
    tc_extract_type_args(ctx, receiver, args);
    if (args->count || !receiver || tid >= ctx->typedef_count ||
        ctx->typedefs[tid].kind != TC_NOM_PROTOCOL || ctx->typedefs[tid].ast_decl) return;
    receiver = tc_unwrap_alias(ctx, tc_resolve(ctx, receiver));
    if (receiver->kind != TC_TY_GEN_PARAM) return;
    uint32_t n = ctx->typedefs[tid].gen_param_count;
    TcType **items = n <= 2u ? args->pair : ARENA_ALLOC_N(&ctx->arena, TcType *, n);
    for (uint32_t i = 0; i < n; ++i) {
        items[i] = tc_project_type(ctx, receiver, ctx->typedefs[tid].gen_params[i].name);
        if (!items[i]) items[i] = tc_mk_unknown(ctx);
    }
    args->items = items;
    args->count = n;
}

/* An inherited member uses the parameters of its superclass. */
void tc_receiver_subst(TcContext *ctx, TcSubst *sub, TcType *receiver, uint32_t tid, const TcMemberDef *m) {
    TcType *super = tc_declaring_class(ctx, receiver, m);
    *sub = (TcSubst){.self_type = receiver};
    if (super) tid = m->owner_type_idx;
    TcTypeArgs args;
    tc_receiver_args(ctx, super ? super : receiver, tid, &args);
    for (uint32_t i = 0; i < args.count && i < ctx->typedefs[tid].gen_param_count; ++i)
        tc_subst_add(sub, ctx->typedefs[tid].gen_params[i].id, args.items[i]);
}

static const TcImageRules *specialize_rules(TcContext *ctx, const TcImageRules *rules, TcSubst *sub) {
    if (!rules || !rules->count) return rules;
    TcImageRules *own = ARENA_ALLOC(&ctx->arena, TcImageRules);
    TcImageRule *items = ARENA_ALLOC_N(&ctx->arena, TcImageRule, rules->count);
    *own = *rules;
    for (uint32_t i = 0; i < rules->count; ++i) {
        items[i] = rules->items[i];
        if (items[i].subject) items[i].subject = tc_subst(ctx, items[i].subject, sub, 0);
        if (items[i].other) items[i].other = tc_subst(ctx, items[i].other, sub, 0);
    }
    own->items = items;
    return own;
}

/* Substitute the arguments of `super` into the inherited signature. Even init() can have class requirements. */
static void specialize_params(TcContext *ctx, TcMemberDef *m, TcType *super) {
    if (!super || (!m->param_count && !m->rules) || super->kind != TC_TY_NOMINAL) return;
    TcSubst sub = {0};
    tc_bind_type_args(ctx, &sub, super, super->as.nominal.type_def_idx);
    if (!sub.count) return;
    TcFuncParamInfo *params = tc_alloc_params(ctx, m->param_count);
    for (uint32_t i = 0; i < m->param_count; ++i) {
        params[i] = m->params[i];
        params[i].type = tc_subst(ctx, params[i].type, &sub, 0);
    }
    m->params = params;
    m->rules = specialize_rules(ctx, m->rules, &sub);
}

/* An initializer inherited by a subclass takes the arguments that the class
 * declaration gives its superclass. With an image that can be any class above. */
void tc_inherit_signature(TcContext *ctx, TcMemberDef *m, uint32_t subclass) {
    specialize_params(ctx, m, ctx->opts.image
        ? tc_as_superclass(ctx, tc_build_owner_self_type(ctx, &ctx->typedefs[subclass], subclass), m->owner_type_idx)
        : tc_superclass(ctx, subclass));
}

/* The parameters of a method declared some levels above a class, written
 * with the arguments that the class gives to that superclass. */
void tc_seen_from_subclass(TcContext *ctx, TcMemberDef *m, uint32_t subclass) {
    if (m->owner_type_idx >= ctx->typedef_count || m->owner_type_idx == subclass ||
        !ctx->typedefs[m->owner_type_idx].gen_param_count) return;
    TcType *self = tc_build_owner_self_type(ctx, &ctx->typedefs[subclass], subclass);
    specialize_params(ctx, m, tc_as_superclass(ctx, self, m->owner_type_idx));
}

/* The type of a property that the current type may inherit. */
TcType *tc_inherited_type(TcContext *ctx, const TcMemberDef *m) {
    TcType *self = ctx->cur_self_type;
    if (self && self->kind == TC_TY_METATYPE) self = self->as.inner;
    if (!m->type || !tc_declaring_class(ctx, self, m)) return m->type;
    TcSubst sub;
    tc_receiver_subst(ctx, &sub, self, m->owner_type_idx, m);
    return tc_subst(ctx, m->type, &sub, 0);
}
