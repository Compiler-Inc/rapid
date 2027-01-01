#define _POSIX_C_SOURCE 200809L

#include "typecheck_image.h"

/* Type names in their lexical context: nested and local types, aliases,
 * names inherited from a superclass or protocol, and written arguments. */

void tc_enter_type(TcContext *ctx, uint32_t tid, TcTypeScope *saved) {
    *saved = (TcTypeScope){ctx->cur_self_type, ctx->cur_owner_idx, ctx->active_gen_count, ctx->in_extension};
    ctx->cur_self_type = tc_build_owner_self_type(ctx, &ctx->typedefs[tid], tid);
    ctx->cur_owner_idx = tid;
    ctx->in_extension = false;
    tc_push_gen_params(ctx, ctx->typedefs[tid].gen_params, ctx->typedefs[tid].gen_param_count);
}

void tc_leave_type(TcContext *ctx, const TcTypeScope *saved) {
    ctx->cur_self_type = saved->self;
    ctx->cur_owner_idx = saved->owner;
    ctx->in_extension = saved->in_extension;
    tc_pop_gen_params(ctx, saved->gens);
}

uint32_t tc_typedef_of_decl(const TcContext *ctx, const AstDecl *d) {
    StrView name = d->kind == DECL_TYPEALIAS ? d->as.alias_decl.name.name : d->as.type_decl.name.name;
    for (uint32_t i = tc_first_in_bucket(ctx, name); i; i = ctx->typedefs[i - 1u].next_named)
        if (ctx->typedefs[i - 1u].ast_decl == d) return i - 1u;
    return TC_NO_INDEX;
}

/* Whether a type of this module has this name, at any level. */
bool tc_source_declares_type(const TcContext *ctx, StrView name) {
    for (uint32_t i = tc_first_in_bucket(ctx, name); i; i = ctx->typedefs[i - 1u].next_named)
        if (ctx->typedefs[i - 1u].ast_decl && sv_eq(tc_last_name(ctx->typedefs[i - 1u].name), name)) return true;
    return false;
}

static uint32_t outer_owner(const TcContext *ctx, uint32_t tid) {
    const TcTypeDef *td = &ctx->typedefs[tid];
    uint32_t next = td->parent ? td->parent : td->lexical;
    return next ? next - 1u : TC_NO_INDEX;
}

/* The next type around a position in `tid`. An extension A.B {} stands at the top of its file, so
 * code in it sees the names of B and not those of A. `extension` says whether the position is in
 * an extension of `tid`, and then whether the declaration of `tid` is in one of the result. */
static uint32_t scope_around(const TcContext *ctx, uint32_t tid, bool *extension) {
    if (*extension) return TC_NO_INDEX;
    *extension = ctx->typedefs[tid].in_extension;
    return outer_owner(ctx, tid);
}

/* Enter the scope in which `tid` itself is declared. */
static void enter_scope_around(TcContext *ctx, uint32_t tid) {
    uint32_t outer = outer_owner(ctx, tid);
    if (outer == TC_NO_INDEX) return;
    tc_enter_type(ctx, outer, &(TcTypeScope){0});
    ctx->in_extension = ctx->typedefs[tid].in_extension;
}

/* `typealias Table = Dictionary` or `typealias P = O<Int>.I` renames a generic
 * type without choosing its own arguments. Such an alias has no target type of its own. */
static uint32_t generic_target(TcContext *ctx, const AstDecl *d, TcType **out_owner) {
    if (out_owner) *out_owner = NULL;
    const AstType *at = d->as.alias_decl.aliased_type;
    if (!at || at->kind != TYPE_NAMED || at->as.named.generic_arg_count) return TC_NO_INDEX;
    TcPrimKind pk;
    if (!at->as.named.base && tc_lookup_prim_kind(at->as.named.name.name, &pk)) return TC_NO_INDEX;
    TcNameRef named;
    TcType *owner = NULL;
    if (!tc_lookup_written_type(ctx, at, &named, &owner) || named.tid >= ctx->typedef_count) return TC_NO_INDEX;
    const TcTypeDef *to = &ctx->typedefs[named.tid];
    if (to->kind == TC_NOM_PROTOCOL || to->gen_param_count <= to->outer_gens ||
        tc_gen_is_active(ctx, to->gen_params[to->gen_param_count - 1u].id)) return TC_NO_INDEX;
    if (owner && to->outer_gens && out_owner) *out_owner = owner;
    return named.tid;
}

static uint32_t sdk_unbound_alias(TcContext *ctx, uint32_t tid) {
    const TcTypeDef *td = &ctx->typedefs[tid];
    if (!td->image_id || !ctx->opts.image) return TC_NO_INDEX;
    const AstDecl *d = sdk_ast(ctx->opts.image, td->image_id);
    const AstType *at = d && d->kind == DECL_TYPEALIAS ? d->as.alias_decl.aliased_type : NULL;
    if (!at || at->kind != TYPE_NAMED || at->as.named.generic_arg_count) return TC_NO_INDEX;
    SdkDeclId to_id = sdk_type_decl(ctx->opts.image, at);
    uint32_t to_tid = to_id != SDK_NONE ? tc_image_typedef(ctx, to_id) : TC_NO_INDEX;
    if (to_tid == TC_NO_INDEX) return TC_NO_INDEX;
    const TcTypeDef *to = &ctx->typedefs[to_tid];
    if (to->kind == TC_NOM_PROTOCOL || to->outer_gens || to->gen_param_count <= to->outer_gens ||
        tc_gen_is_active(ctx, to->gen_params[to->gen_param_count - 1u].id)) return TC_NO_INDEX;
    return to_tid;
}

static uint32_t unbound_alias_with_owner(TcContext *ctx, uint32_t tid, TcType **out_owner) {
    const TcTypeDef *td = &ctx->typedefs[tid];
    const AstDecl *d = td->ast_decl;
    if (td->kind != TC_NOM_TYPEALIAS || td->resolving || td->gen_param_count > td->outer_gens) return TC_NO_INDEX;
    if (!d) {
        if (out_owner) *out_owner = NULL;
        return sdk_unbound_alias(ctx, tid);
    }
    if (d->kind != DECL_TYPEALIAS) return TC_NO_INDEX;
    TcTypeScope saved = {ctx->cur_self_type, ctx->cur_owner_idx, ctx->active_gen_count, ctx->in_extension};
    ctx->cur_self_type = NULL;
    ctx->cur_owner_idx = TC_NO_INDEX;
    enter_scope_around(ctx, tid);
    ctx->typedefs[tid].resolving = true;
    uint32_t target = generic_target(ctx, d, out_owner);
    ctx->typedefs[tid].resolving = false;
    tc_leave_type(ctx, &saved);
    return target;
}

static uint32_t unbound_alias(TcContext *ctx, uint32_t tid) {
    return unbound_alias_with_owner(ctx, tid, NULL);
}

/* `typealias Table = Row where Key == Int` stands for something only where Key is Int. */
static TcType *with_equalities(TcContext *ctx, TcType *type, const AstWhereClause *where) {
    TcSubst sub = {0};
    for (uint32_t i = 0; where && i < where->req_count; ++i) {
        const AstGenericReq *r = &where->reqs[i];
        uint32_t id;
        if (r->kind == REQ_SAME_TYPE && r->lhs && r->lhs->kind == TYPE_NAMED && !r->lhs->as.named.base &&
            tc_lookup_active_gen(ctx, r->lhs->as.named.name.name, &id))
            tc_subst_add(&sub, id, tc_resolve_ast_type(ctx, r->rhs));
    }
    return sub.count ? tc_subst(ctx, type, &sub, 0) : type;
}

/* Only a function can infer bounds from aliases in its signature. Suspend that inference while resolving
 * a referenced alias declaration, which must state its own requirements. */
TcType *tc_signature_type(TcContext *ctx, const AstType *at, TcGenParamInfo *gps, uint32_t count) {
    TcSigBounds around = ctx->signature_bounds;
    ctx->signature_bounds = (TcSigBounds){gps, count};
    TcType *type = tc_resolve_ast_type(ctx, at);
    ctx->signature_bounds = around;
    return type;
}

/* An alias can be used before the pass that resolves aliases reaches it,
 * so its target is resolved on first use, in the context of its owner. */
TcType *tc_alias_target(TcContext *ctx, uint32_t tid) {
    const TcTypeDef *td = &ctx->typedefs[tid];
    const AstDecl *d = td->ast_decl;
    /* `Module.Name`: whoever asks first reads it. */
    if (!d && td->kind == TC_NOM_TYPEALIAS && td->image_id && ctx->opts.image) return tc_image_alias_target(ctx, tid);
    if (td->alias_target || td->kind != TC_NOM_TYPEALIAS || !d || d->kind != DECL_TYPEALIAS || td->resolving)
        return td->alias_target;
    if (unbound_alias(ctx, tid) != TC_NO_INDEX) return NULL;
    td = &ctx->typedefs[tid];
    bool open = ctx->open_type_args;
    ctx->open_type_args = false;
    ctx->typedefs[tid].resolving = true;
    TcTypeScope saved = {ctx->cur_self_type, ctx->cur_owner_idx, ctx->active_gen_count, ctx->in_extension};
    uint32_t file = ctx->cur_file;
    ctx->cur_file = td->file;
    ctx->cur_self_type = NULL;
    ctx->cur_owner_idx = TC_NO_INDEX;
    enter_scope_around(ctx, tid);
    td = &ctx->typedefs[tid];
    tc_push_gen_params(ctx, td->gen_params, td->gen_param_count);
    TcType *target = tc_signature_type(ctx, d->as.alias_decl.aliased_type, NULL, 0);
    tc_leave_type(ctx, &saved);
    ctx->cur_file = file;
    ctx->open_type_args = open;
    ctx->typedefs[tid].resolving = false;
    return ctx->typedefs[tid].alias_target = target;
}

/* A type in the inheritance clause of `tid` or of an extension of it: written around that, with its parameters known. */
TcType *tc_clause_type(TcContext *ctx, uint32_t tid, const AstType *at, uint32_t file, bool in_extension) {
    TcAside aside;
    tc_step_aside(ctx, &aside);
    ctx->cur_file = file;
    if (!in_extension) enter_scope_around(ctx, tid);
    tc_push_gen_params(ctx, ctx->typedefs[tid].gen_params, ctx->typedefs[tid].gen_param_count);
    TcType *type = tc_resolve_ast_type(ctx, at);
    tc_step_back(ctx, &aside);
    return type;
}

static bool is_bare(TcContext *ctx, const AstType *at, uint32_t steps) {
    if (at->kind != TYPE_NAMED) return at->kind == TYPE_COMPOSITION || at->kind == TYPE_ANY;
    TcNameRef found;
    TcType *owner;
    const bool in_swift = !at->as.named.base ||
                          (at->as.named.base->kind == TYPE_NAMED && !at->as.named.base->as.named.base &&
                           sv_eq_cstr(at->as.named.base->as.named.name.name, "Swift"));
    if (in_swift && (sv_eq_cstr(at->as.named.name.name, "Any") || sv_eq_cstr(at->as.named.name.name, "AnyObject")))
        return true;
    if (!steps || !tc_lookup_written_type(ctx, at, &found, &owner)) return false;
    const AstDecl *alias = found.decl;
    const uint32_t tid = found.tid;
    if (tid >= ctx->typedef_count) return alias && alias->kind == DECL_TYPEALIAS && is_bare(ctx, alias->as.alias_decl.aliased_type, steps - 1u);
    const TcTypeDef *td = &ctx->typedefs[tid];
    alias = td->ast_decl;
    if (td->kind != TC_NOM_TYPEALIAS || !alias || alias->kind != DECL_TYPEALIAS) return td->kind == TC_NOM_PROTOCOL;
    TcTypeScope saved = {ctx->cur_self_type, ctx->cur_owner_idx, ctx->active_gen_count, ctx->in_extension};
    const uint32_t file = ctx->cur_file;
    ctx->cur_file = td->file;
    ctx->cur_self_type = NULL;
    ctx->cur_owner_idx = TC_NO_INDEX;
    enter_scope_around(ctx, tid);
    tc_push_gen_params(ctx, ctx->typedefs[tid].gen_params, ctx->typedefs[tid].gen_param_count);
    const bool bare = is_bare(ctx, alias->as.alias_decl.aliased_type, steps - 1u);
    tc_leave_type(ctx, &saved);
    ctx->cur_file = file;
    return bare;
}

bool tc_is_bare_protocol(TcContext *ctx, const AstType *at) { return is_bare(ctx, at, 32u); }

bool tc_alias_fixes_owner(const TcContext *ctx, uint32_t owner, StrView name) {
    const TcTypeDef *td = &ctx->typedefs[owner];
    const TcAssociated *a = td->gen_param_count ? tc_lookup_associated(td, name) : NULL;
    if (!a || a->decl->kind != DECL_TYPEALIAS) return false;
    const AstWhereClause *clauses[] = {a->where, &a->decl->as.alias_decl.where_clause};
    for (uint32_t p = 0; p < td->gen_param_count; ++p) {
        bool fixed = false;
        for (unsigned c = 0; c < 2; ++c)
            for (uint32_t i = 0; clauses[c] && i < clauses[c]->req_count; ++i) {
                const AstGenericReq *r = &clauses[c]->reqs[i];
                fixed |= r->kind == REQ_SAME_TYPE && r->lhs && r->lhs->kind == TYPE_NAMED && !r->lhs->as.named.base &&
                         sv_eq(r->lhs->as.named.name.name, td->gen_params[p].name);
            }
        if (!fixed) return false;
    }
    return true;
}

TcType *tc_associated_type(TcContext *ctx, uint32_t owner, TcAssociated *a) {
    if (a->type || a->resolving || a->generic || a->decl->kind != DECL_TYPEALIAS) return a->type;
    a->resolving = true;
    bool open = ctx->open_type_args;
    ctx->open_type_args = false;
    TcTypeScope saved;
    const AstWhereClause *around = ctx->self_where;
    ++ctx->resolving_names;
    ctx->self_where = a->where;
    const uint32_t file = ctx->cur_file;
    tc_enter_type(ctx, owner, &saved);
    ctx->cur_file = a->file;
    ctx->in_extension = a->in_extension;
    TcBodyScope bounds;
    uint32_t bound_owner = owner;
    const bool has_where = a->where && a->where->req_count;
    if (has_where) (void)tc_enter_bounds(ctx, &bounds, ctx->cur_self_type, &bound_owner, a->where, NULL, 0, NULL);
    TcType *generic_owner = NULL;
    uint32_t generic = generic_target(ctx, a->decl, &generic_owner);
    TcType *target = generic == TC_NO_INDEX ? tc_resolve_ast_type(ctx, a->decl->as.alias_decl.aliased_type) : NULL;
    if (target) target = with_equalities(ctx, with_equalities(ctx, target, a->where), &a->decl->as.alias_decl.where_clause);
    if (has_where) tc_leave_bounds(ctx, &bounds);
    a->generic = generic == TC_NO_INDEX ? 0 : generic + 1u;
    a->generic_owner = generic_owner;
    tc_leave_type(ctx, &saved);
    ctx->cur_file = file;
    ctx->self_where = around;
    --ctx->resolving_names;
    ctx->open_type_args = open;
    a->resolving = false;
    return a->type = target;
}

/* The type declared inside `owner` itself, or TC_NO_INDEX. */
uint32_t tc_child_type(const TcContext *ctx, uint32_t owner, StrView name) {
    StrView outer = ctx->typedefs[owner].name;
    uint32_t best = TC_NO_INDEX;
    for (uint32_t i = tc_first_in_bucket(ctx, name); i; i = ctx->typedefs[i - 1u].next_named) {
        const TcTypeDef *td = &ctx->typedefs[i - 1u];
        bool child = td->parent ? td->parent == owner + 1u && sv_eq(tc_last_name(td->name), name)
                   : !td->is_local && !td->ast_decl && !ctx->typedefs[owner].ast_decl &&
                     td->name.len == outer.len + name.len + 1u && td->name.ptr[outer.len] == '.' &&
                     !memcmp(td->name.ptr, outer.ptr, outer.len) && sv_eq(tc_last_name(td->name), name);
        if (!child) continue;
        if (i - 1u < best && !tc_hidden_nested(ctx, td, owner)) best = i - 1u;
    }
    return best;
}

static bool own_nested_type(TcContext *ctx, uint32_t owner, StrView name, bool inherited, TcNameRef *out,
                            TcType **out_owner) {
    uint32_t best = tc_child_type(ctx, owner, name);
    if (best != TC_NO_INDEX) {
        out->tid = best;
        return true;
    }
    TcAssociated *a = tc_visible_associated(ctx, owner, name);
    if (a && (a->decl->kind == DECL_TYPEALIAS || !inherited)) {
        out->alias = tc_associated_type(ctx, owner, a);
        out->decl = a->decl;
        if (ctx->opts.image && a->decl->kind == DECL_ASSOCIATEDTYPE && ctx->typedefs[owner].kind == TC_NOM_PROTOCOL) {
            TcType *settled = tc_image_project(ctx, tc_image_self(ctx, owner), name);
            if (settled && settled->kind != TC_TY_ERROR) out->alias = settled;
        }
        if (a->generic) {
            *out = (TcNameRef){.tid = a->generic - 1u};
            if (out_owner) *out_owner = a->generic_owner;
        }
        if (out->alias || a->generic) return true;
    }
    return false;
}

/* The case whose associated values `ShareCodingKeys` stands for: the one named share or Share. */
static const AstEnumCaseElem *case_of_keys(const AstDecl *d, StrView name) {
    StrView suffix = sv_from_cstr("CodingKeys");
    if (d->kind != DECL_ENUM || name.len <= suffix.len ||
        memcmp(name.ptr + name.len - suffix.len, suffix.ptr, suffix.len)) return NULL;
    uint32_t n = name.len - suffix.len;
    for (uint32_t i = 0; i < d->as.type_decl.member_count; ++i) {
        const AstDecl *m = d->as.type_decl.members[i];
        for (uint32_t k = 0; m && m->kind == DECL_ENUM_CASE && k < m->as.enum_case.elem_count; ++k) {
            StrView own = m->as.enum_case.elems[k].name.name;
            if (own.len == n && toupper((unsigned char)own.ptr[0]) == name.ptr[0] &&
                !memcmp(own.ptr + 1, name.ptr + 1, n - 1u)) return &m->as.enum_case.elems[k];
        }
    }
    return NULL;
}

/* Whether encode(to:) or init(from:) is left to the compiler. */
static bool derives_coding(const TcTypeDef *td) {
    const AstDecl *d = td->ast_decl;
    bool both = tc_td_declares_protocol(td, sv_from_cstr("Codable"));
    bool encodes = both || tc_td_declares_protocol(td, sv_from_cstr("Encodable"));
    bool decodes = both || tc_td_declares_protocol(td, sv_from_cstr("Decodable"));
    for (uint32_t i = 0; i < d->as.type_decl.member_count; ++i) {
        const AstDecl *m = d->as.type_decl.members[i];
        if (!m || (m->kind != DECL_FUNC && m->kind != DECL_INIT) || m->as.func_decl.param_count != 1u) continue;
        const AstParam *p = &m->as.func_decl.params[0];
        StrView label = p->label.len ? p->label : p->name.name;
        if (m->kind == DECL_INIT) decodes &= !sv_eq_cstr(label, "from");
        else if (sv_eq_cstr(m->as.func_decl.name.name, "encode")) encodes &= !sv_eq_cstr(label, "to");
    }
    for (uint32_t i = 0; i < td->member_count; ++i) {
        const TcMemberDef *m = &td->members[i];
        if (m->param_count != 1u) continue;
        if (m->kind == TC_MEM_INIT) decodes &= !sv_eq_cstr(m->params[0].label, "from");
        else if (sv_eq_cstr(m->name, "encode")) encodes &= !sv_eq_cstr(m->params[0].label, "to");
    }
    return encodes || decodes;
}

static bool stores_value(const AstPatternBinding *b) {
    if (!b->pattern || b->pattern->kind != PAT_IDENT) return false;
    for (uint32_t i = 0; i < b->accessor_count; ++i)
        if (tc_accessor_writes(&b->accessors[i]) || tc_accessor_reads(&b->accessors[i])) return false;
    return !b->has_accessor_block || b->accessor_count || b->init;
}

/* The enum of keys that comes with a derived Codable conformance. It is declared when it is first
 * named, since most programs never do, and from the source, since that can be while the members of
 * the type are read. Returns TC_NO_INDEX for any other name. */
static uint32_t derived_keys(TcContext *ctx, uint32_t owner, StrView name) {
    TcTypeDef td = ctx->typedefs[owner];
    if (!td.ast_decl || (td.kind != TC_NOM_STRUCT && td.kind != TC_NOM_CLASS && td.kind != TC_NOM_ENUM) ||
        tc_is_imported(td.file)) return TC_NO_INDEX;
    const AstEnumCaseElem *one = case_of_keys(td.ast_decl, name);
    if ((!one && !sv_eq_cstr(name, "CodingKeys")) || !derives_coding(&td)) return TC_NO_INDEX;
    uint32_t count = 0, n = 0;
    AstDecl *const *ms = td.ast_decl->as.type_decl.members;
    for (uint32_t i = 0; i < td.ast_decl->as.type_decl.member_count; ++i)
        if (ms[i]) count += ms[i]->kind == DECL_ENUM_CASE ? ms[i]->as.enum_case.elem_count
                          : ms[i]->kind == DECL_VAR || ms[i]->kind == DECL_LET ? ms[i]->as.var_decl.binding_count : 0;
    if (one) count = one->assoc_count;
    AstEnumCaseElem *elems = ARENA_ALLOC_N(&ctx->arena, AstEnumCaseElem, count + 1u);
    for (uint32_t i = 0; one && i < count; ++i) {
        StrView label = one->assoc_params[i].label.len ? one->assoc_params[i].label : one->assoc_params[i].name.name;
        if (!label.len || sv_eq_cstr(label, "_")) label = sv_from_cstr(tc_arena_printf(&ctx->arena, "_%u", i));
        elems[n++] = (AstEnumCaseElem){.name = {.name = label}};
    }
    for (uint32_t i = 0; !one && i < td.ast_decl->as.type_decl.member_count; ++i) {
        const AstDecl *m = ms[i];
        for (uint32_t k = 0; m && m->kind == DECL_ENUM_CASE && k < m->as.enum_case.elem_count; ++k)
            elems[n++] = (AstEnumCaseElem){.name = m->as.enum_case.elems[k].name};
        for (uint32_t k = 0; m && (m->kind == DECL_VAR || m->kind == DECL_LET) && !(m->mods & (MOD_STATIC | MOD_LAZY)) &&
                             k < m->as.var_decl.binding_count; ++k)
            if (stores_value(&m->as.var_decl.bindings[k]))
                elems[n++] = (AstEnumCaseElem){.name = m->as.var_decl.bindings[k].pattern->as.ident};
    }
    AstDecl *cases = ARENA_ALLOC(&ctx->arena, AstDecl), *keys = ARENA_ALLOC(&ctx->arena, AstDecl);
    AstType *protocol = ARENA_ALLOC(&ctx->arena, AstType);
    *cases = (AstDecl){.kind = DECL_ENUM_CASE, .loc = td.ast_decl->loc};
    cases->as.enum_case.elems = elems;
    cases->as.enum_case.elem_count = n;
    *protocol = (AstType){.kind = TYPE_NAMED};
    protocol->as.named.name.name = sv_from_cstr("CodingKey");
    *keys = (AstDecl){.kind = DECL_ENUM, .loc = td.ast_decl->loc};
    keys->as.type_decl.name.name = arena_copy_sv(&ctx->arena, name);
    keys->as.type_decl.inherits = ARENA_ALLOC(&ctx->arena, AstType *);
    keys->as.type_decl.inherits[0] = protocol;
    keys->as.type_decl.inherit_count = 1;
    keys->as.type_decl.members = ARENA_ALLOC(&ctx->arena, AstDecl *);
    keys->as.type_decl.members[0] = cases;
    keys->as.type_decl.member_count = n ? 1u : 0u;
    uint32_t file = ctx->cur_file;
    ctx->cur_file = td.file;
    uint32_t tid = tc_hoist_type_header(ctx, keys, owner);
    tc_set_inherits(ctx, tid);
    tc_hoist_type_members(ctx, tid, keys->as.type_decl.members, keys->as.type_decl.member_count, false);
    ctx->cur_file = file;
    return tid;
}

bool tc_own_nested_type(TcContext *ctx, uint32_t owner, StrView name, TcNameRef *out) {
    *out = (TcNameRef){.tid = TC_NO_INDEX};
    if (own_nested_type(ctx, owner, name, false, out, NULL)) return true;
    out->alias = tc_collection_member(ctx, owner, name);
    return out->alias != NULL;
}

/* `alias` of the class `tid`, as `owner` has it that inherits from a `tid` with arguments of its own. */
static TcType *inherited_alias(TcContext *ctx, uint32_t owner, uint32_t tid, TcType *alias) {
    TcType *super = ctx->opts.image ? tc_as_superclass(ctx, tc_build_owner_self_type(ctx, &ctx->typedefs[owner], owner), tid) : NULL;
    if (!super || super->kind == TC_TY_ERROR || super->as.nominal.type_arg_count != ctx->typedefs[tid].gen_param_count) return tc_mk_error(ctx);
    TcSubst sub = {0};
    for (uint32_t i = 0; i < super->as.nominal.type_arg_count; ++i)
        tc_subst_add(&sub, ctx->typedefs[tid].gen_params[i].id, super->as.nominal.type_args[i]);
    return tc_subst(ctx, alias, &sub, 0);
}

/* The types where a name was looked for without success. Protocols are often reached on more than one way. */
typedef struct Searched {
    uint32_t few[16], *all, count, capacity;
} Searched;

static bool is_new(TcContext *ctx, Searched *s, uint32_t owner, bool inherited) {
    const uint32_t key = owner * 2u + inherited;
    for (uint32_t i = 0; i < s->count; ++i) if (s->all[i] == key) return false;
    if (s->count == s->capacity) {
        uint32_t *more = TC_SCRATCH_N(ctx, uint32_t, s->capacity * 2u);
        memcpy(more, s->all, s->count * sizeof(*more));
        s->all = more;
        s->capacity *= 2u;
    }
    s->all[s->count++] = key;
    return true;
}

/* A type or alias declared inside `owner`, or inherited from its
 * superclass and protocols. */
static bool search_nested(TcContext *ctx, uint32_t owner, StrView name, bool library, bool inherited,
                          Searched *searched, TcNameRef *out, TcType **out_owner) {
    if (owner >= ctx->typedef_count || !is_new(ctx, searched, owner, inherited)) return false;
    if (own_nested_type(ctx, owner, name, inherited, out, out_owner)) return true;
    if (!inherited && (out->tid = derived_keys(ctx, owner, name)) != TC_NO_INDEX) return true;
    if (ctx->opts.image) {
        TcImageAnswer answer = tc_image_nested_type(ctx, owner, name, inherited, out);
        if (answer != TC_IMAGE_NO) return answer == TC_IMAGE_YES;
    }
    if (library && !ctx->typedefs[owner].ast_decl) {
        out->tid = tc_sdk_nested_type(ctx, owner, name);
        if (out->tid != TC_NO_INDEX) return true;
    }
    bool protocol = ctx->typedefs[owner].kind == TC_NOM_PROTOCOL;
    for (uint32_t i = 0; i < ctx->typedefs[owner].inherit_count; ++i) {
        StrView parent = ctx->typedefs[owner].inherits[i];
        uint32_t tid = ctx->opts.image ? tc_image_named_def(ctx, parent) : tc_find_typedef_idx(ctx, parent);
        if (tid == TC_NO_INDEX && library) tid = tc_sdk_find_and_register_type(ctx, sv_empty(), parent);
        if (tid == TC_NO_INDEX || tid == owner) continue;
        /* A type that conforms to a protocol sees the protocol's aliases. Its
         * own choice for an associated type is not the requirement. */
        if (search_nested(ctx, tid, name, library, inherited || !protocol, searched, out, out_owner)) {
            if (out->alias && ctx->typedefs[tid].gen_param_count && !protocol) out->alias = inherited_alias(ctx, owner, tid, out->alias);
            /* A generic alias is applied later. Keep the concrete type through
             * which it was found, even when an inner type uses the name. */
            if (ctx->opts.image && !protocol && out_owner && !*out_owner && out->tid < ctx->typedef_count &&
                ctx->typedefs[tid].kind == TC_NOM_PROTOCOL && ctx->typedefs[out->tid].kind == TC_NOM_TYPEALIAS)
                *out_owner = tc_build_owner_self_type(ctx, &ctx->typedefs[owner], owner);
            /* `typealias Content = Modified<Self>` of a protocol is Modified<S> inside of an S. */
            if (ctx->opts.image && out->alias && ctx->typedefs[tid].kind == TC_NOM_PROTOCOL) {
                if (ctx->typedefs[owner].kind == TC_NOM_PROTOCOL) {
                    TcType *settled = tc_image_project(ctx, tc_image_self(ctx, owner), name);
                    if (settled && settled->kind != TC_TY_ERROR) out->alias = settled;
                } else {
                    const TcSubst self = {.self_type = tc_build_owner_self_type(ctx, &ctx->typedefs[owner], owner)};
                    out->alias = tc_subst(ctx, out->alias, &self, 0);
                }
            }
            return true;
        }
    }
    return false;
}

static bool nested_type(TcContext *ctx, uint32_t owner, StrView name, bool library, TcNameRef *out,
                        TcType **out_owner) {
    Searched searched;
    searched.all = searched.few;
    searched.count = 0;
    searched.capacity = sizeof(searched.few) / sizeof(*searched.few);
    return search_nested(ctx, owner, name, library, false, &searched, out, out_owner);
}

bool tc_lookup_nested_type_owner(TcContext *ctx, uint32_t owner, StrView name, TcNameRef *out, TcType **out_owner) {
    *out = (TcNameRef){.tid = TC_NO_INDEX};
    if (out_owner) *out_owner = NULL;
    if (nested_type(ctx, owner, name, false, out, out_owner) || nested_type(ctx, owner, name, true, out, out_owner))
        return true;
    /* An associated type that the members of the type settle. */
    if (!ctx->opts.image || owner >= ctx->typedef_count || ctx->typedefs[owner].kind == TC_NOM_PROTOCOL ||
        !tc_image_requires(ctx, owner, name)) return false;
    *out = (TcNameRef){.tid = TC_NO_INDEX};
    out->alias = tc_image_project(ctx, tc_build_owner_self_type(ctx, &ctx->typedefs[owner], owner), name);
    return out->alias != NULL;
}

bool tc_lookup_nested_type(TcContext *ctx, uint32_t owner, StrView name, TcNameRef *out) {
    return tc_lookup_nested_type_owner(ctx, owner, name, out, NULL);
}

/* Members that code in a nested type can use without naming their owner:
 * the static members of each type around it, the closest first. */
uint32_t tc_outer_static_members(TcContext *ctx, StrView name, TcMemberDef *out, uint32_t max, uint32_t *tid) {
    if (ctx->cur_owner_idx >= ctx->typedef_count) return 0;
    bool extension = ctx->in_extension;
    for (uint32_t t = scope_around(ctx, ctx->cur_owner_idx, &extension); t != TC_NO_INDEX; t = scope_around(ctx, t, &extension)) {
        uint32_t count = tc_collect_members_rec(ctx, t, name, true, false, out, max, 0);
        if (!count || tc_member_marker(out) || tc_hidden_member(ctx, &out[0])) continue;
        *tid = t;
        return count;
    }
    return 0;
}

static bool local_type(const TcContext *ctx, StrView name, TcNameRef *out) {
    for (const TcScope *scope = ctx->cur_scope; scope; scope = scope->parent)
        for (const TcSymbol *sym = tc_first_symbol_named(ctx, scope, name); sym; sym = tc_next_symbol_named(ctx, scope, sym))
            if (sym->kind == TC_SYM_TYPE) {
                out->tid = sym->type_def_idx;
                return true;
            }
    return false;
}

/* The type that a source text names without a module: the one of the closest body around the current position, if one there
 * has the name. *unclear: a type outside of these bodies has it as well, and the text may stand elsewhere, or the type is in
 * a body that is not around this position. */
uint32_t tc_closest_type(TcContext *ctx, StrView name, bool *unclear) {
    const uint32_t tid = tc_find_typedef_idx(ctx, name);
    TcNameRef local;
    const bool in_scope = tid != TC_NO_INDEX && local_type(ctx, name, &local);
    *unclear = tid != TC_NO_INDEX && ctx->typedefs[tid].is_local != in_scope;
    return in_scope ? local.tid : tid;
}

/* The innermost type whose declaration contains the current position. */
static uint32_t lexical_owner(TcContext *ctx) {
    TcType *self = ctx->cur_self_type ? tc_resolve(ctx, ctx->cur_self_type) : NULL;
    if (self && self->kind == TC_TY_METATYPE) self = tc_resolve(ctx, self->as.inner);
    if (self && self->kind == TC_TY_NOMINAL && self->as.nominal.type_def_idx < ctx->typedef_count)
        return self->as.nominal.type_def_idx;
    return ctx->cur_owner_idx;
}

/* Most names of a program are looked up many times from one type, and a name that is no type
 * visits everything that this type inherits. The answer holds while the types stay the same. */
#define TC_NAME_SLOTS 8192u

struct TcNameMemo {
    uint64_t key;
    uint32_t epoch, tid;
};

static bool declared_type(TcContext *ctx, StrView name, uint32_t owner, bool inside_local, TcNameRef *out,
                          TcType **out_owner);

static bool visible_type(TcContext *ctx, StrView name, TcNameRef *out, TcType **out_owner) {
    *out = (TcNameRef){.tid = TC_NO_INDEX};
    if (out_owner) *out_owner = NULL;
    uint32_t owner = lexical_owner(ctx);
    if (owner >= ctx->typedef_count) owner = TC_NO_INDEX;
    /* A member of a local type sees that type's names before the names of
     * the function around it. Any other local name is closer than a member. */
    bool inside_local = false, extension = ctx->in_extension;
    for (uint32_t t = owner; t != TC_NO_INDEX; t = scope_around(ctx, t, &extension))
        if (ctx->typedefs[t].is_local) inside_local = true;
    if (inside_local) return declared_type(ctx, name, owner, true, out, out_owner);
    if (local_type(ctx, name, out)) return true;
    if (ctx->resolving_names) return declared_type(ctx, name, owner, false, out, out_owner);
    if (!ctx->name_memo) ctx->name_memo = ARENA_ALLOC_N(&ctx->arena, struct TcNameMemo, TC_NAME_SLOTS);
    /* A file sees its own private types, and an imported one those of its module. */
    uint64_t key = (((uint64_t)ctx->cur_file << 33) + 2u * (owner + 1u) + ctx->in_extension) * 0x9E3779B97F4A7C15u ^ name.len;
    for (uint32_t i = 0; i < name.len; ++i) key = (key ^ (unsigned char)name.ptr[i]) * 1099511628211u;
    key ^= key >> 29;
    struct TcNameMemo *memo = &ctx->name_memo[key % TC_NAME_SLOTS];
    if (memo->key == key && memo->epoch == ctx->type_epoch) {
        out->tid = memo->tid;
        return out->tid != TC_NO_INDEX;
    }
    TcType *alias_owner = NULL;
    bool found = declared_type(ctx, name, owner, false, out, &alias_owner);
    if (out_owner) *out_owner = alias_owner;
    /* A target can still depend on a type that is not inferred yet, or carry an alias owner. */
    if (!out->alias && !alias_owner) *memo = (struct TcNameMemo){key, ctx->type_epoch, out->tid};
    return found;
}

/* The same without the types of the functions around the current position, unless the owner
 * itself is one of them. */
static bool declared_type(TcContext *ctx, StrView name, uint32_t owner, bool inside_local, TcNameRef *out,
                          TcType **out_owner) {
    bool extension = ctx->in_extension;
    for (uint32_t t = owner; t != TC_NO_INDEX; t = scope_around(ctx, t, &extension)) {
        if (nested_type(ctx, t, name, false, out, out_owner)) {
            if (ctx->opts.image && out->alias && ctx->typedefs[t].kind == TC_NOM_PROTOCOL) {
                TcType *settled = tc_image_project(ctx, tc_image_self(ctx, t), name);
                if (settled && settled->kind != TC_TY_ERROR) out->alias = settled;
            }
            return true;
        }
        if (inside_local && ctx->typedefs[t].is_local && local_type(ctx, name, out)) return true;
    }
    bool imported = tc_is_imported(ctx->cur_file);
    uint32_t tid = imported ? tc_find_module_type(ctx, name) : tc_find_exact_type(ctx, name, true);
    const TcModule *cur_mod = imported ? tc_module_of_file(ctx, ctx->cur_file) : NULL;
    bool own_type = tid != TC_NO_INDEX && (imported
        ? cur_mod && sv_eq(ctx->typedefs[tid].module, cur_mod->source.name)
        : !tc_is_imported(ctx->typedefs[tid].file));
    if (!own_type) {
        uint32_t scoped = tc_find_scoped_type(ctx, name);
        if (scoped != TC_NO_INDEX) {
            if (ctx->opts.image && ctx->typedefs[scoped].kind == TC_NOM_TYPEALIAS &&
                ctx->typedefs[scoped].image_id && !tc_image_alias_target(ctx, scoped))
                *out = (TcNameRef){.tid = TC_NO_INDEX, .alias = tc_mk_unknown(ctx)};
            else
                out->tid = scoped;
            return true;
        }
    }
    if (!imported) tid = tc_find_imported_type(ctx, name, tid);
    if (tid == TC_NO_INDEX) tid = tc_find_exact_type(ctx, name, false);
    if (tid != TC_NO_INDEX && !ctx->typedefs[tid].is_from_sdk) {
        out->tid = tid;
        return true;
    }
    extension = ctx->in_extension;
    for (uint32_t t = owner; t != TC_NO_INDEX; t = scope_around(ctx, t, &extension)) {
        const TcTypeDef *td = &ctx->typedefs[t];
        if (td->ast_decl && !td->inherit_count) continue;
        if (nested_type(ctx, t, name, true, out, out_owner)) {
            if (ctx->opts.image && out->alias && ctx->typedefs[t].kind == TC_NOM_PROTOCOL) {
                TcType *settled = tc_image_project(ctx, tc_image_self(ctx, t), name);
                if (settled && settled->kind != TC_TY_ERROR) out->alias = settled;
            }
            return true;
        }
        if (ctx->typedefs[t].kind == TC_NOM_PROTOCOL) continue;
        /* Inside a conforming type an associated type is a plain name. */
        TcType *self = tc_build_owner_self_type(ctx, &ctx->typedefs[t], t);
        TcType *witness = tc_project_type(ctx, self, name);
        if (witness && tc_resolve(ctx, witness)->kind != TC_TY_ERROR) {
            out->alias = witness;
            return true;
        }
    }
    if (ctx->opts.image) return tc_image_library_type(ctx, name, out);
    if (tid == TC_NO_INDEX) tid = tc_sdk_find_and_register_type(ctx, sv_empty(), name);
    out->tid = tid;
    return tid != TC_NO_INDEX;
}

static TcType *subst_alias_owner(TcContext *ctx, uint32_t owner_tid, TcType *base_owner, TcType *alias_owner) {
    if (!alias_owner || !base_owner || owner_tid >= ctx->typedef_count) return alias_owner;
    base_owner = tc_unwrap_alias(ctx, tc_resolve(ctx, base_owner));
    TcSubst sub = {.self_type = base_owner};
    tc_bind_type_args(ctx, &sub, base_owner, owner_tid);
    return tc_subst(ctx, alias_owner, &sub, 0);
}

bool tc_lookup_type_owner(TcContext *ctx, StrView name, TcNameRef *out, TcType **out_owner) {
    if (out_owner) *out_owner = NULL;
    TcType *alias_owner = NULL;
    if (!visible_type(ctx, name, out, &alias_owner)) return false;
    if (out->tid < ctx->typedef_count) {
        TcType *bound_owner = NULL;
        uint32_t bound = unbound_alias_with_owner(ctx, out->tid, &bound_owner);
        if (bound != TC_NO_INDEX) {
            out->tid = bound;
            alias_owner = bound_owner;
        }
    }
    if (out_owner) *out_owner = alias_owner;
    return true;
}

bool tc_lookup_type(TcContext *ctx, StrView name, TcNameRef *out) {
    return tc_lookup_type_owner(ctx, name, out, NULL);
}

bool tc_names_module(TcContext *ctx, StrView name) {
    if (sv_eq_cstr(name, "Swift") || tc_is_own_module(ctx, name)) return true;
    const TcModule *m = tc_module_of_file(ctx, ctx->cur_file);
    if (m) {
        if (ctx->views) {
            const TcModule *target = tc_source_module(ctx, name);
            if (target && tc_file_imports(ctx, ctx->cur_file, target)) return true;
        }
        for (uint32_t i = 0; i < m->import_count; ++i)
            if (tc_path_names(m->imports[i], name)) return true;
        return tc_image_sees_module(ctx, name);
    }
    for (uint32_t i = 0; i < ctx->import_count; ++i)
        if (tc_path_names(ctx->imports[i], name)) return true;
    return tc_image_sees_module(ctx, name);
}

/* The signature of a constrained protocol extension is read before its body binds
 * Self. Look for nested types in the same concrete owner, including its arguments. */
static TcType *nested_self_owner(TcContext *ctx, const AstType *base) {
    TcType *self = tc_resolve_ast_type(ctx, base);
    const AstWhereClause *where = ctx->self_where;
    uint32_t tid = where ? tc_get_type_def_for_type(ctx, self) : TC_NO_INDEX;
    if (tid >= ctx->typedef_count || ctx->typedefs[tid].kind != TC_NOM_PROTOCOL) return self;
    for (uint32_t i = 0; i < where->req_count; ++i) {
        const AstGenericReq *r = &where->reqs[i];
        if (r->kind != REQ_SAME_TYPE || !r->lhs || r->lhs->kind != TYPE_SELF || !r->rhs) continue;
        ctx->self_where = NULL;
        TcType *fixed = tc_resolve_ast_type(ctx, r->rhs);
        ctx->self_where = where;
        if (tc_get_type_def_for_type(ctx, fixed) != TC_NO_INDEX) return fixed;
    }
    return self;
}

/* The type named by a written path, A.B.C, before its own arguments are
 * applied. `owner` receives the type A.B, which can carry arguments. */
bool tc_lookup_written_type(TcContext *ctx, const AstType *at, TcNameRef *out, TcType **owner) {
    *owner = NULL;
    *out = (TcNameRef){.tid = TC_NO_INDEX};
    if (!at || at->kind != TYPE_NAMED) return false;
    StrView name = at->as.named.name.name;
    const AstType *base = at->as.named.base;
    uint32_t param = 0;
    if (!base) {
        TcType *alias_owner = NULL;
        if (tc_lookup_active_gen(ctx, name, &param) || !visible_type(ctx, name, out, &alias_owner)) return false;
        if (alias_owner) *owner = alias_owner;
        if (out->tid < ctx->typedef_count) {
            TcType *bound_owner = NULL;
            uint32_t bound = unbound_alias_with_owner(ctx, out->tid, &bound_owner);
            if (bound != TC_NO_INDEX) {
                out->tid = bound;
                *owner = bound_owner;
            }
        }
        return true;
    }
    TcNameRef outer;
    TcType *outer_owner_type = NULL;
    if (base->kind == TYPE_NAMED) {
        /* Behind `Module::` only what the module declares counts, whatever else has its name.
         * A module that expansion names need not be one that the file sees. */
        const bool is_given = base->as.named.is_module;
        if (is_given || base->as.named.name.is_module || !tc_lookup_written_type(ctx, base, &outer, &outer_owner_type)) {
            if (!is_given && (base->as.named.base || !tc_names_module(ctx, base->as.named.name.name))) return false;
            StrView module = base->as.named.name.name;
            if (tc_is_own_module(ctx, module) && (out->tid = tc_find_own_type(ctx, name)) != TC_NO_INDEX) return true;
            uint32_t tid = ctx->opts.image ? tc_image_type_in(ctx, module, name) : TC_NO_INDEX;
            if (tid == TC_NO_INDEX) {
                tid = tc_find_typedef_idx_in_mod(ctx, module, name);
                if (tid != TC_NO_INDEX && !sv_eq(ctx->typedefs[tid].module, module))
                    tid = TC_NO_INDEX;
                if (tid == TC_NO_INDEX)
                    tid = tc_find_reexported_type(ctx, module, name);
            }
            /* A C module (from a modulemap, not a Swift module or SDK module) can
             * re-export system C types like FTSENT/FTS via #include <fts.h>. Check
             * the SDK image before legacy registration so C fields stay complete. */
            const TcModule *src = tc_source_module(ctx, module);
            if (tid == TC_NO_INDEX && ctx->opts.image &&
                sdk_find_module(ctx->opts.image, module) == SDK_NONE &&
                (!src || src->source.from_c)) {
                bool is_rmod = false;
                for (uint32_t ri = 0; ri < ctx->rmod_count && !is_rmod; ++ri)
                    if (ctx->rmods[ri] && ctx->rmods[ri]->hdr &&
                        sv_eq_cstr(module, rmod_str(ctx->rmods[ri], ctx->rmods[ri]->hdr->mod_name_off)))
                        is_rmod = true;
                if (!is_rmod) {
                    TcNameRef ctype = {0};
                    if (tc_image_library_type(ctx, name, &ctype) && ctype.tid != TC_NO_INDEX && !ctype.alias)
                        tid = ctype.tid;
                }
            }
            if (tid == TC_NO_INDEX)
                tid = tc_sdk_find_and_register_type(ctx, module, name);
            out->tid = tid;
            /* As for a plain name: an alias that nobody can read is no type of its own. */
            if (tid != TC_NO_INDEX && ctx->typedefs[tid].kind == TC_NOM_TYPEALIAS && ctx->typedefs[tid].image_id && !tc_alias_target(ctx, tid))
                *out = (TcNameRef){.tid = TC_NO_INDEX, .alias = tc_mk_unknown(ctx)};
            else if (out->tid < ctx->typedef_count) {
                TcType *alias_owner = NULL;
                uint32_t bound = unbound_alias_with_owner(ctx, out->tid, &alias_owner);
                if (bound != TC_NO_INDEX) {
                    out->tid = bound;
                    if (alias_owner || !ctx->typedefs[bound].outer_gens) *owner = alias_owner;
                }
            }
            return tid != TC_NO_INDEX;
        }
        uint32_t nga = base->as.named.generic_arg_count;
        TcType **args = base->as.named.generic_args ? ARENA_ALLOC_N(&ctx->arena, TcType *, nga + 1u) : NULL;
        for (uint32_t i = 0; i < nga; ++i) args[i] = tc_resolve_ast_type(ctx, base->as.named.generic_args[i]);
        bool missing = false;
        *owner = tc_named_type(ctx, &outer, outer_owner_type, args, nga, &missing);
        if (missing) *owner = NULL;
    } else if (base->kind == TYPE_SELF) {
        *owner = nested_self_owner(ctx, base);
        outer = (TcNameRef){.tid = TC_NO_INDEX, .alias = *owner};
    } else {
        return false;
    }
    uint32_t tid = outer.tid;
    if (outer.alias || (tid < ctx->typedef_count && ctx->typedefs[tid].kind == TC_NOM_TYPEALIAS)) {
        if (!*owner) return false;
        TcType *target = tc_unwrap_alias(ctx, tc_resolve(ctx, *owner));
        if (target->kind == TC_TY_GEN_PARAM || target->kind == TC_TY_VAR) return false;
        tid = tc_get_type_def_for_type(ctx, target);
    }
    if (tid >= ctx->typedef_count) return false;
    TcType *nested_owner = NULL;
    if (!tc_lookup_nested_type_owner(ctx, tid, name, out, &nested_owner)) return false;
    if (nested_owner) *owner = subst_alias_owner(ctx, tid, *owner, nested_owner);
    if (out->tid < ctx->typedef_count) {
        TcType *alias_owner = NULL;
        uint32_t bound = unbound_alias_with_owner(ctx, out->tid, &alias_owner);
        if (bound != TC_NO_INDEX) {
            out->tid = bound;
            if (alias_owner || !ctx->typedefs[bound].outer_gens) *owner = alias_owner;
        }
    }
    return true;
}

TcType *tc_apply_type_args(TcContext *ctx, uint32_t tid, TcType **args, uint32_t count) {
    const TcTypeDef *td = &ctx->typedefs[tid];
    if (!td->ast_decl && count == 1u) {
        if (sv_eq_cstr(td->name, "Array")) return tc_mk_array(ctx, args[0]);
        if (sv_eq_cstr(td->name, "Set")) return tc_mk_set(ctx, args[0]);
        if (sv_eq_cstr(td->name, "Optional")) return tc_mk_opt(ctx, args[0]);
    }
    if (!td->ast_decl && count == 2u && sv_eq_cstr(td->name, "Dictionary"))
        return tc_mk_dict(ctx, args[0], args[1]);
    TcPrimKind pk;
    if (td->is_builtin && !count && tc_lookup_prim_kind(td->name, &pk)) return tc_mk_prim(ctx, pk);
    return tc_mk_nominal(ctx, td->module, td->name, args, count, tid);
}

bool tc_gen_is_active(const TcContext *ctx, uint32_t id) {
    for (uint32_t i = ctx->active_gen_count; i > 0; --i)
        if (ctx->active_gens[i - 1u].id == id) return true;
    return false;
}

TcType *tc_inherited_owner(TcContext *ctx, uint32_t tid) {
    uint32_t outer = ctx->typedefs[tid].parent;
    if (!outer || !ctx->typedefs[tid].outer_gens || ctx->typedefs[outer - 1u].kind != TC_NOM_CLASS ||
        tc_gen_is_active(ctx, ctx->typedefs[tid].gen_params[0].id)) return NULL;
    for (uint32_t t = lexical_owner(ctx); t < ctx->typedef_count; t = outer_owner(ctx, t)) {
        if (ctx->typedefs[t].kind != TC_NOM_CLASS) continue;
        TcType *super = tc_as_superclass(ctx, tc_build_owner_self_type(ctx, &ctx->typedefs[t], t), outer - 1u);
        if (super) return super;
    }
    return NULL;
}

/* An alias of a library can be another name for a generic type, `typealias Parameter = IntentParameter`: then its target has the
 * parameters of that type (or none when an SDK alias omits them), and `args` are for them. Without any, the value says them in
 * a place that has one. */
static bool is_unbound_sdk_target(const TcContext *ctx, const TcType *ty) {
    if (ty->kind != TC_TY_NOMINAL || ty->as.nominal.type_def_idx >= ctx->typedef_count) return false;
    const TcTypeDef *td = &ctx->typedefs[ty->as.nominal.type_def_idx];
    return (td->is_from_sdk || td->image_id) && td->kind != TC_NOM_PROTOCOL &&
           td->gen_param_count && !ty->as.nominal.type_arg_count;
}

static TcType *renamed_with_args(TcContext *ctx, TcType *target, TcType **args, uint32_t count) {
    const TcType *plain = tc_unwrap_alias(ctx, tc_resolve(ctx, target));
    if (!ctx->opts.image || (!tc_has_own_params(ctx, plain) && !is_unbound_sdk_target(ctx, plain))) return target;
    const uint32_t tid = plain->as.nominal.type_def_idx, total = ctx->typedefs[tid].gen_param_count;
    if (ctx->typedefs[tid].outer_gens || (!count && tc_gen_is_active(ctx, ctx->typedefs[tid].gen_params[0].id))) return target;
    if (!count && ctx->open_type_args) {
        args = ARENA_ALLOC_N(&ctx->arena, TcType *, total);
        for (; count < total; ++count) args[count] = tc_mk_tvar(ctx, TC_LIT_NONE, false);
    }
    return count == total ? tc_apply_type_args(ctx, tid, args, count) : target;
}

/* Inside `extension A` where `typealias A<U> = Box<U>`, bare `A` stands for `Box<T>`. */
static bool is_extended_identity_alias(TcContext *ctx, uint32_t tid, TcType *target) {
    if (!ctx->in_extension || ctx->cur_owner_idx >= ctx->typedef_count || !target) return false;
    target = tc_unwrap_alias(ctx, tc_resolve(ctx, target));
    if (target->kind != TC_TY_NOMINAL || target->as.nominal.type_def_idx != ctx->cur_owner_idx) return false;
    const TcTypeDef *td = &ctx->typedefs[tid], *otd = &ctx->typedefs[ctx->cur_owner_idx];
    if (td->gen_param_count != otd->gen_param_count || target->as.nominal.type_arg_count != td->gen_param_count)
        return false;
    for (uint32_t i = 0; i < td->gen_param_count; ++i) {
        const TcType *arg = tc_resolve(ctx, target->as.nominal.type_args[i]);
        if (arg->kind != TC_TY_GEN_PARAM || arg->as.gen_param.id != td->gen_params[i].id) return false;
        if (!tc_gen_is_active(ctx, otd->gen_params[i].id)) return false;
    }
    return true;
}

/* The expanded target may have fewer requirements than the alias. Collect the alias bounds while the
 * arguments still correspond to its parameters, including when nested in the type of a closure. */
static TcType *apply_alias(TcContext *ctx, uint32_t tid, TcType *target, TcType *owner, TcType **args, uint32_t count) {
    TcSigBounds sig = ctx->signature_bounds;
    if (sig.count && ctx->typedefs[tid].ast_decl)
        tc_imply_bounds(ctx, sig.params, sig.count, tc_apply_type_args(ctx, tid, args, count), 0);
    const uint32_t outer = ctx->typedefs[tid].parent;
    const bool protocol = outer && ctx->typedefs[outer - 1u].kind == TC_NOM_PROTOCOL;
    TcSubst sub = {.self_type = ctx->typedefs[tid].image_id || protocol ? owner : NULL};
    for (uint32_t i = 0; i < count; ++i) tc_subst_add(&sub, ctx->typedefs[tid].gen_params[i].id, args[i]);
    return tc_subst(ctx, target, &sub, 0);
}

/* The type a name stands for with the arguments written after it. Omitted
 * arguments follow from the surrounding declaration or, in a place that
 * has a value, from that value; `args` is NULL then, but not for `Name< >`. `missing` reports a wrong count. */
TcType *tc_named_type(TcContext *ctx, const TcNameRef *ref, TcType *owner, TcType **args,
                      uint32_t count, bool *missing) {
    *missing = false;
    if (owner) owner = tc_unwrap_alias(ctx, tc_resolve(ctx, owner));
    TcTypeArgs owner_args;
    tc_extract_type_args(ctx, owner, &owner_args);
    if (ref->alias) {
        /* `T.Item` of a parameter or, with the declarations at hand, of any type says what Item is for it. */
        bool as_self = owner && (ctx->opts.image || owner->kind == TC_TY_GEN_PARAM);
        uint32_t otid = owner_args.count || as_self ? tc_get_type_def_for_type(ctx, owner) : TC_NO_INDEX;
        if (otid >= ctx->typedef_count) return renamed_with_args(ctx, ref->alias, args, count);
        TcSubst sub = {.self_type = owner};
        for (uint32_t i = 0; i < owner_args.count && i < ctx->typedefs[otid].gen_param_count; ++i)
            tc_subst_add(&sub, ctx->typedefs[otid].gen_params[i].id, owner_args.items[i]);
        return renamed_with_args(ctx, tc_subst(ctx, ref->alias, &sub, 0), args, count);
    }
    uint32_t tid = ref->tid;
    if (!owner && (owner = tc_inherited_owner(ctx, tid))) tc_extract_type_args(ctx, owner, &owner_args);
    TcType *target = ctx->typedefs[tid].kind == TC_NOM_TYPEALIAS ? tc_alias_target(ctx, tid) : NULL;
    const TcTypeDef *td = &ctx->typedefs[tid];
    uint32_t total = td->gen_param_count;
    /* The table spells a library type nested in a generic one without any
     * parameters of its own. */
    uint32_t outer = td->ast_decl || td->image_id ? td->outer_gens : td->outer_name_len ? total : 0;
    if (target && !td->ast_decl && !td->image_id) return target;
    if (!total) {
        /* A module file can leave out the parameters of a generic type. */
        TcType *renamed = target ? renamed_with_args(ctx, target, args, count) : NULL;
        if (renamed != target) return renamed;
        if (count && td->kind != TC_NOM_PROTOCOL && !td->is_from_sdk && !td->is_from_rmod) *missing = true;
        return target ? target : tc_apply_type_args(ctx, tid, args, count);
    }
    /* A pack takes any number of arguments, which are not modelled one by one. */
    for (uint32_t i = outer; i < total; ++i) {
        if (!td->gen_params[i].is_pack) continue;
        TcType **all = ARENA_ALLOC_N(&ctx->arena, TcType *, total);
        for (uint32_t k = 0; k < total; ++k)
            all[k] = k < outer && k < owner_args.count ? owner_args.items[k] : tc_mk_unknown(ctx);
        /* A type has one pack at most, which takes what the others leave. */
        const uint32_t others = total - outer - 1u;
        for (uint32_t k = outer; ctx->opts.image && args && count >= others && k < total; ++k)
            all[k] = k < i ? args[k - outer] : k > i ? args[count - (total - k)] : tc_mk_pack(ctx, args + (i - outer), count - others);
        if (!target) return tc_apply_type_args(ctx, tid, all, total);
        if (!ctx->opts.image) return target;
        return apply_alias(ctx, tid, target, owner, all, total);
    }
    TcType *renamed = target && total == outer ? renamed_with_args(ctx, target, args, count) : target;
    if (renamed != target) return renamed;
    /* `any Reader` leaves the associated types of a protocol open. That is
     * a type of its own and not a request to infer them. */
    if (count != total - outer && td->kind == TC_NOM_PROTOCOL) return tc_apply_type_args(ctx, tid, args, count);
    if (count != total - outer) {
        if (count == 0 && target && is_extended_identity_alias(ctx, tid, target))
            return tc_build_owner_self_type(ctx, &ctx->typedefs[ctx->cur_owner_idx], ctx->cur_owner_idx);
        bool implied = count == 0;
        for (uint32_t i = outer; i < total && implied; ++i)
            if (!tc_gen_is_active(ctx, td->gen_params[i].id)) implied = ctx->open_type_args;
        if (!implied) {
            if (!td->is_from_sdk && td->kind != TC_NOM_PROTOCOL) *missing = true;
            return target ? target : tc_apply_type_args(ctx, tid, args, count);
        }
    }
    TcType **all = ARENA_ALLOC_N(&ctx->arena, TcType *, total);
    for (uint32_t i = 0; i < total; ++i) {
        TcGenParamInfo param = ctx->typedefs[tid].gen_params[i];
        if (i >= outer && count) all[i] = args[i - outer];
        else if (i < outer && i < owner_args.count) all[i] = owner_args.items[i];
        else if (tc_gen_is_active(ctx, param.id)) all[i] = tc_mk_gen(ctx, param.name, param.id);
        else all[i] = ctx->open_type_args ? tc_mk_tvar(ctx, TC_LIT_NONE, false) : tc_mk_unknown(ctx);
    }
    if (!target) return tc_apply_type_args(ctx, tid, all, total);
    return apply_alias(ctx, tid, target, owner, all, total);
}

TcDeclRef tc_name_ref(const TcContext *ctx, const TcNameRef *ref) {
    if (ref->tid < ctx->typedef_count) return tc_type_ref(ctx, ref->tid);
    if (ref->decl)
        return (TcDeclRef){.kind = TC_REF_TYPE, .origin = TC_ORIGIN_SOURCE, .declaration = ref->decl,
                           .name = ref->decl->as.alias_decl.name.name};
    return tc_named_ref(TC_REF_TYPE, sv_empty());
}

void tc_add_inherit(TcContext *ctx, TcNameList *list, StrView name, uint32_t tid) {
    for (uint32_t i = 0; i < list->count; ++i) {
        if (!sv_eq(list->items[i], name)) continue;
        uint32_t have = list->tids ? list->tids[i] : TC_NO_INDEX;
        if (have == tid || tid == TC_NO_INDEX) return;
        if (have == TC_NO_INDEX) {
            if (!list->tids) {
                uint32_t *more_tids = ARENA_ALLOC_N(&ctx->arena, uint32_t, list->capacity);
                for (uint32_t j = 0; j < list->count; ++j) more_tids[j] = TC_NO_INDEX;
                list->tids = more_tids;
            }
            list->tids[i] = tid;
            return;
        }
    }
    if (list->count == list->capacity) {
        const uint32_t capacity = list->capacity ? list->capacity * 2u : 8u;
        StrView *more = ARENA_ALLOC_N(&ctx->arena, StrView, capacity);
        if (list->count) memcpy(more, list->items, list->count * sizeof(*more));
        list->items = more;
        if (list->tids || tid != TC_NO_INDEX) {
            uint32_t *more_tids = ARENA_ALLOC_N(&ctx->arena, uint32_t, capacity);
            for (uint32_t i = 0; i < list->count; ++i)
                more_tids[i] = list->tids ? list->tids[i] : TC_NO_INDEX;
            list->tids = more_tids;
        }
        list->capacity = capacity;
    } else if (!list->tids && tid != TC_NO_INDEX) {
        uint32_t *more_tids = ARENA_ALLOC_N(&ctx->arena, uint32_t, list->capacity);
        for (uint32_t i = 0; i < list->count; ++i) more_tids[i] = TC_NO_INDEX;
        list->tids = more_tids;
    }
    if (list->tids) list->tids[list->count] = tid;
    list->items[list->count++] = arena_copy_sv(&ctx->arena, name);
}

void tc_add_name(TcContext *ctx, TcNameList *list, StrView name) {
    tc_add_inherit(ctx, list, name, TC_NO_INDEX);
}

/* The aliases that led here, so that one which stands for itself ends. */
typedef struct AliasPath { const AstDecl *alias; const struct AliasPath *before; } AliasPath;

/* Append the names in an inheritance clause: each part of a composition,
 * what an alias stands for, and nothing for a suppressed conformance. */
static void inherit_names(TcContext *ctx, const AstType *at, TcNameList *out, const AliasPath *path) {
    while (at && (at->kind == TYPE_ATTRIBUTED || at->kind == TYPE_EXISTENTIAL))
        at = at->kind == TYPE_ATTRIBUTED ? at->as.attributed.inner : at->as.unary.inner;
    if (!at) return;
    if (at->kind == TYPE_COMPOSITION)
        for (uint32_t i = 0; i < at->as.comp.type_count; ++i) inherit_names(ctx, at->as.comp.types[i], out, path);
    if (at->kind != TYPE_NAMED) return;
    StrView name = at->as.named.name.name;
    uint32_t tid = TC_NO_INDEX;
    TcNameRef ref;
    TcType *owner;
    if (tc_lookup_written_type(ctx, at, &ref, &owner)) {
        const AstDecl *alias = ref.alias ? ref.decl : NULL;
        if (ref.tid < ctx->typedef_count) {
            if (ctx->typedefs[ref.tid].kind != TC_NOM_TYPEALIAS) {
                name = ctx->typedefs[ref.tid].name;
                /* A builtin protocol may not have its image ID yet while
                 * reading another module. Its importer can shadow the name. */
                const TcTypeDef *td = &ctx->typedefs[ref.tid];
                if (at->as.named.base || td->ast_decl || td->is_from_rmod || td->part_count || td->image_id ||
                    (ctx->reading && td->is_builtin && td->kind == TC_NOM_PROTOCOL))
                    tid = ref.tid;
            } else {
                alias = ctx->typedefs[ref.tid].ast_decl;
            }
        }
        if (alias) {
            for (const AliasPath *p = path; p; p = p->before) if (p->alias == alias) return;
            inherit_names(ctx, alias->as.alias_decl.aliased_type, out, &(AliasPath){alias, path});
            return;
        }
    }
    tc_add_inherit(ctx, out, name, tid);
}

void tc_collect_inherits(TcContext *ctx, const AstType *at, TcNameList *out) { inherit_names(ctx, at, out, NULL); }

/* Record what a type declaration inherits, and the raw type of an enum. */
void tc_set_inherits(TcContext *ctx, uint32_t tid) {
    const AstDecl *d = ctx->typedefs[tid].ast_decl;
    TcNameList names = {0};
    if (!d || d->kind == DECL_TYPEALIAS) return;
    TcTypeScope saved = {ctx->cur_self_type, ctx->cur_owner_idx, ctx->active_gen_count, ctx->in_extension};
    /* The clause is written in the scope around the type, but sees its parameters. */
    enter_scope_around(ctx, tid);
    tc_push_gen_params(ctx, ctx->typedefs[tid].gen_params, ctx->typedefs[tid].gen_param_count);
    for (uint32_t i = 0; i < d->as.type_decl.inherit_count; ++i) {
        const AstType *at = d->as.type_decl.inherits[i];
        if (i == 0 && at && at->kind == TYPE_NAMED && ctx->typedefs[tid].kind == TC_NOM_ENUM) {
            TcNameRef ref;
            TcType *owner;
            TcPrimKind pk;
            TcType *raw = NULL;
            bool found = tc_lookup_written_type(ctx, at, &ref, &owner);
            if (found && ref.tid < ctx->typedef_count && ctx->typedefs[ref.tid].kind != TC_NOM_TYPEALIAS) {
                if (ctx->typedefs[ref.tid].is_builtin && tc_lookup_prim_kind(at->as.named.name.name, &pk))
                    raw = tc_mk_prim(ctx, pk);
            } else if (found) {
                raw = ref.alias ? ref.alias : tc_alias_target(ctx, ref.tid);
                raw = raw ? tc_unwrap_alias(ctx, tc_resolve(ctx, raw)) : NULL;
                if (raw && raw->kind != TC_TY_PRIM) raw = NULL;
            } else if (tc_lookup_prim_kind(at->as.named.name.name, &pk)) {
                raw = tc_mk_prim(ctx, pk);
            }
            ctx->typedefs[tid].raw_type = raw;
            /* The enum does not get the members and the protocols of its raw type. */
            if (raw) continue;
        }
        if (ast_legacy_class_constraint(d, at)) {
            uint32_t bound = tc_find_typedef_idx(ctx, at->as.named.name.name);
            if (bound >= ctx->typedef_count || !ctx->typedefs[bound].ast_decl)
                tc_diag_emit(ctx, TC_DIAG_WARNING, at->loc, "the 'class' constraint is deprecated, use 'AnyObject' instead");
        }
        tc_collect_inherits(ctx, at, &names);
    }
    const AstWhereClause *where = d->kind == DECL_PROTOCOL ? &d->as.type_decl.where_clause : NULL;
    for (uint32_t i = 0; where && i < where->req_count; ++i) { /* `protocol P where Self: Q` says what `protocol P: Q` does */
        const AstGenericReq *q = &where->reqs[i];
        const bool self = q->lhs && (q->lhs->kind == TYPE_SELF || (q->lhs->kind == TYPE_NAMED && !q->lhs->as.named.base &&
                                                                   sv_eq_cstr(q->lhs->as.named.name.name, "Self")));
        if (self && q->kind == REQ_CONFORM) tc_collect_inherits(ctx, q->rhs, &names);
    }
    tc_leave_type(ctx, &saved);
    if (!names.count) return;
    ctx->typedefs[tid].inherits = names.items;
    ctx->typedefs[tid].inherit_tids = names.tids;
    ctx->typedefs[tid].inherit_count = names.count;
    ctx->type_epoch++;
}
