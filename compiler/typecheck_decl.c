#define _POSIX_C_SOURCE 200809L

#include "desugar.h"
#include "typecheck_image.h"

/* Declarations: hoisting, member bodies and synthesized conformances. */

static bool names_int(const AstType *t) {
    if (!t || t->kind != TYPE_NAMED || !sv_eq_cstr(t->as.named.name.name, "Int")) return false;
    const AstType *module = t->as.named.base;
    return !module || (module->kind == TYPE_NAMED && !module->as.named.base &&
                       sv_eq_cstr(module->as.named.name.name, "Swift"));
}

TcGenParamInfo *tc_collect_gen_params(TcContext *ctx, const AstGenericClause *gc, uint32_t *out_n) {
    *out_n = gc->param_count;
    if (gc->param_count == 0) return NULL;
    TcGenParamInfo *gps = ARENA_ALLOC_N(&ctx->arena, TcGenParamInfo, gc->param_count);
    for (uint32_t i = 0; i < gc->param_count; i++) {
        gps[i].name = arena_copy_sv(&ctx->arena, gc->params[i].name.name);
        gps[i].id = ctx->next_gen_id++;
        /* With an image overloads are compared by what they suppress, too. */
        const AstType *bound = gc->params[i].is_suppressed && !ctx->opts.image ? NULL : gc->params[i].constraint;
        /* No type conforms to Int, so this is let N: Int, also in a tree that no parser made. */
        gps[i].is_value = gc->params[i].is_value || names_int(bound);
        gps[i].is_pack = gc->params[i].is_pack;
        gps[i].constraint = gps[i].is_value ? NULL : bound;
        if (gc->params[i].is_pack) tc_mark_pack(ctx, gps[i].id);
    }
    return gps;
}

/* A parameter bound can name an alias nested in the declaring type. Keep
 * that meaning when a caller looks at the signature from another scope. */
static const AstType *member_bound(TcContext *ctx, uint32_t owner, const AstType *bound) {
    for (unsigned depth = 0; depth < 32 && bound && bound->kind == TYPE_NAMED &&
         !bound->as.named.base && !bound->as.named.generic_arg_count; ++depth) {
        const TcAssociated *a = tc_visible_associated(ctx, owner, bound->as.named.name.name);
        if (!a || a->decl->kind != DECL_TYPEALIAS || (a->where && a->where->req_count)) break;
        const AstType *next = a->decl->as.alias_decl.aliased_type;
        if (!next || next == bound) break;
        bound = next;
    }
    return bound;
}

/* Register requirement names and nested aliases before any signature or
 * default is resolved, since either can mention them. */
static void declare_associated(TcContext *ctx, uint32_t td_idx, AstDecl *const *members, uint32_t member_count,
                               const AstWhereClause *where) {
    for (uint32_t i = 0; i < member_count; ++i) {
        const AstDecl *d = members[i];
        if (!d || (d->kind != DECL_ASSOCIATEDTYPE && d->kind != DECL_TYPEALIAS)) continue;
        if (d->as.alias_decl.generics.param_count) continue;
        TcAssociated *a = ARENA_ALLOC(&ctx->arena, TcAssociated);
        a->decl = d;
        a->owner = td_idx;
        a->file = ctx->cur_file;
        a->where = where;
        a->in_extension = where != NULL;
        a->needs_testable = d->kind == DECL_TYPEALIAS && tc_needs_testable(ctx, d, where ? ctx->reading_access : 0);
        if (d->kind == DECL_ASSOCIATEDTYPE) {
            a->type = tc_mk_gen(ctx, d->as.alias_decl.name.name, ctx->next_gen_id++);
            tc_place_member(ctx, a->type->as.gen_param.id, NULL, a);
        }
        ctx->type_epoch++;
        a->next = ctx->typedefs[td_idx].associated;
        ctx->typedefs[td_idx].associated = a;
    }
}

static void resolve_associated(TcContext *ctx, uint32_t td_idx) {
    /* Later declarations are first in the list. Resolve in source order. */
    TcAssociated *order[64];
    uint32_t n = 0;
    for (TcAssociated *a = ctx->typedefs[td_idx].associated; a && n < 64u; a = a->next) order[n++] = a;
    while (n--) {
        TcAssociated *a = order[n];
        if (a->decl->kind == DECL_TYPEALIAS) {
            (void)tc_associated_type(ctx, td_idx, a);
        } else if (a->decl->as.alias_decl.aliased_type && !a->default_type) {
            TcTypeScope saved;
            tc_enter_type(ctx, td_idx, &saved);
            a->default_type = tc_resolve_ast_type(ctx, a->decl->as.alias_decl.aliased_type);
            tc_leave_type(ctx, &saved);
        }
    }
}

static bool type_starts_as_nil(const AstType *t) {
    while (t && t->kind == TYPE_ATTRIBUTED) t = t->as.attributed.inner;
    if (!t) return false;
    if (t->kind == TYPE_OPTIONAL || t->kind == TYPE_IUO) return true;
    if (t->kind != TYPE_TUPLE) return false;
    for (uint32_t i = 0; i < t->as.tuple.elem_count; ++i)
        if (!type_starts_as_nil(t->as.tuple.elems[i].type)) return false;
    return true;
}

/* `var x: T?` (or a tuple of such types, including `()`) without a value starts as nil. `Optional<T>` and `let` do not. */
static bool starts_as_nil(const TcMemberDef *m) {
    const AstDecl *d = m->ast_decl;
    for (uint32_t b = 0; d && d->kind == DECL_VAR && b < d->as.var_decl.binding_count; ++b) {
        const AstPatternBinding *pb = &d->as.var_decl.bindings[b];
        if (pb->pattern && pb->pattern->kind == PAT_IDENT && sv_eq(pb->pattern->as.ident.name, m->name))
            return type_starts_as_nil(pb->type);
    }
    return false;
}

static bool has_plain_init(const TcTypeDef *td) {
    for (uint32_t i = 0; i < td->member_count; ++i)
        if (td->members[i].kind == TC_MEM_INIT && !td->members[i].param_count) return true;
    return false;
}

static void add_unwritten_init(TcContext *ctx, uint32_t td_idx, TcType *self, const TcFuncParamInfo *params, uint32_t count,
                               bool file_only) {
    TcMemberDef m = {.name = sv_from_cstr("init"), .kind = TC_MEM_INIT, .param_count = count, .ret_type = self,
                     .is_file_only = file_only};
    if (count) {
        m.params = tc_alloc_params(ctx, count);
        memcpy(m.params, params, sizeof(*params) * count);
    }
    tc_typedef_add_member(ctx, &ctx->typedefs[td_idx], m);
}

/* 0: private, 1: seen in the file, 2: in the module. */
static int level_of(uint64_t mods) { return mods & MOD_PRIVATE ? 0 : mods & MOD_FILEPRIVATE ? 1 : 2; }

/* The memberwise init leaves out initialized properties that fewer may see than those that have to be given. If that
 * leaves out any, a second one takes them all. `needed`: the levels of the properties that have to be given. */
static void add_struct_inits(TcContext *ctx, uint32_t td_idx, TcType *self, const TcFuncParamInfo *all, const uint64_t *levels,
                             uint32_t count, uint64_t needed) {
    TcFuncParamInfo *seen = count ? TC_SCRATCH_N(ctx, TcFuncParamInfo, count) : NULL;
    const int level = level_of(needed);
    uint32_t n = 0;
    int lowest = 2;
    for (uint32_t i = 0; i < count; ++i) {
        if (level_of(levels[i]) < lowest) lowest = level_of(levels[i]);
        if (level_of(levels[i]) >= level) seen[n++] = all[i];
    }
    if (!needed) add_unwritten_init(ctx, td_idx, self, NULL, 0, false);
    if (count > n) add_unwritten_init(ctx, td_idx, self, all, count, lowest < 2);
    if (n) add_unwritten_init(ctx, td_idx, self, seen, n, level < 2);
}

/* The lazy property that `stored` is the storage of, or NULL. The memberwise init has a parameter for the property. */
static const TcMemberDef *lazy_property(const TcTypeDef *td, const TcMemberDef *stored) {
    if (!sv_starts_with_cstr(stored->name, DS_LAZY_STORAGE)) return NULL;
    const uint32_t before = (uint32_t)(sizeof DS_LAZY_STORAGE - 1);
    const StrView name = sv_make(stored->name.ptr + before, stored->name.len - before);
    for (uint32_t i = 0; i < td->member_count; ++i) {
        const TcMemberDef *m = &td->members[i];
        if (m->is_computed && !m->is_static && m->kind == TC_MEM_VAR && sv_eq(m->name, name)) return m;
    }
    return NULL;
}

/* The init accessor of a property, which lets it stand for the storage that it initializes. */
static const AstAccessor *init_accessor(const TcMemberDef *m) {
    const AstDecl *d = m->ast_decl;
    if (!d || d->kind != DECL_VAR || m->is_static) return NULL;
    for (uint32_t b = 0; b < d->as.var_decl.binding_count; ++b) {
        const AstPatternBinding *pb = &d->as.var_decl.bindings[b];
        if (!pb->pattern || pb->pattern->kind != PAT_IDENT || !sv_eq(pb->pattern->as.ident.name, m->name)) continue;
        for (uint32_t a = 0; a < pb->accessor_count; ++a)
            if (sv_eq_cstr(pb->accessors[a].kind, "init")) return &pb->accessors[a];
    }
    return NULL;
}

/* Whether `@storageRestrictions(initializes: a, b, accesses: c)` lists the name as initialized. */
static bool initializes(const AstAccessor *accessor, StrView name) {
    for (uint32_t i = 0; i < accessor->attrs.count; ++i) {
        StrView attr = accessor->attrs.items[i].name, args = accessor->attrs.items[i].raw_args;
        if (!sv_eq_cstr(attr, "@storageRestrictions") && !sv_eq_cstr(attr, "storageRestrictions")) continue;
        bool listed = false;
        for (uint32_t at = 0; at < args.len;) {
            uint32_t from = at;
            while (at < args.len && (isalnum((unsigned char)args.ptr[at]) || args.ptr[at] == '_' ||
                                     (unsigned char)args.ptr[at] >= 128u)) ++at;
            StrView word = sv_make(args.ptr + from, at - from);
            if (!word.len) {
                ++at;
                continue;
            }
            uint32_t next = at;
            while (next < args.len && isspace((unsigned char)args.ptr[next])) ++next;
            if (next < args.len && args.ptr[next] == ':') listed = sv_eq_cstr(word, "initializes");
            else if (listed && sv_eq(word, name)) return true;
        }
    }
    return false;
}

/* The property whose init accessor gives a stored property its first value, or NULL. */
static const TcMemberDef *initialized_through(const TcTypeDef *td, const TcMemberDef *stored) {
    for (uint32_t i = 0; i < td->member_count; ++i) {
        const AstAccessor *accessor = td->members[i].is_computed || td->members[i].has_init_expr
                                      ? init_accessor(&td->members[i]) : NULL;
        if (accessor && initializes(accessor, stored->name)) return &td->members[i];
    }
    return NULL;
}

/* `rawValue` and `init(rawValue:)`, which an enum with a raw type has without writing them. */
static bool is_raw_property(const TcMemberDef *m) {
    return (m->kind == TC_MEM_VAR || m->kind == TC_MEM_LET) && !m->is_static && sv_eq_cstr(m->name, "rawValue");
}
static bool is_raw_init(const TcMemberDef *m) {
    return m->kind == TC_MEM_INIT && m->param_count == 1 && sv_eq_cstr(m->params[0].label, "rawValue");
}

/* One that is written, in an extension perhaps, stands in place of ours. `first`: the members that are new. */
static void drop_made_raw_members(TcTypeDef *td, uint32_t first) {
    bool property = false, init = false;
    for (uint32_t i = first; i < td->member_count; i++) {
        const TcMemberDef *m = &td->members[i];
        if (!m->ast_decl) continue;
        property |= is_raw_property(m);
        init |= is_raw_init(m);
    }
    if (!property && !init) return;
    uint32_t kept = 0;
    for (uint32_t i = 0; i < td->member_count; i++) {
        const TcMemberDef *m = &td->members[i];
        const bool made = !m->ast_decl && !m->is_from_rmod && !m->is_from_sdk;
        if (made && ((property && is_raw_property(m)) || (init && is_raw_init(m)))) continue;
        td->members[kept++] = *m;
    }
    if (kept != td->member_count) tc_free_member_names(td);
    td->member_count = kept;
}

static bool is_bare_placeholder(const AstType *at) {
    while (at && at->kind == TYPE_TUPLE && at->as.tuple.elem_count == 1 && !at->as.tuple.elems[0].label.len)
        at = at->as.tuple.elems[0].type;
    return at && at->kind == TYPE_NAMED && !at->as.named.base &&
           !at->as.named.generic_arg_count && sv_eq_cstr(at->as.named.name.name, "_");
}

static const AstPattern *first_pattern_ident(const AstPattern *pat) {
    if (!pat) return NULL;
    switch (pat->kind) {
        case PAT_IDENT: return sv_eq_cstr(pat->as.ident.name, "_") ? NULL : pat;
        case PAT_VALUE_BINDING: return first_pattern_ident(pat->as.binding.inner);
        case PAT_TUPLE:
            for (uint32_t i = 0; i < pat->as.tuple.elem_count; i++) {
                const AstPattern *found = first_pattern_ident(pat->as.tuple.elems[i].pat);
                if (found) return found;
            }
            return NULL;
        default: return NULL;
    }
}

static void hoist_pattern_members(TcContext *ctx, uint32_t td_idx, const AstDecl *m,
                                  const AstPatternBinding *pb, const AstPattern *pat,
                                  TcType *ty, bool is_var, bool is_stat) {
    if (!pat || !ty) return;
    tc_record_pattern_type(ctx, pat, ty);
    switch (pat->kind) {
        case PAT_IDENT: {
            if (sv_eq_cstr(pat->as.ident.name, "_")) return;
            TcMemberDef md;
            memset(&md, 0, sizeof(md));
            md.name = pat->as.ident.name;
            md.kind = is_var ? TC_MEM_VAR : TC_MEM_LET;
            md.type = ty;
            md.ret_type = ty;
            md.is_static = is_stat;
            md.is_mutable = is_var;
            md.has_init_expr = (pb->init != NULL);
            md.ast_decl = m;
            tc_typedef_add_member(ctx, &ctx->typedefs[td_idx], md);
            return;
        }
        case PAT_VALUE_BINDING:
            hoist_pattern_members(ctx, td_idx, m, pb, pat->as.binding.inner, ty,
                                  pat->as.binding.is_var, is_stat);
            return;
        case PAT_TUPLE: {
            TcType *rt = tc_unwrap_alias(ctx, tc_resolve(ctx, ty));
            if (pat->as.tuple.elem_count == 1 && rt->kind != TC_TY_TUPLE) {
                hoist_pattern_members(ctx, td_idx, m, pb, pat->as.tuple.elems[0].pat, ty,
                                      is_var, is_stat);
            } else if (rt->kind == TC_TY_TUPLE && rt->as.tuple.count == pat->as.tuple.elem_count) {
                for (uint32_t i = 0; i < pat->as.tuple.elem_count; i++)
                    hoist_pattern_members(ctx, td_idx, m, pb, pat->as.tuple.elems[i].pat,
                                          rt->as.tuple.elems[i].type, is_var, is_stat);
            } else {
                for (uint32_t i = 0; i < pat->as.tuple.elem_count; i++) {
                    TcType *et = tc_mk_tvar(ctx, TC_LIT_NONE, false);
                    ctx->tvars[et->as.var.id].undecided = true;
                    hoist_pattern_members(ctx, td_idx, m, pb, pat->as.tuple.elems[i].pat,
                                          et, is_var, is_stat);
                }
            }
            return;
        }
        default:
            return;
    }
}

static bool unify_pattern_members(TcContext *ctx, uint32_t tid, bool is_static,
                                  const AstDecl *ad, const AstPattern *pat, TcType *ty) {
    if (!pat || !ty) return false;
    switch (pat->kind) {
        case PAT_WILDCARD:
            return true;
        case PAT_IDENT: {
            if (sv_eq_cstr(pat->as.ident.name, "_")) return true;
            TcTypeDef *td = &ctx->typedefs[tid];
            for (uint32_t i = 0; i < td->member_count; i++) {
                TcMemberDef *m = &td->members[i];
                if (m->ast_decl != ad || m->is_static != is_static ||
                    !sv_eq(m->name, pat->as.ident.name)) continue;
                int32_t c = 0;
                return tc_unify(ctx, m->type, ty, &c);
            }
            return false;
        }
        case PAT_VALUE_BINDING:
            return unify_pattern_members(ctx, tid, is_static, ad, pat->as.binding.inner, ty);
        case PAT_TUPLE: {
            TcType *rt = tc_unwrap_alias(ctx, tc_resolve(ctx, ty));
            if (pat->as.tuple.elem_count == 1 && rt->kind != TC_TY_TUPLE)
                return unify_pattern_members(ctx, tid, is_static, ad, pat->as.tuple.elems[0].pat, ty);
            if (rt->kind != TC_TY_TUPLE || rt->as.tuple.count != pat->as.tuple.elem_count)
                return false;
            bool ok = true;
            for (uint32_t i = 0; i < pat->as.tuple.elem_count; i++)
                if (!unify_pattern_members(ctx, tid, is_static, ad, pat->as.tuple.elems[i].pat,
                                           rt->as.tuple.elems[i].type))
                    ok = false;
            return ok;
        }
        default:
            return false;
    }
}

void tc_hoist_type_members(TcContext *ctx, uint32_t td_idx,
                           AstDecl *const *members, uint32_t member_count,
                           bool is_extension) {
    TcType *self_ty = tc_build_owner_self_type(ctx, &ctx->typedefs[td_idx], td_idx);
    uint32_t saved_g = tc_push_gen_params(ctx, ctx->typedefs[td_idx].gen_params, ctx->typedefs[td_idx].gen_param_count);
    TcType *saved_self = ctx->cur_self_type;
    uint32_t saved_owner = ctx->cur_owner_idx;
    bool saved_extension = ctx->in_extension;
    const AstDecl *saved_decl = ctx->typed_decl;
    ctx->cur_self_type = self_ty;
    ctx->cur_owner_idx = td_idx;
    ctx->in_extension = is_extension;
    const AstDecl *type = ctx->typedefs[td_idx].ast_decl;
    if (ctx->typedefs[td_idx].outer_gens) {
        const AstWhereClause *outer_where[16];
        uint32_t nw = 0, t = td_idx;
        for (unsigned guard = 0; t < ctx->typedef_count && guard < 16u; ++guard) {
            if (ctx->typedefs[t].where_around && nw < 16u) outer_where[nw++] = ctx->typedefs[t].where_around;
            uint32_t next = ctx->typedefs[t].parent ? ctx->typedefs[t].parent : ctx->typedefs[t].lexical;
            if (!next || !ctx->typedefs[t].outer_gens) break;
            t = next - 1u;
            const AstDecl *od = ctx->typedefs[t].ast_decl;
            if (od && od->kind != DECL_TYPEALIAS && od->as.type_decl.where_clause.req_count && nw < 16u)
                outer_where[nw++] = &od->as.type_decl.where_clause;
        }
        while (nw) tc_note_bounds(ctx, outer_where[--nw]);
    }
    if (type && type->kind != DECL_TYPEALIAS) tc_note_bounds(ctx, &type->as.type_decl.where_clause);
    if (is_extension && ctx->self_where) tc_note_bounds(ctx, ctx->self_where);
    const uint32_t first_new = ctx->typedefs[td_idx].member_count;

    /* Members of a protocol and cases have the access of their type. An
     * initializer that cannot be used still replaces the synthesized one. */
    bool filter = ctx->reading && (is_extension || ctx->typedefs[td_idx].kind != TC_NOM_PROTOCOL);
    uint64_t around = is_extension ? ctx->reading_access : 0;
    for (uint32_t i = 0; i < member_count; i++) {
        const AstDecl *m = members[i];
        if (!m) continue;
        if (filter && m->kind != DECL_ENUM_CASE && tc_hidden_decl(ctx, m, around)) {
            if (m->kind == DECL_INIT && !is_extension) ctx->typedefs[td_idx].has_explicit_init = true;
            continue;
        }
        ctx->typed_decl = m;
        bool is_stat = (m->mods & (MOD_STATIC | MOD_CLASS)) != 0;

        if (m->kind == DECL_LET || m->kind == DECL_VAR) {
            bool is_var = (m->kind == DECL_VAR);
            for (uint32_t b = 0; b < m->as.var_decl.binding_count; b++) {
                const AstPatternBinding *pb = &m->as.var_decl.bindings[b];
                if (!pb->pattern) continue;
                if (pb->pattern->kind != PAT_IDENT) {
                    TcType *whole = !pb->type ? tc_mk_tvar(ctx, TC_LIT_NONE, false)
                                  : pb->init && !is_bare_placeholder(pb->type) ? tc_resolve_open_type(ctx, pb->type)
                                  : tc_resolve_ast_type(ctx, pb->type);
                    if (!pb->type) ctx->tvars[whole->as.var.id].undecided = true;
                    hoist_pattern_members(ctx, td_idx, m, pb, pb->pattern, whole, is_var, is_stat);
                    continue;
                }
                const AstDecl *lazy = pb->storage_of ? pb->storage_of : pb->typed_by_getter ? m : NULL;
                TcType *mt = lazy ? tc_open_lazy_type(ctx, lazy) : !pb->type ? tc_mk_tvar(ctx, TC_LIT_NONE, false)
                           : pb->init && !is_bare_placeholder(pb->type) ? tc_resolve_open_type(ctx, pb->type)
                           : tc_resolve_ast_type(ctx, pb->type);
                if (!pb->type && !lazy) ctx->tvars[mt->as.var.id].undecided = true;
                if (pb->storage_of) mt = tc_mk_opt(ctx, mt);
                TcMemberDef md;
                memset(&md, 0, sizeof(md));
                md.name = pb->pattern->as.ident.name;
                md.kind = is_var ? TC_MEM_VAR : TC_MEM_LET;
                md.type = mt;
                tc_record_pattern_type(ctx, pb->pattern, mt);
                md.ret_type = mt;
                md.is_static = is_stat;
                bool has_setter = false;
                if (pb->has_accessor_block) {
                    bool has_get_or_set = false;
                    bool has_observer = false;
                    for (uint32_t a = 0; a < pb->accessor_count; a++) {
                        StrView ak = pb->accessors[a].kind;
                        if (tc_accessor_writes(&pb->accessors[a])) {
                            has_setter = true;
                            has_get_or_set = true;
                        } else if (tc_accessor_reads(&pb->accessors[a])) {
                            has_get_or_set = true;
                        } else if (sv_eq_cstr(ak, "willSet") || sv_eq_cstr(ak, "didSet")) {
                            has_observer = true;
                        }
                    }
                    if ((has_observer && !has_get_or_set) ||
                        (!has_get_or_set && pb->init != NULL)) {
                        md.is_computed = false;
                        has_setter = is_var;
                    } else if (has_get_or_set || pb->accessor_count == 0) {
                        md.is_computed = true;
                    } else {
                        md.is_computed = false;
                        has_setter = is_var;
                    }
                }
                if (!ctx->opts.image && (m->mods & MOD_OPTIONAL) && ctx->typedefs[td_idx].kind == TC_NOM_PROTOCOL)
                    md.type = md.ret_type = tc_mk_opt(ctx, mt);
                md.is_mutable = is_var && (!md.is_computed || has_setter);
                md.has_init_expr = (pb->init != NULL);
                md.ast_decl = m;
                const AstAccessor *get = tc_getter(m, md.name);
                md.is_throws = get && get->is_throws;
                md.is_async = get && get->is_async;
                tc_typedef_add_member(ctx, &ctx->typedefs[td_idx], md);
            }
        } else if (m->kind == DECL_ENUM_CASE) {
            for (uint32_t e = 0; e < m->as.enum_case.elem_count; e++) {
                const AstEnumCaseElem *ce = &m->as.enum_case.elems[e];
                TcMemberDef md;
                memset(&md, 0, sizeof(md));
                md.name = ce->name.name;
                md.ast_decl = m;
                md.kind = TC_MEM_CASE;
                md.is_static = true;
                md.ret_type = self_ty;
                md.type = self_ty;
                if (ce->has_assoc_params && ce->assoc_count > 0) {
                    md.param_count = ce->assoc_count;
                    md.params = tc_alloc_params(ctx, ce->assoc_count);
                    for (uint32_t p = 0; p < ce->assoc_count; p++) {
                        const AstParam *ap = &ce->assoc_params[p];
                        StrView lbl = ap->label.len > 0 ? ap->label
                                    : (ap->name.name.len > 0 ? ap->name.name : sv_from_cstr("_"));
                        md.params[p].label = arena_copy_sv(&ctx->arena, lbl);
                        md.params[p].internal_name = arena_copy_sv(&ctx->arena, ap->name.name);
                        md.params[p].type = tc_resolve_ast_type(ctx, ap->type);
                        md.params[p].has_default = (ap->default_val != NULL);
                    }
                }
                tc_typedef_add_member(ctx, &ctx->typedefs[td_idx], md);
            }
        } else if (m->kind == DECL_FUNC || m->kind == DECL_INIT || m->kind == DECL_SUBSCRIPT) {
            uint32_t ng = 0;
            TcGenParamInfo *gps = tc_collect_gen_params(ctx, &m->as.func_decl.generics, &ng);
            tc_open_opaque_params(ctx, m, &gps, &ng);
            for (uint32_t k = 0; k < ng; ++k) gps[k].constraint = member_bound(ctx, td_idx, gps[k].constraint);
            uint32_t sg2 = tc_push_gen_params(ctx, gps, ng);
            bool saved_silent_b = ctx->silent, saved_spec_err_b = ctx->spec_had_error;
            uint32_t saved_bound_errs = ctx->error_count, saved_bound_diags = ctx->diags.count;
            const AstType *saved_outer_bounds[64];
            uint32_t outer_n = sg2 < 64u ? sg2 : 64u;
            for (uint32_t bi = 0; bi < outer_n; ++bi) saved_outer_bounds[bi] = ctx->active_gens[bi].constraint;
            ctx->silent = true;
            ctx->spec_had_error = false;
            tc_note_bounds(ctx, &m->as.func_decl.where_clause);
            bool note_failed = ctx->spec_had_error || ctx->error_count != saved_bound_errs;
            ctx->error_count = saved_bound_errs;
            ctx->diags.count = saved_bound_diags;
            ctx->silent = saved_silent_b;
            ctx->spec_had_error = saved_spec_err_b;
            uint32_t np = m->as.func_decl.param_count;
            TcFuncParamInfo *ps = tc_alloc_params(ctx, np);
            for (uint32_t p = 0; p < np; p++) {
                const AstParam *ap = &m->as.func_decl.params[p];
                StrView lbl = ap->label.len > 0 ? ap->label : ap->name.name;
                /* For a single spelling the parser records both views of
                 * the same token. A subscript uses it only as a local name.
                 * Two tokens can have identical text and still be labeled. */
                if (m->kind == DECL_SUBSCRIPT && (!ap->label.len ||
                    ap->label.ptr + (ap->name.backticked ? 1 : 0) == ap->name.name.ptr))
                    lbl = sv_from_cstr("_");
                ps[p].label = arena_copy_sv(&ctx->arena, lbl.len > 0 ? lbl : sv_from_cstr("_"));
                ps[p].internal_name = arena_copy_sv(&ctx->arena, ap->name.name);
                ps[p].is_inout = tc_written_inout(ap->type);
                ps[p].is_variadic = ap->is_variadic;
                ps[p].has_default = (ap->default_val != NULL);
                ps[p].type = tc_signature_type(ctx, ap->type, gps, ng);
                tc_note_param(ctx, &ps[p], ap);
            }
            TcMemberDef md;
            memset(&md, 0, sizeof(md));
            if (m->kind == DECL_INIT) {
                bool derived = ctx->opts.derived && ctx->opts.derived(ctx->opts.derived_data, m);
                if (!derived && !is_extension) ctx->typedefs[td_idx].has_explicit_init = true;
                if (!derived && !is_extension && !(m->mods & MOD_CONVENIENCE)) {
                    ctx->typedefs[td_idx].has_designated_init = true;
                    if (m->mods & (MOD_OVERRIDE | MOD_REQUIRED)) ctx->typedefs[td_idx].overrides_init = true;
                }
                md.name = sv_from_cstr("init");
                md.kind = TC_MEM_INIT;
                md.is_forced_init = ctx->opts.image && sv_eq_cstr(m->as.func_decl.failable, "!");
                md.is_failable_init = md.is_forced_init || sv_eq_cstr(m->as.func_decl.failable, "?");
                md.ret_type = tc_init_result(ctx, self_ty, md.is_failable_init, md.is_forced_init);
            } else if (m->kind == DECL_SUBSCRIPT) {
                md.name = sv_from_cstr("subscript");
                md.kind = TC_MEM_SUBSCRIPT;
                md.ret_type = m->as.func_decl.ret_type ? tc_signature_type(ctx, m->as.func_decl.ret_type, gps, ng) : tc_mk_void(ctx);
                md.is_mutable = tc_subscript_writes(m);
            } else {
                md.name = m->as.func_decl.name.name;
                md.kind = TC_MEM_FUNC;
                md.ret_type = m->as.func_decl.ret_type ? tc_signature_type(ctx, m->as.func_decl.ret_type, gps, ng) : tc_mk_void(ctx);
            }
            for (uint32_t p = 0; p < np; ++p) tc_imply_bounds(ctx, gps, ng, ps[p].type, 0);
            tc_imply_bounds(ctx, gps, ng, md.ret_type, 0);
            tc_imply_class_bounds(ctx, gps, ng, &m->as.func_decl.where_clause);
            if (note_failed) {
                for (uint32_t gi = 0; gi < ng && sg2 + gi < ctx->active_gen_count; ++gi)
                    ctx->active_gens[sg2 + gi].constraint = gps[gi].constraint;
                uint32_t saved_eqs = ctx->body_eq_count, saved_homes = ctx->bound_home_count, saved_assumed = ctx->assumed_count;
                tc_assume_signature(ctx, ps, np, md.ret_type, true);
                tc_note_bounds(ctx, &m->as.func_decl.where_clause);
                ctx->body_eq_count = saved_eqs;
                ctx->bound_home_count = saved_homes;
                ctx->assumed_count = saved_assumed;
            }
            for (uint32_t bi = 0; bi < outer_n; ++bi) ctx->active_gens[bi].constraint = saved_outer_bounds[bi];
            md.params = ps;
            md.param_count = np;
            md.gen_params = gps;
            md.gen_param_count = ng;
            md.is_static = is_stat;
            md.is_mutating = (m->mods & MOD_MUTATING) != 0;
            md.is_throws = (m->mods & MOD_THROWS) != 0;
            md.is_async = (m->mods & MOD_ASYNC) != 0;
            const AstAccessor *get = m->kind == DECL_SUBSCRIPT ? tc_getter(m, md.name) : NULL;
            if (get) {
                md.is_throws = get->is_throws;
                md.is_async = get->is_async;
            }
            md.ast_decl = m;
            tc_pop_gen_params(ctx, sg2);
            tc_typedef_add_member(ctx, &ctx->typedefs[td_idx], md);
        } else if (m->kind == DECL_STRUCT || m->kind == DECL_CLASS || m->kind == DECL_ENUM ||
                   m->kind == DECL_ACTOR || m->kind == DECL_PROTOCOL) {
            uint32_t nested = tc_typedef_of_decl(ctx, m);
            if (nested != TC_NO_INDEX)
                tc_hoist_type_members(ctx, nested, m->as.type_decl.members, m->as.type_decl.member_count, false);
        }
    }
    ctx->typed_decl = saved_decl;

    TcTypeDef *td = &ctx->typedefs[td_idx];

    /* The synthesized initializers are internal. */
    bool gets_init = !is_extension && (!ctx->reading || ctx->reading->tested);

    /* Synthesize memberwise init for structs without explicit init (not for extensions) */
    if (gets_init && td->kind == TC_NOM_STRUCT && !td->has_explicit_init && !td->is_builtin && !td->is_from_sdk) {
        uint32_t cap = td->member_count;
        TcFuncParamInfo *tmp = cap ? TC_SCRATCH_N(ctx, TcFuncParamInfo, cap) : NULL;
        uint64_t *levels = cap ? TC_SCRATCH_N(ctx, uint64_t, cap) : NULL;
        uint64_t needed = 0;
        uint32_t np = 0;
        for (uint32_t i = 0; i < td->member_count; i++) {
            TcMemberDef *fm = &td->members[i];
            if (fm->is_static || (fm->is_computed && !init_accessor(fm))) continue;
            if (fm->kind != TC_MEM_VAR && fm->kind != TC_MEM_LET) continue;
            if (fm->kind == TC_MEM_LET && fm->has_init_expr) continue;
            if (initialized_through(td, fm)) continue;
            memset(&tmp[np], 0, sizeof(tmp[np]));
            const TcMemberDef *lazy = lazy_property(td, fm), *named = lazy ? lazy : fm;
            tmp[np].label = named->name;
            tmp[np].internal_name = named->name;
            tmp[np].type = fm->type;
            tmp[np].has_default = fm->has_init_expr || starts_as_nil(fm);
            levels[np] = named->ast_decl ? named->ast_decl->mods & (MOD_PRIVATE | MOD_FILEPRIVATE) : 0;
            const bool is_set = tmp[np].has_default;
            /* `@Builder var content: Content` takes a closure that builds the value. */
            if (fm->ast_decl && fm->ast_decl->attrs.count) {
                tmp[np].attrs = &fm->ast_decl->attrs;
                tmp[np].builder = tc_bind_builder(ctx, tmp[np].attrs);
                if (tc_has_unread_attribute(ctx, tmp[np].attrs)) {
                    tmp[np].type = tc_mk_unknown(ctx);
                    tmp[np].has_default = true;
                }
                fm = &ctx->typedefs[td_idx].members[i];
                if (tc_unwrap_alias(ctx, tc_resolve(ctx, fm->type))->kind != TC_TY_FUNC && tmp[np].builder) {
                    tmp[np].type = tc_mk_func(ctx, NULL, 0, fm->type, false, false);
                }
                td = &ctx->typedefs[td_idx];
            }
            if (!is_set) needed |= levels[np] ? levels[np] : MOD_INTERNAL;
            np++;
        }
        add_struct_inits(ctx, td_idx, self_ty, tmp, levels, np, needed);
        td = &ctx->typedefs[td_idx];
    }

    /* Synthesize default empty init() for ROOT classes without explicit init (not for extensions).
       Subclasses inherit designated initializers from their superclass via collect_members_rec,
       avoiding bogus duplicate init() ambiguity or invalid init() synthesis. */
    if (gets_init && (td->kind == TC_NOM_CLASS || td->kind == TC_NOM_ACTOR) &&
        !td->has_designated_init && !td->is_builtin && !td->is_from_sdk && !has_plain_init(td)) {
        bool has_superclass = false;
        for (uint32_t h = 0; h < td->inherit_count; h++) {
            StrView inh = td->inherits[h];
            uint32_t p_idx = tc_find_typedef_idx(ctx, inh);
            if (p_idx == TC_NO_INDEX) p_idx = tc_sdk_find_and_register_type(ctx, sv_empty(), inh);
            if (p_idx != TC_NO_INDEX && ctx->typedefs[p_idx].kind == TC_NOM_CLASS) {
                has_superclass = true;
                break;
            }
        }
        td = &ctx->typedefs[td_idx];
        if (!has_superclass) {
            bool all_defaulted = true;
            for (uint32_t i = 0; i < td->member_count; i++) {
                TcMemberDef *fm = &td->members[i];
                if (fm->is_static || fm->is_computed) continue;
                const TcMemberDef *through = initialized_through(td, fm);
                if (through && (through->has_init_expr || starts_as_nil(through))) continue;
                if ((fm->kind == TC_MEM_VAR || fm->kind == TC_MEM_LET) && !fm->has_init_expr) {
                    TcType *ft = tc_resolve(ctx, fm->type);
                    /* A wrapper can supply the value itself. */
                    if (fm->ast_decl && fm->ast_decl->attrs.count) continue;
                    if (fm->kind == TC_MEM_VAR && starts_as_nil(fm)) continue;
                    if (ft->kind != TC_TY_OPTIONAL) { all_defaulted = false; break; }
                }
            }
            if (all_defaulted) {
                TcMemberDef init_m;
                memset(&init_m, 0, sizeof(init_m));
                init_m.name = sv_from_cstr("init");
                init_m.kind = TC_MEM_INIT;
                init_m.ret_type = self_ty;
                tc_typedef_add_member(ctx, &ctx->typedefs[td_idx], init_m);
                td = &ctx->typedefs[td_idx];
            }
        }
    }

    /* Synthesize rawValue & init?(rawValue:) for raw-typed enums (not for extensions) */
    if (!is_extension && td->kind == TC_NOM_ENUM && td->raw_type) {
        TcType *rt = td->raw_type;
        tc_typedef_add_member(ctx, &ctx->typedefs[td_idx], tc_make_builtin_prop(ctx, "rawValue", rt, false));
        TcFuncParamInfo *ps = tc_alloc_params(ctx, 1);
        ps[0] = tc_mk_p(ctx, "rawValue", rt, false);
        TcMemberDef im = tc_make_builtin_fn(ctx, "init", ps, 1, tc_mk_opt(ctx, self_ty), NULL, 0, false, false, false);
        im.kind = TC_MEM_INIT;
        im.is_failable_init = true;
        tc_typedef_add_member(ctx, &ctx->typedefs[td_idx], im);
    }
    if (ctx->typedefs[td_idx].kind == TC_NOM_ENUM && ctx->typedefs[td_idx].raw_type)
        drop_made_raw_members(&ctx->typedefs[td_idx], first_new);

    ctx->cur_self_type = saved_self;
    ctx->cur_owner_idx = saved_owner;
    ctx->in_extension = saved_extension;
    tc_pop_gen_params(ctx, saved_g);
}

static bool is_type_decl(const AstDecl *d) {
    return d->kind == DECL_STRUCT || d->kind == DECL_CLASS || d->kind == DECL_ENUM ||
           d->kind == DECL_PROTOCOL || d->kind == DECL_ACTOR;
}

/* The types written directly inside a type or extension. */
static void declare_nested(TcContext *ctx, uint32_t outer, AstDecl *const *members, uint32_t count,
                           const AstWhereClause *where) {
    declare_associated(ctx, outer, members, count, where);
    for (uint32_t i = 0; i < count; ++i) {
        const AstDecl *m = members[i];
        if (!m || (!is_type_decl(m) && (m->kind != DECL_TYPEALIAS || !m->as.alias_decl.generics.param_count))) continue;
        uint32_t tid = tc_hoist_type_header(ctx, m, outer);
        if (tid == TC_NO_INDEX) continue;
        ctx->typedefs[tid].in_extension = where != NULL;
        ctx->typedefs[tid].where_around = where;
        ctx->typedefs[tid].needs_testable = tc_needs_testable(ctx, m, where ? ctx->reading_access : 0);
    }
}

/* Register a declared type and everything nested in it by name only. A
 * nested type is known by its whole path and starts with the generic
 * parameters of the type around it. */
uint32_t tc_hoist_type_header(TcContext *ctx, const AstDecl *d, uint32_t outer) {
    TcNomKind nk = TC_NOM_STRUCT;
    if (d->kind == DECL_STRUCT) nk = TC_NOM_STRUCT;
    else if (d->kind == DECL_CLASS) nk = TC_NOM_CLASS;
    else if (d->kind == DECL_ENUM) nk = TC_NOM_ENUM;
    else if (d->kind == DECL_PROTOCOL) nk = TC_NOM_PROTOCOL;
    else if (d->kind == DECL_ACTOR) nk = TC_NOM_ACTOR;
    else if (d->kind == DECL_TYPEALIAS) nk = TC_NOM_TYPEALIAS;
    else return TC_NO_INDEX;

    bool alias = d->kind == DECL_TYPEALIAS;
    StrView name = alias ? d->as.alias_decl.name.name : d->as.type_decl.name.name;
    if (outer != TC_NO_INDEX) {
        StrView on = ctx->typedefs[outer].name;
        name = sv_from_cstr(tc_arena_printf(&ctx->arena, "%.*s.%.*s", (int)on.len, on.ptr,
                                            (int)name.len, name.ptr));
    }
    else name = tc_module_type_name(ctx, d, name);
    uint32_t idx = tc_add_typedef(ctx, ctx->reading ? ctx->reading->source.name : sv_from_cstr("Main"), name, nk);
    ctx->typedefs[idx].ast_decl = d;
    ctx->typedefs[idx].needs_testable = tc_needs_testable(ctx, d, 0);
    uint32_t own = 0, inherited = 0;
    TcGenParamInfo *gps = NULL;
    /* The names in angle brackets after a protocol are associated types. */
    if (nk != TC_NOM_PROTOCOL)
        gps = tc_collect_gen_params(ctx, alias ? &d->as.alias_decl.generics : &d->as.type_decl.generics, &own);
    if (outer != TC_NO_INDEX) {
        const TcTypeDef *od = &ctx->typedefs[outer];
        ctx->typedefs[idx].parent = outer + 1u;
        ctx->type_epoch++;
        inherited = od->kind == TC_NOM_PROTOCOL ? 0 : od->gen_param_count;
        if (inherited) {
            TcGenParamInfo *all = ARENA_ALLOC_N(&ctx->arena, TcGenParamInfo, inherited + own);
            memcpy(all, od->gen_params, sizeof(TcGenParamInfo) * inherited);
            if (own) memcpy(all + inherited, gps, sizeof(TcGenParamInfo) * own);
            gps = all;
            ctx->typedefs[idx].outer_name_len = od->outer_name_len ? od->outer_name_len : od->name.len;
            ctx->typedefs[idx].outer_gens = inherited;
        }
    }
    ctx->typedefs[idx].gen_params = gps;
    ctx->typedefs[idx].gen_param_count = inherited + own;
    if (!alias) declare_nested(ctx, idx, d->as.type_decl.members, d->as.type_decl.member_count, NULL);
    return idx;
}

/* Everything about the declared types from `first` on that member
 * signatures can depend on. */
static uint32_t extended_type(TcContext *ctx, const AstDecl *d);

/* An alias or a result builder can ask which extension states a conformance.
 * Record direct extensions first, since finding the others resolves aliases. */
static void note_extensions(TcContext *ctx, const SourceFile *const *files, size_t count, uint32_t first_file) {
    for (unsigned pass = 0; pass < 2u; ++pass)
        for (size_t f = 0; f < count; ++f)
            for (uint32_t i = 0; files[f] && i < files[f]->decl_count; ++i) {
                const AstDecl *d = files[f]->decls[i];
                if (!d || d->kind != DECL_EXTENSION || !d->as.type_decl.ext_type) continue;
                ctx->cur_file = first_file + (uint32_t)f;
                TcNameRef ref;
                TcType *owner;
                bool direct = tc_lookup_written_type(ctx, d->as.type_decl.ext_type, &ref, &owner) &&
                              ref.tid < ctx->typedef_count && ctx->typedefs[ref.tid].kind != TC_NOM_TYPEALIAS;
                if (direct != (pass == 0)) continue;
                uint32_t tid = direct ? ref.tid : extended_type(ctx, d);
                if (tid != TC_NO_INDEX) tc_image_note_extension(ctx, tid, d, ctx->cur_file);
            }
}

/* Lock generic bounds written in an imported module to that module's own
 * declarations so same-named protocols from sibling imports cannot shadow them. */
static AstType *owner_type_ast(TcContext *ctx, uint32_t tid, SrcLoc loc);
static const AstType *qualify_imported_bound(TcContext *ctx, const AstType *at, unsigned depth) {
    if (!ctx->reading || !at || depth > 8u) return at;
    if (at->kind == TYPE_COMPOSITION) {
        bool changed = false;
        AstType **parts = ARENA_ALLOC_N(&ctx->arena, AstType *, at->as.comp.type_count);
        for (uint32_t i = 0; i < at->as.comp.type_count; ++i) {
            parts[i] = (AstType *)qualify_imported_bound(ctx, at->as.comp.types[i], depth + 1u);
            if (parts[i] != at->as.comp.types[i]) changed = true;
        }
        if (!changed) return at;
        AstType *copy = ARENA_ALLOC(&ctx->arena, AstType);
        *copy = *at;
        copy->as.comp.types = parts;
        return copy;
    }
    if (at->kind == TYPE_EXISTENTIAL || at->kind == TYPE_ATTRIBUTED) {
        AstType *inner = at->kind == TYPE_EXISTENTIAL ? at->as.unary.inner : at->as.attributed.inner;
        AstType *q = (AstType *)qualify_imported_bound(ctx, inner, depth + 1u);
        if (q == inner) return at;
        AstType *copy = ARENA_ALLOC(&ctx->arena, AstType);
        *copy = *at;
        if (at->kind == TYPE_EXISTENTIAL) copy->as.unary.inner = q;
        else copy->as.attributed.inner = q;
        return copy;
    }
    if (at->kind != TYPE_NAMED) return at;
    bool changed = false;
    AstType **new_args = NULL;
    if (at->as.named.generic_arg_count) {
        new_args = ARENA_ALLOC_N(&ctx->arena, AstType *, at->as.named.generic_arg_count);
        for (uint32_t i = 0; i < at->as.named.generic_arg_count; ++i) {
            new_args[i] = (AstType *)qualify_imported_bound(ctx, at->as.named.generic_args[i], depth + 1u);
            if (new_args[i] != at->as.named.generic_args[i]) changed = true;
        }
    }
    AstType *base = at->as.named.base;
    if (!base && !sv_eq_cstr(at->as.named.name.name, "AnyObject") && !sv_eq_cstr(at->as.named.name.name, "Any")) {
        TcNameRef ref = {.tid = TC_NO_INDEX};
        TcType *owner = NULL;
        uint32_t gen_id = 0;
        if (!tc_lookup_active_gen(ctx, at->as.named.name.name, &gen_id) &&
            tc_lookup_written_type(ctx, at, &ref, &owner) && ref.tid < ctx->typedef_count) {
            const TcTypeDef *td = &ctx->typedefs[ref.tid];
            if (!td->is_local && td->ast_decl && sv_eq(td->module, ctx->reading->source.name)) {
                if (td->parent) {
                    base = owner_type_ast(ctx, td->parent - 1u, at->loc);
                } else {
                    base = ARENA_ALLOC(&ctx->arena, AstType);
                    base->kind = TYPE_NAMED;
                    base->loc = at->loc;
                    base->as.named.name.name = td->module;
                    base->as.named.is_module = true;
                    base->as.named.name.is_module = true;
                }
                changed = true;
            }
        }
    }
    if (!changed) return at;
    AstType *copy = ARENA_ALLOC(&ctx->arena, AstType);
    *copy = *at;
    copy->as.named.base = base;
    if (new_args) copy->as.named.generic_args = new_args;
    return copy;
}

static void hoist_type_facts(TcContext *ctx, uint32_t first, const SourceFile *const *files, size_t count,
                             uint32_t first_file) {
    uint32_t end = ctx->typedef_count;
    for (uint32_t i = first; i < end; ++i) {
        if (!ctx->typedefs[i].ast_decl) continue;
        /* A type of a module read before has what its extensions there added by now. */
        if (!ctx->reading && tc_is_imported(ctx->typedefs[i].file)) continue;
        ctx->cur_file = ctx->typedefs[i].file;
        /* Those of another module are complete, with what its extensions added. */
        if (ctx->reading || !tc_is_imported(ctx->cur_file)) tc_set_inherits(ctx, i);
        if (ctx->reading && ctx->typedefs[i].gen_param_count) {
            TcTypeScope saved;
            tc_enter_type(ctx, i, &saved);
            for (uint32_t g = 0; g < ctx->typedefs[i].gen_param_count; ++g) {
                if (ctx->typedefs[i].gen_params[g].constraint)
                    ctx->typedefs[i].gen_params[g].constraint =
                        qualify_imported_bound(ctx, ctx->typedefs[i].gen_params[g].constraint, 0);
            }
            tc_leave_type(ctx, &saved);
        }
    }
    note_extensions(ctx, files, count, first_file);
    end = ctx->typedef_count;
    /* A library type can have aliases from an extension in this module. */
    for (uint32_t i = first; i < end; ++i) {
        if (ctx->typedefs[i].ast_decl) ctx->cur_file = ctx->typedefs[i].file;
        else if (!ctx->typedefs[i].associated) continue;
        if (ctx->typedefs[i].kind == TC_NOM_TYPEALIAS) (void)tc_alias_target(ctx, i);
        else resolve_associated(ctx, i);
    }
}

/* A type declared in a function body. Trial checks can visit the same
 * declaration several times. */
void tc_hoist_local_type(TcContext *ctx, const AstDecl *d) {
    if (!is_type_decl(d) && d->kind != DECL_TYPEALIAS) return;
    uint32_t tid = tc_typedef_of_decl(ctx, d);
    bool fresh = tid == TC_NO_INDEX;
    if (fresh) {
        uint32_t file = ctx->cur_file;
        tid = tc_hoist_type_header(ctx, d, TC_NO_INDEX);
        ctx->typedefs[tid].is_local = true;
        ctx->type_epoch++;
        ctx->typedefs[tid].lexical = ctx->cur_owner_idx == TC_NO_INDEX ? 0 : ctx->cur_owner_idx + 1u;
        ctx->typedefs[tid].in_extension = ctx->in_extension;
        if (ctx->in_extension) ctx->typedefs[tid].where_around = ctx->self_where;
        ctx->cur_file = file;
    }
    TcSymbol *sym = ARENA_ALLOC(&ctx->arena, TcSymbol);
    sym->name = tc_last_name(ctx->typedefs[tid].name);
    sym->kind = TC_SYM_TYPE;
    sym->type_def_idx = tid;
    sym->ast_decl = d;
    sym->next = ctx->cur_scope->syms;
    ctx->cur_scope->syms = sym;
}

/* A trial that is taken back takes the types with it that it has found for properties. A type and those nested in it were
 * entered one behind the other. */
static void infer_local_type_again(TcContext *ctx, uint32_t tid) {
    for (uint32_t i = tid; i < ctx->typedef_count; ++i) {
        uint32_t root = i;
        while (root != tid && ctx->typedefs[root].parent) root = ctx->typedefs[root].parent - 1u;
        if (root != tid) return;
        if (ctx->typedefs[i].members_hoisted) (void)tc_infer_stored_types(ctx, i);
    }
}

/* The member signatures of the local types of one body, once all of their
 * names are known. */
void tc_hoist_local_members(TcContext *ctx, AstStmt *const *stmts, uint32_t count) {
    uint32_t file = ctx->cur_file, first = TC_NO_INDEX;
    for (uint32_t i = 0; i < count; ++i) {
        const AstDecl *d = stmts[i] && stmts[i]->kind == STMT_DECL ? stmts[i]->as.decl : NULL;
        if (!d || (!is_type_decl(d) && d->kind != DECL_TYPEALIAS)) continue;
        uint32_t tid = tc_typedef_of_decl(ctx, d);
        if (tid == TC_NO_INDEX) continue;
        if (ctx->typedefs[tid].members_hoisted) infer_local_type_again(ctx, tid);
        else if (tid < first) first = tid;
    }
    ctx->cur_file = file;
    if (first == TC_NO_INDEX) return;
    uint32_t end = ctx->typedef_count;
    hoist_type_facts(ctx, first, NULL, 0, 0);
    for (uint32_t tid = first; tid < end; ++tid) {
        const AstDecl *d = ctx->typedefs[tid].ast_decl;
        if (!d || !ctx->typedefs[tid].is_local || ctx->typedefs[tid].members_hoisted) continue;
        ctx->typedefs[tid].members_hoisted = true;
        if (d->kind != DECL_TYPEALIAS)
            tc_hoist_type_members(ctx, tid, d->as.type_decl.members, d->as.type_decl.member_count, false);
        tc_rmod_synthesize_case_iterable(ctx, tid);
    }
    for (uint32_t tid = first; tid < end; ++tid) tc_open_type_wrappers(ctx, tid);
    for (uint32_t tid = first; tid < end; ++tid)
        if (tc_in_local_type(ctx, tid)) (void)tc_infer_stored_types(ctx, tid);
    ctx->tvar_kept = ctx->tvar_count;          /* the members outlive the trial that enters them, with their open types */
    ctx->cur_file = file;
}

/* Whether a type is local to a function body or nested in one that is. */
bool tc_in_local_type(const TcContext *ctx, uint32_t tid) {
    while (!ctx->typedefs[tid].is_local && ctx->typedefs[tid].parent) tid = ctx->typedefs[tid].parent - 1u;
    return ctx->typedefs[tid].is_local;
}

const AstDecl *tc_type_in_body(const TcContext *ctx, uint32_t index) {
    return ctx && index < ctx->typedef_count && tc_in_local_type(ctx, index) ? ctx->typedefs[index].ast_decl : NULL;
}

/* The bodies inside a local type can use the names around it, so they are
 * checked where it stands. A trial leaves them for the committed check. */
void tc_check_local_type(TcContext *ctx, const AstDecl *d) {
    uint32_t tid = tc_typedef_of_decl(ctx, d), end = ctx->typedef_count;
    if (tid == TC_NO_INDEX || d->kind == DECL_TYPEALIAS) return;
    /* A captured self belongs to the function around the type. */
    tc_push_scope(ctx);
    tc_note_body(ctx, d);
    const TcScope *around = ctx->type_scope;
    ctx->type_scope = ctx->cur_scope;
    tc_scope_add_var(ctx, sv_from_cstr("self"), NULL, false);
    for (uint32_t i = tid; i < end; ++i) {
        uint32_t root = i;
        while (root != tid && ctx->typedefs[root].parent) root = ctx->typedefs[root].parent - 1u;
        if (root != tid) continue;
        tc_check_member_bodies(ctx, i);
        if (ctx->silent) ctx->typedefs[i].bodies_checked = false;
    }
    ctx->type_scope = around;
    tc_pop_scope(ctx);
}

/* Library types do not list all protocols that an extension here can add members to. */
static void note_extended(TcContext *ctx, uint32_t tid) {
    if (ctx->typedefs[tid].kind != TC_NOM_PROTOCOL || ctx->typedefs[tid].ast_decl) return;
    for (uint32_t i = 0; i < ctx->extended_count; ++i) if (ctx->extended_protocols[i] == tid) return;
    if (ctx->extended_count == ctx->extended_cap) {
        uint32_t cap = ctx->extended_cap ? ctx->extended_cap * 2u : 16u;
        uint32_t *all = ARENA_ALLOC_N(&ctx->arena, uint32_t, cap);
        if (ctx->extended_count) memcpy(all, ctx->extended_protocols, sizeof(*all) * ctx->extended_count);
        ctx->extended_protocols = all;
        ctx->extended_cap = cap;
    }
    ctx->extended_protocols[ctx->extended_count++] = tid;
}

/* extension Box<Int>, extension [Int], extension IntOuter.Inner, and extension QB
 * (where typealias QB<T: Q> = Box<T>) carry the alias's arguments or requirements. */
static const AstWhereClause *alias_extension_where(TcContext *ctx, const AstDecl *alias, const AstWhereClause *written,
                                                   const TcTypeDef *td, SrcLoc loc) {
    const AstType *target = alias->as.alias_decl.aliased_type;
    const AstGenericClause *gc = &alias->as.alias_decl.generics;
    const AstWhereClause *aw = &alias->as.alias_decl.where_clause;
    if (!target || target->kind != TYPE_NAMED || target->as.named.generic_arg_count != td->gen_param_count ||
        gc->param_count != td->gen_param_count)
        return written;
    for (uint32_t i = 0; i < gc->param_count; ++i) {
        const AstType *arg = target->as.named.generic_args[i];
        while (arg && arg->kind == TYPE_ATTRIBUTED) arg = arg->as.attributed.inner;
        if (!arg || arg->kind != TYPE_NAMED || arg->as.named.base || arg->as.named.generic_arg_count ||
            !sv_eq(arg->as.named.name.name, gc->params[i].name.name))
            return written;
    }
    uint32_t extra = 0;
    for (uint32_t i = 0; i < gc->param_count; ++i)
        if (gc->params[i].constraint) ++extra;
    extra += aw->req_count;
    if (!extra) return written;
    uint32_t given = written->req_count;
    AstGenericReq *reqs = ARENA_ALLOC_N(&ctx->arena, AstGenericReq, given + extra);
    if (given) memcpy(reqs, written->reqs, given * sizeof(*reqs));
    uint32_t out = given;
    for (uint32_t i = 0; i < gc->param_count; ++i) {
        if (!gc->params[i].constraint) continue;
        AstType *name = ARENA_ALLOC(&ctx->arena, AstType);
        name->kind = TYPE_NAMED;
        name->loc = loc;
        name->as.named.name.name = td->gen_params[i].name;
        reqs[out++] = (AstGenericReq){REQ_CONFORM, name, gc->params[i].constraint};
    }
    for (uint32_t i = 0; i < aw->req_count; ++i) {
        AstGenericReq req = aw->reqs[i];
        if (req.lhs && req.lhs->kind == TYPE_NAMED && !req.lhs->as.named.base && !req.lhs->as.named.generic_arg_count) {
            for (uint32_t k = 0; k < gc->param_count; ++k) {
                if (!sv_eq(req.lhs->as.named.name.name, gc->params[k].name.name)) continue;
                AstType *name = ARENA_ALLOC(&ctx->arena, AstType);
                name->kind = TYPE_NAMED;
                name->loc = req.lhs->loc;
                name->as.named.name.name = td->gen_params[k].name;
                req.lhs = name;
                break;
            }
        }
        reqs[out++] = req;
    }
    AstWhereClause *all = ARENA_ALLOC(&ctx->arena, AstWhereClause);
    *all = (AstWhereClause){reqs, out};
    return all;
}

static AstType *owner_type_ast(TcContext *ctx, uint32_t tid, SrcLoc loc) {
    uint32_t chain[16];
    uint32_t n = 0;
    for (uint32_t cur = tid; cur < ctx->typedef_count && n < 16u;) {
        chain[n++] = cur;
        uint32_t up = ctx->typedefs[cur].parent;
        if (!up) break;
        cur = up - 1u;
    }
    AstType *base = NULL;
    if (n && !ctx->typedefs[chain[n - 1u]].is_local) {
        StrView mod = ctx->typedefs[chain[n - 1u]].module;
        if ((!mod.len || sv_eq_cstr(mod, "Main")) && ctx->opts.module_name && *ctx->opts.module_name)
            mod = sv_from_cstr(ctx->opts.module_name);
        if (mod.len) {
            AstType *m = ARENA_ALLOC(&ctx->arena, AstType);
            m->kind = TYPE_NAMED;
            m->loc = loc;
            m->as.named.name.name = mod;
            m->as.named.is_module = true;
            m->as.named.name.is_module = true;
            base = m;
        }
    }
    while (n--) {
        AstType *part = ARENA_ALLOC(&ctx->arena, AstType);
        part->kind = TYPE_NAMED;
        part->loc = loc;
        part->as.named.base = base;
        part->as.named.name.name = tc_last_name(ctx->typedefs[chain[n]].name);
        base = part;
    }
    return base;
}

static AstType *qualify_in_alias_scope(TcContext *ctx, AstType *arg, uint32_t owner_tid, StrView alias_mod,
                                       unsigned depth) {
    if (!arg || (owner_tid >= ctx->typedef_count && !alias_mod.len) || depth > 8u) return arg;
    if (arg->kind == TYPE_ATTRIBUTED) {
        AstType *inner = qualify_in_alias_scope(ctx, arg->as.attributed.inner, owner_tid, alias_mod, depth + 1u);
        if (inner == arg->as.attributed.inner) return arg;
        AstType *copy = ARENA_ALLOC(&ctx->arena, AstType);
        *copy = *arg;
        copy->as.attributed.inner = inner;
        return copy;
    }
    if (arg->kind == TYPE_OPTIONAL || arg->kind == TYPE_ARRAY || arg->kind == TYPE_IUO) {
        AstType *inner = qualify_in_alias_scope(ctx, arg->as.unary.inner, owner_tid, alias_mod, depth + 1u);
        if (inner == arg->as.unary.inner) return arg;
        AstType *copy = ARENA_ALLOC(&ctx->arena, AstType);
        *copy = *arg;
        copy->as.unary.inner = inner;
        return copy;
    }
    if (arg->kind == TYPE_DICT) {
        AstType *k = qualify_in_alias_scope(ctx, arg->as.dict.key, owner_tid, alias_mod, depth + 1u);
        AstType *v = qualify_in_alias_scope(ctx, arg->as.dict.value, owner_tid, alias_mod, depth + 1u);
        if (k == arg->as.dict.key && v == arg->as.dict.value) return arg;
        AstType *copy = ARENA_ALLOC(&ctx->arena, AstType);
        *copy = *arg;
        copy->as.dict.key = k;
        copy->as.dict.value = v;
        return copy;
    }
    if (arg->kind == TYPE_TUPLE) {
        bool changed = false;
        AstTupleTypeElem *elems = ARENA_ALLOC_N(&ctx->arena, AstTupleTypeElem, arg->as.tuple.elem_count);
        for (uint32_t i = 0; i < arg->as.tuple.elem_count; ++i) {
            elems[i] = arg->as.tuple.elems[i];
            elems[i].type = qualify_in_alias_scope(ctx, arg->as.tuple.elems[i].type, owner_tid, alias_mod, depth + 1u);
            if (elems[i].type != arg->as.tuple.elems[i].type) changed = true;
        }
        if (!changed) return arg;
        AstType *copy = ARENA_ALLOC(&ctx->arena, AstType);
        *copy = *arg;
        copy->as.tuple.elems = elems;
        return copy;
    }
    if (arg->kind != TYPE_NAMED) return arg;
    AstType **new_args = NULL;
    bool changed = false;
    if (arg->as.named.generic_arg_count) {
        new_args = ARENA_ALLOC_N(&ctx->arena, AstType *, arg->as.named.generic_arg_count);
        for (uint32_t i = 0; i < arg->as.named.generic_arg_count; ++i) {
            new_args[i] = qualify_in_alias_scope(ctx, arg->as.named.generic_args[i], owner_tid, alias_mod, depth + 1u);
            if (new_args[i] != arg->as.named.generic_args[i]) changed = true;
        }
    }
    if (arg->as.named.base) {
        AstType *b = qualify_in_alias_scope(ctx, arg->as.named.base, owner_tid, alias_mod, depth + 1u);
        if (!changed && b == arg->as.named.base) return arg;
        AstType *copy = ARENA_ALLOC(&ctx->arena, AstType);
        *copy = *arg;
        copy->as.named.base = b;
        if (new_args) copy->as.named.generic_args = new_args;
        return copy;
    }
    AstType *base = NULL;
    uint32_t cur = owner_tid;
    for (unsigned guard = 0; cur < ctx->typedef_count && guard < 16u; ++guard) {
        TcNameRef nested;
        if (!ctx->typedefs[cur].gen_param_count &&
            tc_lookup_nested_type(ctx, cur, arg->as.named.name.name, &nested)) {
            base = owner_type_ast(ctx, cur, arg->loc);
            changed = true;
            break;
        }
        uint32_t up = ctx->typedefs[cur].parent;
        if (!up) break;
        cur = up - 1u;
    }
    if (!base && alias_mod.len) {
        uint32_t found = tc_find_typedef_idx_in_mod(ctx, alias_mod, arg->as.named.name.name);
        if (found != TC_NO_INDEX && !ctx->typedefs[found].parent &&
            sv_eq(ctx->typedefs[found].module, alias_mod)) {
            base = ARENA_ALLOC(&ctx->arena, AstType);
            base->kind = TYPE_NAMED;
            base->loc = arg->loc;
            base->as.named.name.name = alias_mod;
            base->as.named.is_module = true;
            base->as.named.name.is_module = true;
            changed = true;
        }
    }
    if (!changed) return arg;
    AstType *copy = ARENA_ALLOC(&ctx->arena, AstType);
    *copy = *arg;
    if (base) copy->as.named.base = base;
    if (new_args) copy->as.named.generic_args = new_args;
    return copy;
}

static uint32_t alias_owner_tid(TcContext *ctx, const TcNameRef *ref, TcType *owner) {
    if (owner) {
        TcType *unwrapped = tc_unwrap_alias(ctx, tc_resolve(ctx, owner));
        uint32_t otid = tc_get_type_def_for_type(ctx, unwrapped);
        if (otid < ctx->typedef_count) return otid;
    }
    if (ref->tid < ctx->typedef_count && ctx->typedefs[ref->tid].parent)
        return ctx->typedefs[ref->tid].parent - 1u;
    return TC_NO_INDEX;
}

static const AstType *unwrap_alias_type(TcContext *ctx, const AstType *type, const AstDecl **generic_alias,
                                        uint32_t *owner_tid_out, StrView *alias_mod_out) {
    if (generic_alias) *generic_alias = NULL;
    if (owner_tid_out) *owner_tid_out = TC_NO_INDEX;
    if (alias_mod_out) *alias_mod_out = sv_empty();
    for (unsigned guard = 0; type && type->kind == TYPE_NAMED && !type->as.named.generic_arg_count && guard < 8u; ++guard) {
        TcNameRef ref;
        TcType *owner;
        if (!tc_lookup_written_type(ctx, type, &ref, &owner)) break;
        const AstDecl *alias = ref.alias ? ref.decl : ref.tid < ctx->typedef_count ? ctx->typedefs[ref.tid].ast_decl : NULL;
        if (!alias || alias->kind != DECL_TYPEALIAS) break;
        uint32_t owner_tid = alias_owner_tid(ctx, &ref, owner);
        if (owner_tid_out) *owner_tid_out = owner_tid;
        if (alias_mod_out) {
            StrView mod = ref.tid < ctx->typedef_count ? ctx->typedefs[ref.tid].module
                        : owner_tid < ctx->typedef_count ? ctx->typedefs[owner_tid].module : sv_empty();
            if (mod.len && !tc_is_own_module(ctx, mod)) *alias_mod_out = mod;
        }
        if (alias->as.alias_decl.generics.param_count) {
            if (generic_alias) *generic_alias = alias;
            break;
        }
        type = alias->as.alias_decl.aliased_type;
    }
    return type;
}

static bool collides_with_gen(const TcTypeDef *td, StrView name) {
    for (uint32_t i = 0; i < td->gen_param_count; ++i)
        if (sv_eq(td->gen_params[i].name, name)) return true;
    return false;
}

/* Extension generic arguments are written outside the extended type's generic parameter scope. When an
 * unqualified type name collides with one of those parameters (e.g. `extension Box<Duration>`), qualify
 * it so the synthesized `where` requirement does not resolve to a self-equality tautology. */
static AstType *qualify_outside_gens(TcContext *ctx, AstType *arg, const TcTypeDef *td, unsigned depth) {
    if (!arg || !td->gen_param_count || depth > 8u) return arg;
    if (arg->kind == TYPE_ATTRIBUTED) {
        AstType *inner = qualify_outside_gens(ctx, arg->as.attributed.inner, td, depth + 1u);
        if (inner == arg->as.attributed.inner) return arg;
        AstType *copy = ARENA_ALLOC(&ctx->arena, AstType);
        *copy = *arg;
        copy->as.attributed.inner = inner;
        return copy;
    }
    if (arg->kind == TYPE_OPTIONAL || arg->kind == TYPE_ARRAY || arg->kind == TYPE_IUO) {
        AstType *inner = qualify_outside_gens(ctx, arg->as.unary.inner, td, depth + 1u);
        if (inner == arg->as.unary.inner) return arg;
        AstType *copy = ARENA_ALLOC(&ctx->arena, AstType);
        *copy = *arg;
        copy->as.unary.inner = inner;
        return copy;
    }
    if (arg->kind == TYPE_DICT) {
        AstType *k = qualify_outside_gens(ctx, arg->as.dict.key, td, depth + 1u);
        AstType *v = qualify_outside_gens(ctx, arg->as.dict.value, td, depth + 1u);
        if (k == arg->as.dict.key && v == arg->as.dict.value) return arg;
        AstType *copy = ARENA_ALLOC(&ctx->arena, AstType);
        *copy = *arg;
        copy->as.dict.key = k;
        copy->as.dict.value = v;
        return copy;
    }
    if (arg->kind == TYPE_TUPLE) {
        bool changed = false;
        AstTupleTypeElem *elems = ARENA_ALLOC_N(&ctx->arena, AstTupleTypeElem, arg->as.tuple.elem_count);
        for (uint32_t i = 0; i < arg->as.tuple.elem_count; ++i) {
            elems[i] = arg->as.tuple.elems[i];
            elems[i].type = qualify_outside_gens(ctx, arg->as.tuple.elems[i].type, td, depth + 1u);
            if (elems[i].type != arg->as.tuple.elems[i].type) changed = true;
        }
        if (!changed) return arg;
        AstType *copy = ARENA_ALLOC(&ctx->arena, AstType);
        *copy = *arg;
        copy->as.tuple.elems = elems;
        return copy;
    }
    if (arg->kind != TYPE_NAMED) return arg;
    AstType *base = arg->as.named.base ? qualify_outside_gens(ctx, arg->as.named.base, td, depth + 1u) : NULL;
    bool changed = base != arg->as.named.base;
    AstType **new_args = NULL;
    if (arg->as.named.generic_arg_count) {
        new_args = ARENA_ALLOC_N(&ctx->arena, AstType *, arg->as.named.generic_arg_count);
        for (uint32_t i = 0; i < arg->as.named.generic_arg_count; ++i) {
            new_args[i] = qualify_outside_gens(ctx, arg->as.named.generic_args[i], td, depth + 1u);
            if (new_args[i] != arg->as.named.generic_args[i]) changed = true;
        }
    }
    if (!arg->as.named.base && collides_with_gen(td, arg->as.named.name.name)) {
        TcNameRef ref;
        TcType *owner;
        if (tc_lookup_written_type(ctx, arg, &ref, &owner) && ref.tid < ctx->typedef_count) {
            const TcTypeDef *target = &ctx->typedefs[ref.tid];
            if (target->parent) {
                base = owner_type_ast(ctx, target->parent - 1u, arg->loc);
                changed = true;
            } else {
                StrView mod = target->module;
                if ((!mod.len || sv_eq_cstr(mod, "Main")) && ctx->opts.module_name && *ctx->opts.module_name)
                    mod = sv_from_cstr(ctx->opts.module_name);
                if (mod.len) {
                    base = ARENA_ALLOC(&ctx->arena, AstType);
                    base->kind = TYPE_NAMED;
                    base->loc = arg->loc;
                    base->as.named.name.name = mod;
                    base->as.named.is_module = true;
                    base->as.named.name.is_module = true;
                    changed = true;
                }
            }
        }
    }
    if (!changed) return arg;
    AstType *copy = ARENA_ALLOC(&ctx->arena, AstType);
    *copy = *arg;
    copy->as.named.base = base;
    if (new_args) copy->as.named.generic_args = new_args;
    return copy;
}

static const AstWhereClause *extension_where(TcContext *ctx, const AstDecl *d, uint32_t tid) {
    const AstWhereClause *written = &d->as.type_decl.where_clause;
    const AstType *orig = d->as.type_decl.ext_type;
    const AstDecl *generic_alias = NULL;
    uint32_t alias_tid = TC_NO_INDEX;
    StrView alias_mod = sv_empty();
    const TcTypeDef *td = &ctx->typedefs[tid];
    const AstType *type = unwrap_alias_type(ctx, orig, &generic_alias, &alias_tid, &alias_mod);
    if (generic_alias) return alias_extension_where(ctx, generic_alias, written, td, orig ? orig->loc : d->loc);
    AstType *const *args = NULL, *pair[2];
    uint32_t count = 0, given = written->req_count;
    if (!type) return written;
    if (type->kind == TYPE_NAMED) {
        args = type->as.named.generic_args;
        count = type->as.named.generic_arg_count;
        /* `extension IntOuter.Inner` specializes the outer prefix while leaving `Inner`'s own parameters open. */
        if (!count && type->as.named.base && td->outer_gens) {
            uint32_t base_alias_tid = TC_NO_INDEX;
            StrView base_alias_mod = sv_empty();
            const AstType *base = unwrap_alias_type(ctx, type->as.named.base, NULL, &base_alias_tid, &base_alias_mod);
            if (base && base->kind == TYPE_NAMED && base->as.named.generic_arg_count == td->outer_gens) {
                args = base->as.named.generic_args;
                count = base->as.named.generic_arg_count;
                alias_tid = base_alias_tid;
                alias_mod = base_alias_mod;
            }
        }
    } else if (type->kind == TYPE_ARRAY || type->kind == TYPE_OPTIONAL) {
        pair[0] = type->as.unary.inner;
        args = pair;
        count = 1;
    } else if (type->kind == TYPE_DICT) {
        pair[0] = type->as.dict.key;
        pair[1] = type->as.dict.value;
        args = pair;
        count = 2;
    }
    /* extension Collection<Int> does so for a primary associated type. */
    StrView names[TC_MAX_PRIMARY];
    bool protocol = td->kind == TC_NOM_PROTOCOL;
    if (!count || count > TC_MAX_PRIMARY ||
        (count != (protocol ? tc_protocol_primary(ctx, tid, count, names) : td->gen_param_count) &&
         (protocol || !td->outer_gens || count != td->outer_gens))) return written;
    AstGenericReq *reqs = ARENA_ALLOC_N(&ctx->arena, AstGenericReq, given + count);
    if (given) memcpy(reqs, written->reqs, given * sizeof(*reqs));
    for (uint32_t i = 0; i < count; ++i) {
        AstType *name = ARENA_ALLOC(&ctx->arena, AstType);
        name->kind = TYPE_NAMED;
        name->loc = type->loc;
        name->as.named.name.name = protocol ? names[i] : ctx->typedefs[tid].gen_params[i].name;
        AstType *rhs = (alias_tid != TC_NO_INDEX || alias_mod.len)
            ? qualify_in_alias_scope(ctx, args[i], alias_tid, alias_mod, 0)
            : qualify_outside_gens(ctx, args[i], td, 0);
        reqs[given + i] = (AstGenericReq){REQ_SAME_TYPE, name, rhs};
    }
    AstWhereClause *all = ARENA_ALLOC(&ctx->arena, AstWhereClause);
    *all = (AstWhereClause){reqs, given + count};
    return all;
}

static uint32_t extended_type(TcContext *ctx, const AstDecl *d) {
    const AstType *et = d->as.type_decl.ext_type;
    TcNameRef ref;
    TcType *owner;
    if (et && (et->kind == TYPE_ARRAY || et->kind == TYPE_DICT || et->kind == TYPE_OPTIONAL))
        return tc_get_type_def_for_type(ctx, tc_resolve_ast_type(ctx, et));
    if (!et || et->kind != TYPE_NAMED || !tc_lookup_written_type(ctx, et, &ref, &owner)) return TC_NO_INDEX;
    if (ref.tid < ctx->typedef_count && ctx->typedefs[ref.tid].kind != TC_NOM_TYPEALIAS) return ref.tid;
    TcType *target = ref.alias ? ref.alias : tc_alias_target(ctx, ref.tid);
    target = target ? tc_unwrap_alias(ctx, tc_resolve(ctx, target)) : NULL;
    if (!target || target->kind == TC_TY_GEN_PARAM) return TC_NO_INDEX;
    return tc_get_type_def_for_type(ctx, target);
}

/* Types nested through extensions. One extension can name a type that
 * another one declares, so repeat while that finds something new. */
static void declare_extension_types(TcContext *ctx, const SourceFile *const *files, size_t count, uint32_t first_file) {
    uint32_t total = 0, pending = 0;
    for (size_t f = 0; f < count; ++f)
        for (uint32_t i = 0; files[f] && i < files[f]->decl_count; ++i) {
            const AstDecl *d = files[f]->decls[i];
            if (!d || d->kind != DECL_EXTENSION) continue;
            for (uint32_t m = 0; m < d->as.type_decl.member_count; ++m) {
                const AstDecl *inner = d->as.type_decl.members[m];
                if (inner && (is_type_decl(inner) || inner->kind == DECL_TYPEALIAS)) { ++total; break; }
            }
        }
    if (!total) return;
    struct { const AstDecl *decl; uint32_t file; } *left = NULL;
    left = (void *)arena_alloc(&ctx->arena, sizeof(*left) * total, sizeof(void *));
    for (size_t f = 0; f < count; ++f)
        for (uint32_t i = 0; files[f] && i < files[f]->decl_count; ++i) {
            const AstDecl *d = files[f]->decls[i];
            if (!d || d->kind != DECL_EXTENSION) continue;
            for (uint32_t m = 0; m < d->as.type_decl.member_count; ++m) {
                const AstDecl *inner = d->as.type_decl.members[m];
                if (!inner || (!is_type_decl(inner) && inner->kind != DECL_TYPEALIAS)) continue;
                left[pending].decl = d;
                left[pending++].file = first_file + (uint32_t)f;
                break;
            }
        }
    for (bool progress = true; progress && pending;) {
        progress = false;
        for (uint32_t i = 0; i < pending;) {
            ctx->cur_file = left[i].file;
            uint32_t tid = extended_type(ctx, left[i].decl);
            if (tid == TC_NO_INDEX) {
                ++i;
                continue;
            }
            ctx->reading_access = left[i].decl->mods;
            declare_nested(ctx, tid, left[i].decl->as.type_decl.members, left[i].decl->as.type_decl.member_count,
                           &left[i].decl->as.type_decl.where_clause);
            memmove(&left[i], &left[i + 1u], sizeof(*left) * (pending - i - 1u));
            --pending;
            progress = true;
        }
    }
}

/* The signature of a function that is no member, added to `scope`. */
TcSymbol *tc_hoist_function(TcContext *ctx, TcScope *scope, const AstDecl *d) {
    const AstDecl *around = ctx->typed_decl;
    ctx->typed_decl = d;
    uint32_t ng = 0;
    TcGenParamInfo *gps = tc_collect_gen_params(ctx, &d->as.func_decl.generics, &ng);
    tc_open_opaque_params(ctx, d, &gps, &ng);
    uint32_t sg = tc_push_gen_params(ctx, gps, ng);
    tc_note_bounds(ctx, &d->as.func_decl.where_clause);
    uint32_t np = d->as.func_decl.param_count;
    TcFuncParamInfo *ps = tc_alloc_params(ctx, np);
    for (uint32_t p = 0; p < np; p++) {
        const AstParam *ap = &d->as.func_decl.params[p];
        StrView lbl = ap->label.len > 0 ? ap->label : ap->name.name;
        ps[p].label = arena_copy_sv(&ctx->arena, lbl.len > 0 ? lbl : sv_from_cstr("_"));
        ps[p].internal_name = arena_copy_sv(&ctx->arena, ap->name.name);
        ps[p].is_inout = tc_written_inout(ap->type);
        ps[p].is_variadic = ap->is_variadic;
        ps[p].has_default = (ap->default_val != NULL);
        ps[p].type = tc_signature_type(ctx, ap->type, gps, ng);
        tc_note_param(ctx, &ps[p], ap);
    }
    TcType *rt = d->as.func_decl.ret_type ? tc_signature_type(ctx, d->as.func_decl.ret_type, gps, ng) : tc_mk_void(ctx);
    for (uint32_t p = 0; p < np; ++p) tc_imply_bounds(ctx, gps, ng, ps[p].type, 0);
    tc_imply_bounds(ctx, gps, ng, rt, 0);
    tc_imply_class_bounds(ctx, gps, ng, &d->as.func_decl.where_clause);
    TcSymbol *sym = tc_scope_add_func(ctx, scope, d->as.func_decl.name.name, ps, np, rt,
                                      gps, ng, (d->mods & MOD_THROWS) != 0, (d->mods & MOD_ASYNC) != 0,
                                      false, false, false);
    sym->ast_decl = d;
    tc_describe_function(ctx, sym->type, d);
    tc_pop_gen_params(ctx, sg);
    ctx->typed_decl = around;
    return sym;
}

/* Nothing here may decide what a declaration of another module is. */
static void close_open_types(TcContext *ctx) {
    for (uint32_t i = 0; i < ctx->typedef_count; ++i) {
        if (!ctx->typedefs[i].has_source_members && tc_module_of_file(ctx, ctx->typedefs[i].file) != ctx->reading) continue;
        for (uint32_t m = 0; m < ctx->typedefs[i].member_count; ++m) {
            TcMemberDef *md = &ctx->typedefs[i].members[m];
            if (!md->ast_decl || !md->type || tc_module_of_file(ctx, md->file) != ctx->reading ||
                !tc_type_has_variable(ctx, md->type, 0)) continue;
            TcType *unknown = tc_mk_unknown(ctx);
            md = &ctx->typedefs[i].members[m];
            md->type = md->ret_type = unknown;
        }
    }
}

/* The type of a global given by its value alone. A speculative check must not
 * commit a type that depends on an unresolved property or a missing name. */
static TcType *inferred_global(TcContext *ctx, const AstPatternBinding *pb) {
    uint32_t mark = tc_trail_mark(ctx);
    uint32_t reads = ctx->undecided_reads;
    int32_t cost = ctx->spec_cost;
    bool silent = ctx->silent, failed = ctx->spec_had_error;
    ctx->silent = true;
    ctx->spec_had_error = false;
    TcType *type = tc_check_binding_value(ctx, pb, NULL);
    bool ok = !ctx->spec_had_error && reads == ctx->undecided_reads;
    ctx->spec_cost = cost;
    ctx->silent = silent;
    ctx->spec_had_error = failed;
    if (ok) tc_default_type_literals(ctx, type, pb->init->loc, 0);
    if (ok && !tc_type_has_variable(ctx, type, 0) && !tc_type_has_unknown(ctx, type, 0)) return tc_resolve(ctx, type);
    tc_trail_rollback(ctx, mark);
    return NULL;
}

/* Find the types of stored properties until no round finds another. Returns how many are open. */
uint32_t tc_infer_properties(TcContext *ctx) {
    uint32_t before = UINT32_MAX;
    for (;;) {
        uint32_t left = 0;
        for (uint32_t i = 0; i < ctx->typedef_count; i++) left += tc_infer_stored_types(ctx, i);
        if (!left || left >= before) return left;
        before = left;
    }
}

/* Enter the declarations of the files of one module, which are numbered from `first_file` on.
 * Returns how many stored properties still have no type. */
uint32_t tc_hoist_files(TcContext *ctx, const SourceFile *const *files, size_t count, uint32_t first_file) {
    uint32_t first_type = ctx->reading ? ctx->typedef_count : 0;
    ctx->members_entered = false;
    /* Pass 1a: imports across all files */
    for (size_t fi = 0; fi < count; fi++) {
        const SourceFile *sf = files[fi];
        if (!sf) continue;
        ctx->cur_file = first_file + (uint32_t)fi;
        for (uint32_t i = 0; i < sf->decl_count; i++) {
            const AstDecl *d = sf->decls[i];
            if (d && d->kind == DECL_IMPORT) {
                tc_add_import(ctx, d->as.import_decl.path);
            }
        }
    }

    /* Pass 1b: nominal type shells across all files */
    for (size_t fi = 0; fi < count; fi++) {
        const SourceFile *sf = files[fi];
        if (!sf) continue;
        ctx->cur_file = first_file + (uint32_t)fi;
        for (uint32_t i = 0; i < sf->decl_count; i++) {
            const AstDecl *d = sf->decls[i];
            if (!d) continue;
            if (is_type_decl(d) || d->kind == DECL_TYPEALIAS) (void)tc_hoist_type_header(ctx, d, TC_NO_INDEX);
        }
    }

    tc_init_task_priority(ctx);

    /* Pass 1c: typealiases, inheritances, members (realloc-safe via index) */
    declare_extension_types(ctx, files, count, first_file);
    hoist_type_facts(ctx, first_type, files, count, first_file);
    uint32_t base_td_count = ctx->typedef_count;
    for (uint32_t i = first_type; i < base_td_count; i++) {
        const AstDecl *d = ctx->typedefs[i].ast_decl;
        /* Nested types are hoisted together with the members around them. */
        if (!d || ctx->typedefs[i].parent || d->kind == DECL_TYPEALIAS) continue;
        if (ctx->reading ? tc_hidden_decl(ctx, d, 0) : tc_is_imported(ctx->typedefs[i].file)) continue;
        ctx->cur_file = ctx->typedefs[i].file;
        tc_hoist_type_members(ctx, i, d->as.type_decl.members, d->as.type_decl.member_count, false);
    }

    /* Imported extensions can target source declarations in a sibling file. */
    if (ctx->pending_extensions || ctx->pending_rmod_func_count || ctx->pending_rmod_const_count)
        tc_sync_rmods_into_ctx(ctx);

    /* Pass 1d: extensions across all files */
    for (size_t fi = 0; fi < count; fi++) {
        const SourceFile *sf = files[fi];
        if (!sf) continue;
        ctx->cur_file = first_file + (uint32_t)fi;
        for (uint32_t i = 0; i < sf->decl_count; i++) {
            const AstDecl *d = sf->decls[i];
            if (!d || d->kind != DECL_EXTENSION || !d->as.type_decl.ext_type) continue;
            uint32_t tid = extended_type(ctx, d);
            if (tid == TC_NO_INDEX) continue;
            if (!ctx->typedefs[tid].is_extended) {
                ctx->typedefs[tid].is_extended = true;
                ctx->typedefs[tid].library_inherits = ctx->typedefs[tid].inherit_count;
            }
            const AstWhereClause *where = extension_where(ctx, d, tid);
            note_extended(ctx, tid);
            /* Record protocol conformances declared on extension `extension Foo: Equatable {}` */
            if (d->as.type_decl.inherit_count > 0) {
                /* The list of the type is shared, so that it grows as a new one. */
                const uint32_t before = ctx->typedefs[tid].inherit_count;
                TcNameList all = {.items = ctx->typedefs[tid].inherits, .tids = ctx->typedefs[tid].inherit_tids,
                                  .count = before, .capacity = before}, added = {0};
                for (uint32_t h = 0; h < d->as.type_decl.inherit_count; h++)
                    tc_collect_inherits(ctx, d->as.type_decl.inherits[h], where->req_count ? &added : &all);
                for (uint32_t k = 0; k < added.count; ++k)
                    tc_add_conditional_conformance(ctx, &ctx->typedefs[tid], added.items[k], where);
                if (all.count > before) {
                    ctx->typedefs[tid].inherits = all.items;
                    ctx->typedefs[tid].inherit_tids = all.tids;
                    ctx->typedefs[tid].inherit_count = all.count;
                    ctx->type_epoch++;
                }
            }
            uint32_t start = ctx->typedefs[tid].member_count;
            ctx->reading_access = d->mods;
            ctx->typedefs[tid].has_source_members = true;
            ctx->self_where = where;
            tc_hoist_type_members(ctx, tid, d->as.type_decl.members, d->as.type_decl.member_count, true);
            ctx->self_where = NULL;
            const uint64_t levels = MOD_PUBLIC | MOD_OPEN | MOD_PACKAGE | MOD_INTERNAL | MOD_FILEPRIVATE | MOD_PRIVATE;
            const bool file_only = (d->mods & (MOD_PRIVATE | MOD_FILEPRIVATE)) != 0;
            for (uint32_t j = start; j < ctx->typedefs[tid].member_count; ++j) {
                const AstDecl *written = ctx->typedefs[tid].members[j].ast_decl;
                /* A member without a level of its own has that of the extension. */
                if (file_only && written && !(written->mods & levels)) ctx->typedefs[tid].members[j].is_file_only = true;
                ctx->typedefs[tid].members[j].extension_where = where;
                ctx->typedefs[tid].members[j].is_protocol_default = ctx->typedefs[tid].kind == TC_NOM_PROTOCOL;
            }
        }
    }

    ctx->members_entered = true;

    /* Synthesize CaseIterable.allCases for enums declaring CaseIterable (directly or via extension) */
    for (uint32_t i = first_type; i < ctx->typedef_count; i++) {
        if (!ctx->typedefs[i].is_builtin && !ctx->typedefs[i].is_from_sdk && !ctx->typedefs[i].is_from_rmod) {
            tc_rmod_synthesize_case_iterable(ctx, i);
        }
    }

    /* Pass 1e: top-level functions across all files (supports cross-file calls & mutual recursion) */
    for (size_t fi = 0; fi < count; fi++) {
        const SourceFile *sf = files[fi];
        if (!sf) continue;
        ctx->cur_file = first_file + (uint32_t)fi;
        for (uint32_t i = 0; i < sf->decl_count; i++) {
            const AstDecl *d = sf->decls[i];
            if (!d || (d->kind != DECL_FUNC && d->kind != DECL_MACRO) || tc_hidden_decl(ctx, d, 0)) continue;
            if (d->kind == DECL_MACRO) tc_hoist_macro(ctx, d);
            else tc_hoist_function(ctx, &ctx->global_scope, d)->needs_testable = tc_needs_testable(ctx, d, 0);
        }
    }

    typedef struct PendingGlobal {
        const AstDecl *decl;
        uint32_t file;
        struct PendingGlobal *next;
    } PendingGlobal;
    PendingGlobal *pending = NULL, **tail = &pending;
    /* Pass 1f: hoist explicitly-typed and literal-initialized global vars/lets
       and infer untyped globals in dependency order so forward and cross-file
       references resolve regardless of declaration or file order. */
    for (size_t fi = 0; fi < count; fi++) {
        const SourceFile *sf = files[fi];
        if (!sf) continue;
        ctx->cur_file = first_file + (uint32_t)fi;
        for (uint32_t i = 0; i < sf->decl_count; i++) {
            const AstDecl *d = sf->decls[i];
            if (!d || (d->kind != DECL_LET && d->kind != DECL_VAR) || tc_hidden_decl(ctx, d, 0)) continue;
            bool is_mut = (d->kind == DECL_VAR);
            for (uint32_t b = 0; b < d->as.var_decl.binding_count; b++) {
                const AstPatternBinding *pb = &d->as.var_decl.bindings[b];
                if (!pb->pattern || pb->pattern->kind != PAT_IDENT) continue;
                StrView vname = pb->pattern->as.ident.name;
                if (sv_eq_cstr(vname, "_")) continue;
                /* An implicit nil initializer makes the global available to earlier closures.
                 * Leave other uninitialized script bindings to definite initialization in Pass 2a. */
                if (count == 1 && !ctx->reading && !pb->init && !pb->has_accessor_block &&
                    !(is_mut && type_starts_as_nil(pb->type))) continue;
                TcType *gty = NULL;
                if (pb->type) {
                    ctx->typed_decl = d;
                    gty = pb->init && !is_bare_placeholder(pb->type) ? tc_resolve_open_type(ctx, pb->type)
                        : tc_resolve_ast_type(ctx, pb->type);
                    ctx->typed_decl = NULL;
                } else if (pb->init) {
                    switch (pb->init->kind) {
                        case EXPR_INT:    gty = tc_mk_int(ctx); break;
                        case EXPR_FLOAT:  gty = tc_mk_double(ctx); break;
                        case EXPR_STRING: gty = tc_mk_string(ctx); break;
                        case EXPR_BOOL:   gty = tc_mk_bool(ctx); break;
                        default: break;
                    }
                }
                if (!gty && ctx->reading) {
                    if (pb->init) gty = inferred_global(ctx, pb);
                    if (!gty) gty = tc_mk_unknown(ctx);
                }
                if (gty) {
                    TcSymbol *sym = tc_scope_add_var(ctx, vname, gty, is_mut && tc_binding_writable(pb));
                    sym->ast_decl = d;
                    if (is_mut) sym->fixed = TC_FIXED_GET_ONLY;
                    sym->needs_testable = tc_needs_testable(ctx, d, 0);
                } else if (pb->init && !pb->type && !pb->has_accessor_block && !d->attrs.count &&
                           d->as.var_decl.binding_count == 1 && !(d->mods & MOD_ASYNC)) {
                    *tail = ARENA_ALLOC(&ctx->arena, PendingGlobal);
                    **tail = (PendingGlobal){d, ctx->cur_file, NULL};
                    tail = &(*tail)->next;
                }
            }
        }
    }

    /* Open property wrappers and infer the types of stored properties, so that top-level code
       and chains such as `.base.muted()` can use them */
    for (uint32_t i = 0; i < ctx->typedef_count; i++) tc_open_type_wrappers(ctx, i);
    uint32_t open_properties = tc_infer_properties(ctx);
    /* Initializers in earlier declarations or files can use inferred globals from later ones.
     * Publish resolved types in dependency order. Leave cycles and errors to
     * the regular binding check, which also checks every initializer again. */
    bool progress = true;
    while (pending && progress) {
        progress = false;
        for (PendingGlobal **link = &pending; *link;) {
            PendingGlobal *p = *link;
            ctx->cur_file = p->file;
            const AstPatternBinding *b = p->decl->as.var_decl.bindings;
            TcType *type = inferred_global(ctx, b);
            if (!type) {
                link = &p->next;
                continue;
            }
            bool is_mut = (p->decl->kind == DECL_VAR);
            if (p->decl->mods & MOD_WEAK) type = tc_flatten_opt(ctx, type);
            TcSymbol *sym = tc_scope_add_var(ctx, b->pattern->as.ident.name, type, is_mut && tc_binding_writable(b));
            sym->ast_decl = p->decl;
            if (is_mut) sym->fixed = TC_FIXED_GET_ONLY;
            sym->needs_testable = tc_needs_testable(ctx, p->decl, 0);
            *link = p->next;
            progress = true;
        }
    }
    if (ctx->reading) close_open_types(ctx);
    return open_properties;
}

/* A macro turns `var x = f()` into a computed x over a stored _x = f(). It
 * repeats the type only where it can tell it from the same file. */
static bool take_backing_type(TcContext *ctx, uint32_t tid, const TcMemberDef *m, StrView from) {
    const TcTypeDef *td = &ctx->typedefs[tid];
    for (uint32_t i = 0; i < td->member_count; ++i) {
        const TcMemberDef *b = &td->members[i];
        if (b->is_computed || b->is_static != m->is_static || !sv_eq(b->name, from)) continue;
        if (!b->type || tc_resolve(ctx, b->type)->kind == TC_TY_VAR) return false;
        return tc_unify(ctx, m->type, b->type, NULL);
    }
    return false;
}

const AstExpr *tc_getter_value(const AstPatternBinding *b) {
    for (uint32_t i = 0; i < b->accessor_count; ++i) {
        const AstAccessor *a = &b->accessors[i];
        if (!sv_eq_cstr(a->kind, "get")) continue;
        const AstStmt *last = a->body_count ? a->body[a->body_count - 1u] : NULL;
        const bool value = last && (last->kind == STMT_RETURN || (last->kind == STMT_EXPR && a->body_count == 1u));
        return value ? last->as.expr : NULL;
    }
    return NULL;
}

/* A property made by expansion has the type of what its getter returns: its storage, or a part of that. */
static bool infer_from_getter(TcContext *ctx, uint32_t tid, const TcMemberDef *m) {
    const AstDecl *d = m->ast_decl;
    const AstExpr *value = NULL;
    for (uint32_t b = 0; b < d->as.var_decl.binding_count && !value; b++) {
        const AstPattern *name = d->as.var_decl.bindings[b].pattern;
        if (name && name->kind == PAT_IDENT && sv_eq(name->as.ident.name, m->name))
            value = tc_getter_value(&d->as.var_decl.bindings[b]);
    }
    if (!value) return false;
    if (value->kind == EXPR_IDENT) return take_backing_type(ctx, tid, m, value->as.ident.name);
    const AstPatternBinding made = {.init = (AstExpr *)value};
    TcType *type = tc_check_binding_value(ctx, &made, NULL);
    return !ctx->spec_had_error && tc_unify(ctx, m->type, type, NULL) && !tc_type_has_unknown(ctx, m->type, 0);
}

/* A stored value sees static members, but the metatype used to find them is not a variable named self.
 * A lazy value runs inside its getter and has an instance. */
TcType *tc_check_property_value(TcContext *ctx, const TcMemberDef *m, const AstPatternBinding *b, TcType *hint) {
    const TcInitialValue saved = ctx->initial;
    TcType *self = ctx->cur_self_type;
    if (!(m->ast_decl->mods & MOD_LAZY) && !b->is_lazy && !b->typed_by_getter) {
        ctx->initial = (TcInitialValue){.kind = TC_INITIAL_PROPERTY, .owner = ctx->cur_owner_idx};
        if (self && tc_resolve(ctx, self)->kind != TC_TY_METATYPE) ctx->cur_self_type = tc_mk_meta(ctx, self);
    }
    TcType *type = m->type;
    if (m->wrapping) tc_check_wrapped_value(ctx, m->wrapping, b);
    else type = tc_check_binding_value(ctx, b, hint);
    ctx->cur_self_type = self;
    ctx->initial = saved;
    return type;
}

/* Find the types of stored properties without annotation before any code uses
 * them. The committed check of the initial values comes later. Returns how many
 * are still open, since one may depend on another that has not been reached. */
uint32_t tc_infer_stored_types(TcContext *ctx, uint32_t tid) {
    const TcTypeDef *td = &ctx->typedefs[tid];
    if (!td->has_source_members && (td->is_builtin || td->is_from_sdk || td->is_from_rmod ||
                                    tc_module_of_file(ctx, td->file) != ctx->reading)) return 0;
    TcType *self_ty = tc_build_owner_self_type(ctx, &ctx->typedefs[tid], tid);
    uint32_t sg = tc_push_gen_params(ctx, ctx->typedefs[tid].gen_params, ctx->typedefs[tid].gen_param_count);
    uint32_t left = 0;
    for (uint32_t m = 0; m < ctx->typedefs[tid].member_count; m++) {
        TcMemberDef md = ctx->typedefs[tid].members[m];
        const bool lazy = md.kind == TC_MEM_VAR && md.is_computed && md.ast_decl && md.ast_decl->kind == DECL_VAR &&
                          md.ast_decl->as.var_decl.bindings[0].typed_by_getter;
        const bool made = md.kind == TC_MEM_VAR && md.is_computed && !lazy;     /* without a type only if expansion made it */
        if ((md.kind != TC_MEM_VAR && md.kind != TC_MEM_LET) || !md.ast_decl ||
            (!lazy && !md.has_init_expr && !md.wrapping && !made)) continue;
        if (md.type && !tc_type_has_variable(ctx, md.type, 0)) continue;
        if (tc_module_of_file(ctx, md.file) != ctx->reading) continue;
        const AstDecl *ad = md.ast_decl;
        ctx->cur_file = md.file;
        for (uint32_t b = 0; b < ad->as.var_decl.binding_count; b++) {
            const AstPatternBinding *pb = &ad->as.var_decl.bindings[b];
            const AstPatternBinding value = {.pattern = pb->pattern, .init = ast_lazy_value(pb), .is_lazy = lazy};
            if (lazy) pb = &value;
            const bool is_pat = pb->pattern && pb->pattern->kind != PAT_IDENT;
            if (is_pat) {
                const AstPattern *first = first_pattern_ident(pb->pattern);
                if (!first || !sv_eq(first->as.ident.name, md.name) || !pb->init) continue;
            } else if (!pb->pattern || !sv_eq(pb->pattern->as.ident.name, md.name) ||
                       (!pb->init && !md.wrapping && !made)) {
                continue;
            }
            uint32_t mark = tc_trail_mark(ctx);
            uint32_t undecided_reads_before = ctx->undecided_reads;
            bool silent = ctx->silent, failed = ctx->spec_had_error;
            TcType *saved_self = ctx->cur_self_type;
            uint32_t saved_owner = ctx->cur_owner_idx;
            ctx->silent = true;
            ctx->spec_had_error = false;
            bool saved_extension = ctx->in_extension;
            TcBodyScope bounds;
            uint32_t owner = tid;
            TcType *self = md.is_static ? tc_mk_meta(ctx, self_ty) : self_ty;
            self = tc_enter_bounds(ctx, &bounds, self, &owner, md.extension_where, NULL, 0, NULL);
            ctx->cur_self_type = self;
            ctx->cur_owner_idx = owner;
            ctx->in_extension = md.extension_where != NULL;
            TcType *target = is_pat ? tc_pattern_type(ctx, pb->pattern) : md.type;
            if (md.wrapping) {
                (void)tc_check_property_value(ctx, &md, pb, NULL);
            } else if (made) {
                if (!infer_from_getter(ctx, tid, &md)) ctx->spec_had_error = true;
            } else {
                const bool mutating = ctx->in_mutating;
                ctx->in_mutating = mutating || lazy;
                TcType *type = tc_check_property_value(ctx, &md, pb, pb->type ? target : NULL);
                ctx->in_mutating = mutating;
                tc_default_type_literals(ctx, type, pb->init->loc, 0);
                int32_t c = 0;
                if (!ctx->spec_had_error && pb->type) (void)tc_assignable(ctx, type, target, &c);
                else if (!ctx->spec_had_error && target) (void)tc_unify(ctx, target, type, &c);
                if (!ctx->spec_had_error && ctx->undecided_reads == undecided_reads_before && is_pat &&
                    !unify_pattern_members(ctx, tid, md.is_static, ad, pb->pattern, type))
                    ctx->spec_had_error = true;
            }
            /* What follows from the open type of another property is no answer yet. */
            if (ctx->undecided_reads != undecided_reads_before || ctx->spec_had_error ||
                tc_type_has_unknown(ctx, md.type, 0) ||
                (!md.wrapping && tc_type_has_variable(ctx, md.type, 0)) ||
                (is_pat && target && (tc_type_has_unknown(ctx, target, 0) || tc_type_has_variable(ctx, target, 0))))
                tc_trail_rollback(ctx, mark);
            tc_leave_bounds(ctx, &bounds);
            ctx->cur_self_type = saved_self;
            ctx->cur_owner_idx = saved_owner;
            ctx->in_extension = saved_extension;
            ctx->silent = silent;
            ctx->spec_had_error = failed;
            const bool open = tc_type_has_variable(ctx, md.type, 0);
            left += open;
            ctx->known_property_types += !open;
        }
    }
    tc_pop_gen_params(ctx, sg);
    return left;
}

static void check_initial_value(TcContext *ctx, const TcMemberDef *md) {
    const AstDecl *d = md->ast_decl;
    for (uint32_t b = 0; b < d->as.var_decl.binding_count; b++) {
        const AstPatternBinding *pb = &d->as.var_decl.bindings[b];
        if (!pb->init || !pb->pattern) continue;
        if (pb->pattern->kind != PAT_IDENT) {
            const AstPattern *first = first_pattern_ident(pb->pattern);
            if (!first || !sv_eq(first->as.ident.name, md->name)) continue;
            TcType *whole = tc_pattern_type(ctx, pb->pattern);
            if (whole) whole = tc_body_type(ctx, whole);
            TcType *expected_mt = pb->type ? whole : NULL;
            bool saved_mut = ctx->in_mutating;
            ctx->in_mutating = (d->mods & MOD_LAZY) != 0;
            TcType *it = tc_check_property_value(ctx, md, pb, expected_mt);
            ctx->in_mutating = saved_mut;
            int32_t c = 0;
            if (whole && !tc_assignable(ctx, it, whole, &c)) {
                tc_diag_emit(ctx, TC_DIAG_ERROR, pb->init->loc,
                             "cannot convert value of type '%s' to specified type '%s'",
                             tc_ty_str(ctx, it), tc_ty_str(ctx, whole));
            }
            continue;
        }
        if (!sv_eq(pb->pattern->as.ident.name, md->name)) continue;
        TcType *expected_mt = pb->type || pb->storage_of ? md->type : NULL;
        /* A lazy initial value runs inside a mutating getter. */
        bool saved_mut = ctx->in_mutating;
        ctx->in_mutating = (d->mods & MOD_LAZY) != 0;
        TcType *it = tc_check_property_value(ctx, md, pb, expected_mt);
        ctx->in_mutating = saved_mut;
        int32_t c = 0;
        if (!tc_assignable(ctx, it, md->type, &c)) {
            tc_diag_emit(ctx, TC_DIAG_ERROR, pb->init->loc,
                         "cannot convert value of type '%s' to specified type '%s'",
                         tc_ty_str(ctx, it), tc_ty_str(ctx, md->type));
        }
    }
}

void tc_check_member_init(TcContext *ctx, uint32_t td_idx, uint32_t mem_idx, TcType *self_ty, bool lazy_prop) {
    TcMemberDef md = ctx->typedefs[td_idx].members[mem_idx];
    const AstDecl *ad = md.ast_decl;
    TcType *saved_self = ctx->cur_self_type;
    uint32_t saved_owner = ctx->cur_owner_idx, saved_file = ctx->cur_file;
    bool saved_ext = ctx->in_extension, saved_mut = ctx->in_mutating;
    TcBodyScope bounds;
    uint32_t owner = td_idx;
    TcType *self = md.is_static ? tc_mk_meta(ctx, self_ty) : self_ty;
    self = tc_enter_bounds(ctx, &bounds, self, &owner, md.extension_where, NULL, 0, NULL);
    ctx->cur_self_type = self;
    ctx->cur_owner_idx = owner;
    ctx->cur_file = md.file;
    ctx->in_extension = md.extension_where != NULL;
    if (md.type) md.type = tc_body_type(ctx, md.type);
    if (lazy_prop) {
        for (uint32_t b = 0; b < ad->as.var_decl.binding_count; b++) {
            const AstPatternBinding *pb = &ad->as.var_decl.bindings[b];
            const AstExpr *val = pb->init ? pb->init : ast_lazy_value(pb);
            if (!val || !pb->pattern || pb->pattern->kind != PAT_IDENT || !sv_eq(pb->pattern->as.ident.name, md.name))
                continue;
            const AstPatternBinding lazy_pb = {.pattern = pb->pattern, .init = (AstExpr *)(uintptr_t)val, .is_lazy = true};
            ctx->in_mutating = true;
            TcType *it = tc_check_property_value(ctx, &md, &lazy_pb, NULL);
            ctx->in_mutating = saved_mut;
            if (md.type) (void)tc_unify(ctx, md.type, it, NULL);
        }
    } else {
        check_initial_value(ctx, &md);
        ctx->typedefs[td_idx].members[mem_idx].init_checked = true;
    }
    tc_leave_bounds(ctx, &bounds);
    ctx->in_mutating = saved_mut;
    ctx->in_extension = saved_ext;
    ctx->cur_file = saved_file;
    ctx->cur_owner_idx = saved_owner;
    ctx->cur_self_type = saved_self;
}

/* The initial value, observers and accessors of a property. */
static void check_property_bodies(TcContext *ctx, TcMemberDef md, TcType *self, uint32_t owner) {
    const AstDecl *d = md.ast_decl;
    TcBodyScope bounds;
    self = tc_enter_bounds(ctx, &bounds, self, &owner, md.extension_where, NULL, 0, NULL);
    md.type = tc_body_type(ctx, md.type);
    uint32_t saved_owner = ctx->cur_owner_idx;
    ctx->cur_self_type = self;
    ctx->cur_owner_idx = owner;
    if (!md.is_computed) {
        if (md.wrapping) {
            for (uint32_t b = 0; b < d->as.var_decl.binding_count; b++) {
                const AstPatternBinding *pb = &d->as.var_decl.bindings[b];
                if (pb->pattern && pb->pattern->kind == PAT_IDENT && sv_eq(pb->pattern->as.ident.name, md.name))
                    (void)tc_check_property_value(ctx, &md, pb, NULL);
            }
        } else if (md.has_init_expr && !md.init_checked) {
            check_initial_value(ctx, &md);
        }
        for (uint32_t b = 0; b < d->as.var_decl.binding_count; b++) {
            const AstPatternBinding *pb = &d->as.var_decl.bindings[b];
            if (!pb->has_accessor_block || !pb->pattern || pb->pattern->kind != PAT_IDENT) continue;
            if (!sv_eq(pb->pattern->as.ident.name, md.name)) continue;
            for (uint32_t a = 0; a < pb->accessor_count; a++) {
                const AstAccessor *acc = &pb->accessors[a];
                if (!acc->has_body) continue;
                if (!sv_eq_cstr(acc->kind, "willSet") && !sv_eq_cstr(acc->kind, "didSet")) continue;
                tc_push_scope(ctx);
                TcType *saved_ret = ctx->cur_ret_type;
                bool saved_mut = ctx->in_mutating;
                ctx->in_mutating = true;
                ctx->cur_ret_type = tc_mk_void(ctx);
                StrView def_name = sv_eq_cstr(acc->kind, "willSet")
                    ? sv_from_cstr("newValue") : sv_from_cstr("oldValue");
                StrView pn = acc->param_name.name.len > 0 ? acc->param_name.name : def_name;
                tc_scope_add_var(ctx, pn, md.type, false);
                tc_check_stmts(ctx, acc->body, acc->body_count);
                ctx->in_mutating = saved_mut;
                ctx->cur_ret_type = saved_ret;
                tc_pop_scope(ctx);
            }
        }
    } else {
        if (md.has_init_expr && !md.init_checked && init_accessor(&md)) check_initial_value(ctx, &md);     /* inits use it */
        for (uint32_t b = 0; b < d->as.var_decl.binding_count; b++) {
            const AstPatternBinding *pb = &d->as.var_decl.bindings[b];
            if (!pb->has_accessor_block || !pb->pattern || pb->pattern->kind != PAT_IDENT) continue;
            if (!sv_eq(pb->pattern->as.ident.name, md.name)) continue;
            if (pb->accessor_count == 0 && !pb->init) {
                TcType *rty = tc_resolve(ctx, md.type);
                bool is_void_or_never = (rty->kind == TC_TY_PRIM &&
                                         (rty->as.prim == TC_PRIM_VOID || rty->as.prim == TC_PRIM_NEVER));
                if (!is_void_or_never && rty->kind != TC_TY_ERROR &&
                    !tc_builder_from_attrs(ctx, &d->attrs)) {
                    tc_diag_emit(ctx, TC_DIAG_ERROR, d->loc,
                                 "missing return in computed property expected to return '%s'",
                                 tc_ty_str(ctx, md.type));
                }
            }
            for (uint32_t a = 0; a < pb->accessor_count; a++) {
                bool saved_mut = ctx->in_mutating;
                ctx->in_mutating = tc_accessor_mutates(&pb->accessors[a]);
                tc_check_accessor_body(ctx, d, &pb->accessors[a], md.name, md.type);
                ctx->in_mutating = saved_mut;
            }
        }
    }
    ctx->cur_owner_idx = saved_owner;
    tc_leave_bounds(ctx, &bounds);
}

/* The accessors of a subscript, each checked as a function. */
static void check_subscript_bodies(TcContext *ctx, const TcMemberDef *m, TcType *self, uint32_t owner) {
    const AstWhereClause *saved = ctx->cur_ext_where;
    TcBodyWords saved_words = ctx->words;
    ctx->words = (TcBodyWords){0};
    ctx->cur_ext_where = m->extension_where;
    uint32_t saved_owner = ctx->cur_owner_idx;
    ctx->cur_owner_idx = owner;
    if (m->ast_decl->as.func_decl.has_body && !m->ast_decl->as.func_decl.accessor_count) {
        ctx->words.builder = tc_member_builder(ctx, m->ast_decl, NULL, m->name);
        tc_check_func_body(ctx, m->ast_decl, m->ret_type, m->params, m->param_count, m->gen_params,
                           m->gen_param_count, self, owner, false, false);
    }
    for (uint32_t i = 0; i < m->ast_decl->as.func_decl.accessor_count; ++i) {
        const AstAccessor *a = &m->ast_decl->as.func_decl.accessors[i];
        if (!a->has_body) continue;
        AstDecl *body = ARENA_ALLOC(&ctx->arena, AstDecl);
        *body = *m->ast_decl;
        body->as.func_decl.body = a->body;
        body->as.func_decl.body_count = a->body_count;
        body->as.func_decl.has_body = true;
        if (a->is_throws) body->mods |= MOD_THROWS;
        /* Default values belong to the declaration, not to each accessor. */
        if (i) body->as.func_decl.param_count = 0;
        TcFuncParamInfo *params = tc_alloc_params(ctx, m->param_count + 1u);
        if (m->param_count) memcpy(params, m->params, sizeof(*params) * m->param_count);
        TcFuncParamInfo *value = &params[m->param_count];
        value->internal_name = tc_accessor_parameter(a);
        value->type = m->ret_type;
        TcType *result = tc_accessor_result(ctx, a, m->ret_type, &ctx->words);
        if (sv_eq_cstr(a->kind, "get")) ctx->words.builder = tc_member_builder(ctx, m->ast_decl, a, m->name);
        tc_check_func_body(ctx, body, result, params, m->param_count + (value->internal_name.len ? 1u : 0u),
                           m->gen_params, m->gen_param_count, self, owner, tc_accessor_mutates(a), false);
    }
    ctx->words = saved_words;
    ctx->cur_owner_idx = saved_owner;
    ctx->cur_ext_where = saved;
}

/* The bodies of one member. The generic parameters of its type are active. */
static void check_member_body(TcContext *ctx, TcMemberDef md, TcType *self_ty, uint32_t td_idx) {
    const AstDecl *d = md.ast_decl;
    TcType *self = md.is_static ? tc_mk_meta(ctx, self_ty) : self_ty;
    bool saved_extension = ctx->in_extension;
    ctx->in_extension = md.extension_where != NULL;
    if (md.kind == TC_MEM_FUNC || md.kind == TC_MEM_INIT) {
        const AstWhereClause *saved_ext_w = ctx->cur_ext_where;
        ctx->cur_ext_where = md.extension_where;
        tc_check_func_body(ctx, d, md.ret_type, md.params, md.param_count, md.gen_params, md.gen_param_count,
                           self, td_idx, md.is_mutating, md.kind == TC_MEM_INIT);
        ctx->cur_ext_where = saved_ext_w;
    } else if (md.kind == TC_MEM_VAR || md.kind == TC_MEM_LET) {
        check_property_bodies(ctx, md, self, td_idx);
    } else if (md.kind == TC_MEM_SUBSCRIPT && d->kind == DECL_SUBSCRIPT) {
        check_subscript_bodies(ctx, &md, self, td_idx);
    } else if (md.kind == TC_MEM_CASE && d->kind == DECL_ENUM_CASE) {
        tc_check_case_defaults(ctx, &md, td_idx);
    }
    ctx->in_extension = saved_extension;
}

static TcType *self_in_bodies(TcContext *ctx, uint32_t td_idx) {
    if (ctx->typedefs[td_idx].kind == TC_NOM_PROTOCOL)
        return tc_mk_nominal(ctx, sv_empty(), sv_from_cstr("Self"), NULL, 0, td_idx);
    return tc_build_owner_self_type(ctx, &ctx->typedefs[td_idx], td_idx);
}

void tc_check_member_body(TcContext *ctx, const TcMemberDef *member) {
    uint32_t tid = member->owner_type_idx;
    TcType *self = self_in_bodies(ctx, tid);
    uint32_t sg = tc_push_gen_params(ctx, ctx->typedefs[tid].gen_params, ctx->typedefs[tid].gen_param_count);
    check_member_body(ctx, *member, self, tid);
    tc_pop_gen_params(ctx, sg);
}

/* A deinit is not among the members, as nothing can name it. */
static void check_deinit(TcContext *ctx, uint32_t td_idx, TcType *self) {
    const AstDecl *type = ctx->typedefs[td_idx].ast_decl;
    if (!type || type->kind == DECL_TYPEALIAS || tc_is_imported(ctx->typedefs[td_idx].file)) return;
    for (uint32_t i = 0; i < type->as.type_decl.member_count; ++i) {
        const AstDecl *d = type->as.type_decl.members[i];
        if (!d || d->kind != DECL_DEINIT) continue;
        ctx->cur_file = ctx->typedefs[td_idx].file;
        tc_check_func_body(ctx, d, tc_mk_void(ctx), NULL, 0, NULL, 0, self, td_idx, false, false);
    }
}

void tc_check_member_bodies(TcContext *ctx, uint32_t td_idx) {
    if (td_idx >= ctx->typedef_count || ctx->typedefs[td_idx].bodies_checked) return;
    ctx->typedefs[td_idx].bodies_checked = true;
    TcType *self_ty = self_in_bodies(ctx, td_idx);
    uint32_t sg = tc_push_gen_params(ctx, ctx->typedefs[td_idx].gen_params, ctx->typedefs[td_idx].gen_param_count);
    uint32_t mcount = ctx->typedefs[td_idx].member_count;
    for (uint32_t i = 0; i < mcount; i++) {
        TcMemberDef md = ctx->typedefs[td_idx].members[i];
        if (!md.ast_decl || md.is_from_sdk || tc_is_imported(md.file)) continue;
        ctx->cur_file = md.file;
        check_member_body(ctx, md, self_ty, td_idx);
    }
    check_deinit(ctx, td_idx, self_ty);
    tc_pop_gen_params(ctx, sg);
}

void tc_check_member_bodies_for_file(TcContext *ctx, uint32_t td_idx, uint32_t file_idx) {
    if (td_idx >= ctx->typedef_count || ctx->typedefs[td_idx].bodies_checked) return;
    uint32_t mcount = ctx->typedefs[td_idx].member_count;
    bool any = ctx->typedefs[td_idx].file == file_idx && ctx->typedefs[td_idx].ast_decl != NULL;
    for (uint32_t i = 0; !any && i < mcount; i++) {
        const TcMemberDef *md = &ctx->typedefs[td_idx].members[i];
        if (md->file == file_idx && md->ast_decl && !md->is_from_sdk && !tc_is_imported(md->file)) any = true;
    }
    if (!any) return;
    TcType *self_ty = self_in_bodies(ctx, td_idx);
    uint32_t sg = tc_push_gen_params(ctx, ctx->typedefs[td_idx].gen_params, ctx->typedefs[td_idx].gen_param_count);
    for (uint32_t i = 0; i < mcount; i++) {
        TcMemberDef md = ctx->typedefs[td_idx].members[i];
        if (md.file != file_idx || !md.ast_decl || md.is_from_sdk || tc_is_imported(md.file)) continue;
        ctx->cur_file = md.file;
        check_member_body(ctx, md, self_ty, td_idx);
    }
    if (ctx->typedefs[td_idx].file == file_idx) check_deinit(ctx, td_idx, self_ty);
    tc_pop_gen_params(ctx, sg);
}

/* A wrapped property stores its wrapper. */
static TcType *stored_type(const TcMemberDef *m) {
    return m->wrapping ? m->wrapping->levels[0].type : m->type;
}

/* Members read from a library's tables are never storage of a type here. */
static bool is_stored_here(const TcMemberDef *m) {
    return (m->kind == TC_MEM_VAR || m->kind == TC_MEM_LET) && m->ast_decl && !m->is_static && !m->is_computed &&
           !m->is_from_sdk;
}

static bool written_as(const AstDecl *d, const char *attribute) {
    for (uint32_t i = 0; i < d->attrs.count; ++i) if (sv_eq_cstr(d->attrs.items[i].name, attribute)) return true;
    return false;
}

/* Whether another module can name the type, so that Sendable has to be written. */
static bool is_public_type(const TcContext *ctx, uint32_t tid) {
    for (unsigned guard = 0; tid < ctx->typedef_count && guard < 16u; ++guard) {
        const AstDecl *d = ctx->typedefs[tid].ast_decl;
        if (!d || d->kind == DECL_TYPEALIAS || ctx->typedefs[tid].is_local) return false;
        if (!(d->mods & (MOD_PUBLIC | MOD_OPEN)) && !written_as(d, "@usableFromInline")) return false;
        if (!ctx->typedefs[tid].parent) return true;
        tid = ctx->typedefs[tid].parent - 1u;
    }
    return false;
}

/* A type on a global actor, by its own attribute or by what its declaration names. */
static bool is_on_global_actor(TcContext *ctx, uint32_t tid, unsigned depth) {
    if (tid >= ctx->typedef_count || depth > 16u) return false;
    const AstDecl *d = ctx->typedefs[tid].ast_decl;
    if (!d || d->kind == DECL_TYPEALIAS) {
        uint32_t entry = ctx->opts.sdk_v2 ? ctx->typedefs[tid].sdk_v2_type_idx : TC_NO_INDEX;
        return entry != TC_NO_INDEX && (ctx->opts.sdk_v2->types[entry].flags & SDK_V2_TYPE_FLAG_MAIN_ACTOR);
    }
    TcIsolation written;
    if (tc_written_isolation(ctx, &d->attrs, d->mods, &written)) return written.kind == TC_ISOLATION_GLOBAL_ACTOR;
    if (d->kind == DECL_EXTENSION || d->kind == DECL_ACTOR) return false;
    for (uint32_t i = 0; i < d->as.type_decl.inherit_count; ++i) {
        const AstType *t = d->as.type_decl.inherits[i];
        while (t && t->kind == TYPE_ATTRIBUTED) t = t->as.attributed.inner;
        if (!t || t->kind != TYPE_NAMED) continue;
        uint32_t above = tc_find_typedef_idx(ctx, t->as.named.name.name);
        if (above != tid && is_on_global_actor(ctx, above, depth + 1u)) return true;
    }
    return false;
}

/* Whether a stored value of this type can be shared, for any arguments of the
 * type `owner` that stores it. */
static bool part_is_sendable(TcContext *ctx, uint32_t owner, TcType *ty, uint32_t depth) {
    if (!ty || depth > 16u || (ty->exist & TC_EXIST_SENDABLE)) return true;
    ty = tc_unwrap_alias(ctx, tc_resolve(ctx, ty));
    if (ty->exist & TC_EXIST_SENDABLE) return true;
    switch (ty->kind) {
        case TC_TY_OPTIONAL: case TC_TY_ARRAY: case TC_TY_SET:
            return part_is_sendable(ctx, owner, ty->as.inner, depth + 1u);
        case TC_TY_DICT:
            return part_is_sendable(ctx, owner, ty->as.dict.key, depth + 1u) &&
                   part_is_sendable(ctx, owner, ty->as.dict.val, depth + 1u);
        case TC_TY_TUPLE:
            for (uint32_t i = 0; i < ty->as.tuple.count; ++i)
                if (!part_is_sendable(ctx, owner, ty->as.tuple.elems[i].type, depth + 1u)) return false;
            return true;
        case TC_TY_FUNC:
            return ty->as.func.is_sendable || ty->as.func.is_main_actor || ty->as.func.global_actor;
        case TC_TY_ANY:
            return false;
        case TC_TY_GEN_PARAM: {
            const TcTypeDef *td = &ctx->typedefs[owner];
            const AstDecl *d = td->ast_decl;
            for (uint32_t i = 0; i < td->gen_param_count; ++i) {
                if (td->gen_params[i].id != ty->as.gen_param.id) continue;
                StrView name = td->gen_params[i].name;
                if (tc_entails_bound(ctx, td->gen_params[i].constraint, sv_from_cstr("Sendable"))) return true;
                for (uint32_t r = 0; r < d->as.type_decl.where_clause.req_count; ++r) {
                    const AstGenericReq *req = &d->as.type_decl.where_clause.reqs[r];
                    if (req->kind == REQ_CONFORM && req->lhs && req->lhs->kind == TYPE_NAMED && !req->lhs->as.named.base &&
                        sv_eq(req->lhs->as.named.name.name, name) &&
                        tc_entails_bound(ctx, req->rhs, sv_from_cstr("Sendable"))) return true;
                }
                return false;
            }
            return true; /* a dependent member: not followed */
        }
        default:
            return tc_check_type_conforms(ctx, ty, sv_from_cstr("Sendable"), depth + 1u);
    }
}

/* A struct or enum that no other module can see is Sendable without saying so
 * when all it stores is, and so is every type on a global actor. */
bool tc_implicitly_sendable(TcContext *ctx, uint32_t tid, uint32_t depth) {
    if (tid >= ctx->typedef_count) return false;
    const AstDecl *d = ctx->typedefs[tid].ast_decl;
    TcNomKind kind = ctx->typedefs[tid].kind;
    if (!d || (kind != TC_NOM_STRUCT && kind != TC_NOM_ENUM && kind != TC_NOM_CLASS)) return false;
    if (is_on_global_actor(ctx, tid, 0)) return true;
    if (kind == TC_NOM_CLASS || (is_public_type(ctx, tid) && !written_as(d, "@frozen"))) return false;
    if (ctx->typedefs[tid].sendable_asked || depth > 16u) return true;
    ctx->typedefs[tid].sendable_asked = true;
    bool all = true;
    for (uint32_t m = 0; all && m < ctx->typedefs[tid].member_count; ++m) {
        TcMemberDef md = ctx->typedefs[tid].members[m];
        if (md.kind == TC_MEM_CASE)
            for (uint32_t p = 0; all && md.params && p < md.param_count; ++p)
                all = part_is_sendable(ctx, tid, md.params[p].type, depth + 1u);
        else if (is_stored_here(&md)) all = part_is_sendable(ctx, tid, stored_type(&md), depth + 1u);
    }
    ctx->typedefs[tid].sendable_asked = false;
    return all;
}

/* ---- Value types that hold themselves ---- */

typedef enum Holds { HOLDS_NOT, HOLDS_ITSELF, HOLDS_ANOTHER } Holds; /* ANOTHER: the same declaration with other arguments */

/* The types whose storage is being looked at, each held by the one before. */
typedef struct Held {
    uint32_t tid, size;
    const struct Held *outer;
} Held;

typedef struct HoldsSearch {
    TcContext *ctx;
    uint32_t root, *looked_at;      /* by type entry: the last root for which it was looked at, plus one */
    TcType *self, **seen;           /* the types with arguments that were looked at */
    uint32_t count, cap;
} HoldsSearch;

#define HELD_TOO_LARGE 4096u

/* How many types it is made of. The answer is never above HELD_TOO_LARGE, and takes no longer to find than that. */
static uint32_t parts_of_type(TcContext *ctx, TcType *ty, uint32_t before) {
    uint32_t n = before + 1u;
    if (!ty || n >= HELD_TOO_LARGE) return HELD_TOO_LARGE;
    ty = tc_unwrap_alias(ctx, tc_resolve(ctx, ty));
    switch (ty->kind) {
        case TC_TY_OPTIONAL: case TC_TY_ARRAY: case TC_TY_SET: case TC_TY_METATYPE: return parts_of_type(ctx, ty->as.inner, n);
        case TC_TY_DICT: return parts_of_type(ctx, ty->as.dict.val, parts_of_type(ctx, ty->as.dict.key, n));
        case TC_TY_TUPLE:
            for (uint32_t i = 0; i < ty->as.tuple.count && n < HELD_TOO_LARGE; ++i) n = parts_of_type(ctx, ty->as.tuple.elems[i].type, n);
            return n;
        case TC_TY_NOMINAL:
            for (uint32_t i = 0; i < ty->as.nominal.type_arg_count && n < HELD_TOO_LARGE; ++i)
                n = parts_of_type(ctx, ty->as.nominal.type_args[i], n);
            return n;
        default: return n;
    }
}

static bool seen_before(HoldsSearch *s, uint32_t tid, TcType *ty) {
    if (!s->ctx->typedefs[tid].gen_param_count) {
        const bool before = s->looked_at[tid] == s->root + 1u;
        s->looked_at[tid] = s->root + 1u;
        return before;
    }
    for (uint32_t i = 0; i < s->count; ++i)
        if (s->seen[i] == ty || tc_type_same(s->ctx, s->seen[i], ty)) return true;
    if (s->count == s->cap) {
        s->cap = s->cap ? s->cap * 2u : 16u;
        TcType **more = realloc(s->seen, s->cap * sizeof *more);
        if (!more) abort();
        s->seen = more;
    }
    s->seen[s->count++] = ty;
    return false;
}

static Holds type_holds(HoldsSearch *s, TcType *ty, const Held *outer);

/* What one member stores in the value itself. */
static Holds member_holds(HoldsSearch *s, const AstDecl *of, const TcMemberDef *m, const TcSubst *sub, const Held *outer) {
    Holds found = HOLDS_NOT;
    if (m->kind == TC_MEM_CASE) {
        if (!m->ast_decl || m->ast_decl->as.enum_case.is_indirect || (of && (of->mods & MOD_INDIRECT))) return found;
        for (uint32_t i = 0; !found && m->params && i < m->param_count; ++i)
            found = type_holds(s, sub ? tc_subst(s->ctx, m->params[i].type, sub, 0) : m->params[i].type, outer);
    } else if (is_stored_here(m)) {
        TcType *stored = stored_type(m);
        found = type_holds(s, stored && sub ? tc_subst(s->ctx, stored, sub, 0) : stored, outer);
    }
    return found;
}

static Holds type_holds(HoldsSearch *s, TcType *ty, const Held *outer) {
    TcContext *ctx = s->ctx;
    if (!ty) return HOLDS_NOT;
    ty = tc_unwrap_alias(ctx, tc_resolve(ctx, ty));
    if (ty->kind == TC_TY_OPTIONAL) return type_holds(s, ty->as.inner, outer);
    if (ty->kind == TC_TY_TUPLE) {
        Holds found = HOLDS_NOT;
        for (uint32_t i = 0; !found && i < ty->as.tuple.count; ++i) found = type_holds(s, ty->as.tuple.elems[i].type, outer);
        return found;
    }
    if (ty->kind != TC_TY_NOMINAL || ty->as.nominal.type_def_idx >= ctx->typedef_count) return HOLDS_NOT;
    const uint32_t tid = ty->as.nominal.type_def_idx;
    if (tid == s->root) return tc_type_same(ctx, ty, s->self) ? HOLDS_ITSELF : HOLDS_ANOTHER;
    const TcTypeDef *td = &ctx->typedefs[tid];
    if (td->kind != TC_NOM_STRUCT && td->kind != TC_NOM_ENUM) return HOLDS_NOT;
    const Held here = {.tid = tid, .size = td->gen_param_count ? parts_of_type(ctx, ty, 0) : 1u, .outer = outer};
    if (here.size >= HELD_TOO_LARGE) return HOLDS_NOT;
    /* One that comes back no smaller holds itself, which is said where it is the root. */
    for (const Held *h = td->gen_param_count ? outer : NULL; h; h = h->outer)
        if (h->tid == tid && h->size <= here.size) return HOLDS_NOT;
    if (seen_before(s, tid, ty)) return HOLDS_NOT;
    TcSubst *sub = NULL;
    if (td->gen_param_count) {
        sub = ARENA_ALLOC(&ctx->arena, TcSubst);
        *sub = (TcSubst){.self_type = ty};
        tc_bind_type_args(ctx, sub, ty, tid);
    }
    Holds found = HOLDS_NOT;
    for (uint32_t i = 0; !found && i < ctx->typedefs[tid].member_count; ++i) {
        const TcMemberDef m = ctx->typedefs[tid].members[i];
        found = member_holds(s, ctx->typedefs[tid].ast_decl, &m, sub, &here);
    }
    return found;
}

static void report_holds(TcContext *ctx, uint32_t tid, const TcMemberDef *m, Holds found, TcType *self) {
    const TcTypeDef *td = &ctx->typedefs[tid];
    ctx->cur_file = m->file;
    if (found == HOLDS_ANOTHER)
        tc_diag_emit(ctx, TC_DIAG_ERROR, td->ast_decl->loc, "value type '%s' has infinite size", tc_ty_str(ctx, self));
    else if (td->kind == TC_NOM_ENUM)
        tc_diag_emit(ctx, TC_DIAG_ERROR, td->ast_decl->loc, "recursive enum '%s' is not marked 'indirect'", tc_ty_str(ctx, self));
    else
        tc_diag_emit(ctx, TC_DIAG_ERROR, m->ast_decl->loc, "value type '%s' cannot have a stored property that recursively contains it",
                     tc_ty_str(ctx, self));
}

void tc_check_recursive_value_types(TcContext *ctx) {
    if (ctx->typedef_count == 0) return;
    HoldsSearch s = {.ctx = ctx, .looked_at = calloc(ctx->typedef_count, sizeof *s.looked_at)};
    if (!s.looked_at) abort();
    for (uint32_t i = 0, all = ctx->typedef_count; i < all; i++) {
        const TcTypeDef *td = &ctx->typedefs[i];
        if ((td->kind != TC_NOM_STRUCT && td->kind != TC_NOM_ENUM) || td->is_builtin || td->is_from_sdk || !td->ast_decl) continue;
        s.root = i;
        s.self = tc_build_owner_self_type(ctx, td, i);
        s.count = 0;
        Holds found = HOLDS_NOT;
        for (uint32_t m = 0; !found && m < ctx->typedefs[i].member_count; m++) {
            const TcMemberDef md = ctx->typedefs[i].members[m];
            found = member_holds(&s, ctx->typedefs[i].ast_decl, &md, NULL, NULL);
            if (found && md.ast_decl) report_holds(ctx, i, &md, found, s.self);
        }
    }
    free(s.seen);
    free(s.looked_at);
}

/* An operator requirement can be met by a function of the file as well as by a static method. */
static bool operator_for(TcContext *ctx, uint32_t tid, const char *op) {
    StrView name = sv_from_cstr(op);
    for (TcSymbol *s = tc_first_symbol_named(ctx, &ctx->global_scope, name); s; s = tc_next_symbol_named(ctx, &ctx->global_scope, s)) {
        if (s->kind != TC_SYM_FUNC || !s->ast_decl || s->param_count != 2 || tc_hidden_symbol(ctx, s)) continue;
        bool both = true;
        for (uint32_t i = 0; both && i < 2; ++i) {
            TcType *t = tc_unwrap_alias(ctx, tc_resolve(ctx, s->params[i].type));
            both = t->kind == TC_TY_GEN_PARAM || (t->kind == TC_TY_NOMINAL && t->as.nominal.type_def_idx == tid);
        }
        if (both) return true;
    }
    return false;
}

/* A refined protocol can supply a default implementation when a stored
 * value prevents synthesis. Check the signature to exclude unrelated
 * overloads and initializers. */
static bool implemented_requirement(TcContext *ctx, uint32_t tid, const char *protocol, const char *member, TcMemberKind kind) {
    uint32_t proto = tc_image_named_def(ctx, sv_from_cstr(protocol));
    if (proto >= ctx->typedef_count) return false;
    StrView name = sv_from_cstr(member);
    const TcImageMembers *wants = tc_image_members(ctx, proto, name);
    const TcImageMembers *members = tc_image_members(ctx, tid, name);
    for (uint32_t i = 0; i < members->count; ++i) {
        const TcMemberDef *have = members->items[i];
        if (have->kind != kind || !have->ast_decl || !have->ast_decl->as.func_decl.has_body ||
            have->gen_param_count || (have->extension_where && have->extension_where->req_count) ||
            (have->conformance_where && have->conformance_where->req_count)) continue;
        for (uint32_t j = 0; j < wants->count; ++j) {
            const TcMemberDef *want = wants->items[j];
            if (want->owner_type_idx == proto && want->kind == kind && !want->is_protocol_default &&
                (!have->is_async || want->is_async) && tc_may_satisfy(ctx, want, have)) return true;
        }
    }
    return false;
}

void tc_check_synthesized_conformances(TcContext *ctx) {
    /* 1. Validate synthesized protocol conformances on user-defined types */
    for (uint32_t i = 0; i < ctx->typedef_count; i++) {
        TcTypeDef *td = &ctx->typedefs[i];
        if (td->is_builtin || td->is_from_sdk || td->is_from_rmod || tc_is_imported(td->file)) continue;
        ctx->cur_file = td->file;
        if (td->kind != TC_NOM_STRUCT && td->kind != TC_NOM_ENUM && td->kind != TC_NOM_CLASS) continue;
        SrcLoc loc = td->ast_decl ? td->ast_decl->loc : (SrcLoc){0, 0, 1, 1};
        char tname[128];
        snprintf(tname, sizeof(tname), "%.*s", (int)td->name.len, td->name.ptr);

        /* What the type demands of its parameters holds for what it stores. */
        TcBodyScope bounds;
        uint32_t owner = i;
        TcType *self = tc_build_owner_self_type(ctx, td, i);
        if (ctx->opts.image) (void)tc_enter_bounds(ctx, &bounds, self, &owner, NULL, td->gen_params, td->gen_param_count, NULL);
        td = &ctx->typedefs[i];

        /* CaseIterable */
        if (tc_td_declares_protocol(td, sv_from_cstr("CaseIterable"))) {
            bool has_manual = tc_td_has_member_named(td, "allCases", true, TC_MEM_VAR) ||
                              tc_td_has_member_named(td, "allCases", true, TC_MEM_LET);
            if (!has_manual && (td->kind != TC_NOM_ENUM || tc_td_enum_has_payload_case(td))) {
                tc_diag_emit(ctx, TC_DIAG_ERROR, loc,
                             "type '%s' does not conform to protocol 'CaseIterable'", tname);
            }
        }

        /* Comparable: enums without a raw type whose payloads are Comparable can synthesize it */
        if (tc_td_declares_protocol(td, sv_from_cstr("Comparable")) &&
            !tc_td_has_member_named(td, "<", true, TC_MEM_FUNC) && !operator_for(ctx, i, "<")) {
            bool derived = td->kind == TC_NOM_ENUM;
            for (uint32_t m = 0; derived && m < ctx->typedefs[i].member_count; ++m) {
                const TcMemberDef *md = &ctx->typedefs[i].members[m];
                for (uint32_t p = 0; derived && md->kind == TC_MEM_CASE && md->params && p < md->param_count; ++p)
                    derived = tc_check_type_conforms(ctx, ctx->typedefs[i].members[m].params[p].type, sv_from_cstr("Comparable"), 0);
            }
            td = &ctx->typedefs[i];
            if (!derived) {
                tc_diag_emit(ctx, TC_DIAG_ERROR, loc,
                             "type '%s' does not conform to protocol 'Comparable'", tname);
            }
        }

        /* Equatable / Hashable / Codable / Encodable / Decodable */
        const char *synth_protos[] = { "Equatable", "Hashable", "Codable", "Encodable", "Decodable" };
        for (size_t pi = 0; pi < sizeof(synth_protos) / sizeof(synth_protos[0]); pi++) {
            const char *pname = synth_protos[pi];
            StrView psv = sv_from_cstr(pname);
            if (!tc_td_declares_protocol(td, psv)) continue;
            if (pi == 0 && (tc_td_has_member_named(td, "==", true, TC_MEM_FUNC) || operator_for(ctx, i, "=="))) continue;
            if (pi == 1 && (tc_td_has_member_named(td, "hash", false, TC_MEM_FUNC) ||
                            tc_td_has_member_named(td, "hashValue", false, TC_MEM_VAR))) continue;
            if (pi == 2 && tc_td_has_member_named(td, "encode", false, TC_MEM_FUNC) &&
                tc_td_has_member_named(td, "init", false, TC_MEM_INIT)) continue;
            if (pi == 3 && tc_td_has_member_named(td, "encode", false, TC_MEM_FUNC)) continue;
            if (pi == 4 && tc_td_has_member_named(td, "init", false, TC_MEM_INIT)) continue;
            /* RawRepresentable supplies default == / hash(into:) when RawValue conforms,
               and default encode(to:) / init(from:) for the stdlib raw value types. */
            if (tc_check_type_conforms(ctx, self, sv_from_cstr("RawRepresentable"), 0)) {
                TcType *raw = tc_project_type(ctx, self, sv_from_cstr("RawValue"));
                td = &ctx->typedefs[i];
                TcType *rr = raw ? tc_unwrap_alias(ctx, tc_resolve(ctx, raw)) : NULL;
                if (rr && rr->kind != TC_TY_ERROR) {
                    bool supplied = false;
                    if (pi == 0 || pi == 1) {
                        supplied = tc_check_type_conforms(ctx, rr, psv, 0);
                        td = &ctx->typedefs[i];
                    } else if (rr->kind == TC_TY_PRIM) {
                        switch (rr->as.prim) {
                            case TC_PRIM_BOOL:
                            case TC_PRIM_INT: case TC_PRIM_INT8: case TC_PRIM_INT16: case TC_PRIM_INT32: case TC_PRIM_INT64:
                            case TC_PRIM_UINT: case TC_PRIM_UINT8: case TC_PRIM_UINT16: case TC_PRIM_UINT32: case TC_PRIM_UINT64:
                            case TC_PRIM_DOUBLE: case TC_PRIM_FLOAT: case TC_PRIM_STRING:
                                supplied = true;
                                break;
                            default: break;
                        }
                    } else if (rr->kind == TC_TY_NOMINAL) {
                        StrView rn = rr->as.nominal.name;
                        supplied = sv_eq_cstr(rn, "Int128") || sv_eq_cstr(rn, "UInt128") ||
                                   sv_eq_cstr(rn, "Swift.Int128") || sv_eq_cstr(rn, "Swift.UInt128");
                    }
                    if (supplied) continue;
                }
            }
            td = &ctx->typedefs[i];
            if (td->kind == TC_NOM_CLASS && (pi == 0 || pi == 1)) {
                /* Classes cannot synthesize Equatable/Hashable without manual implementation */
                tc_diag_emit(ctx, TC_DIAG_ERROR, loc,
                             "type '%s' does not conform to protocol '%s'", tname, pname);
                continue;
            }
            bool ok = true;
            if (td->kind == TC_NOM_STRUCT) {
                for (uint32_t m = 0; m < td->member_count; m++) {
                    TcMemberDef *md = &td->members[m];
                    if (md->is_static || md->is_computed || (md->kind != TC_MEM_VAR && md->kind != TC_MEM_LET)) continue;
                    if (!tc_check_type_conforms(ctx, stored_type(md), psv, 0)) {
                        ok = false;
                        break;
                    }
                }
            } else if (td->kind == TC_NOM_ENUM) {
                for (uint32_t m = 0; m < td->member_count; m++) {
                    TcMemberDef *md = &td->members[m];
                    if (md->kind != TC_MEM_CASE || md->param_count == 0 || !md->params) continue;
                    for (uint32_t p = 0; p < md->param_count; p++) {
                        if (!tc_check_type_conforms(ctx, md->params[p].type, psv, 0)) {
                            ok = false;
                            break;
                        }
                    }
                    if (!ok) break;
                }
            }
            if (!ok && ctx->opts.image && pi >= 2) {
                ok = (pi == 4 || implemented_requirement(ctx, i, synth_protos[3], "encode", TC_MEM_FUNC)) &&
                     (pi == 3 || implemented_requirement(ctx, i, synth_protos[4], "init", TC_MEM_INIT));
                td = &ctx->typedefs[i];
            }
            if (!ok) {
                tc_diag_emit(ctx, TC_DIAG_ERROR, loc,
                             "type '%s' does not conform to protocol '%s'", tname, pname);
            }
        }
        if (ctx->opts.image) tc_leave_bounds(ctx, &bounds);
    }

    /* 2. Validate deferred Hashable constraints on Set<T> and Dictionary<K, V> */
    for (uint32_t i = 0; i < ctx->deferred_hashable_count; i++) {
        TcDeferredHashable *dh = &ctx->deferred_hashable[i];
        TcType *ty = tc_unwrap_alias(ctx, tc_resolve(ctx, dh->type));
        if (!tc_type_needs_strict_proto_check(ctx, ty, 0)) continue;
        /* Enclosing generic bounds are no longer active here; skip types containing generic parameters. */
        bool has_gen = false;
        TcType *stack[32];
        uint32_t sp = 0;
        stack[sp++] = ty;
        while (sp && !has_gen) {
            TcType *cur = tc_unwrap_alias(ctx, tc_resolve(ctx, stack[--sp]));
            if (!cur) continue;
            if (cur->kind == TC_TY_GEN_PARAM) { has_gen = true; break; }
            if ((cur->kind == TC_TY_OPTIONAL || cur->kind == TC_TY_ARRAY || cur->kind == TC_TY_SET ||
                 cur->kind == TC_TY_METATYPE) && sp < 32) {
                stack[sp++] = cur->as.inner;
            } else if (cur->kind == TC_TY_DICT) {
                if (sp < 32) stack[sp++] = cur->as.dict.key;
                if (sp < 32) stack[sp++] = cur->as.dict.val;
            } else if (cur->kind == TC_TY_TUPLE) {
                for (uint32_t k = 0; k < cur->as.tuple.count && sp < 32; k++)
                    stack[sp++] = cur->as.tuple.elems[k].type;
            } else if (cur->kind == TC_TY_NOMINAL) {
                for (uint32_t k = 0; k < cur->as.nominal.type_arg_count && sp < 32; k++)
                    stack[sp++] = cur->as.nominal.type_args[k];
            }
        }
        if (has_gen) continue;
        ctx->cur_file = dh->file;
        if (!tc_check_type_conforms(ctx, ty, sv_from_cstr("Hashable"), 0)) {
            tc_diag_emit(ctx, TC_DIAG_ERROR, dh->loc,
                         "type '%s' does not conform to protocol 'Hashable'", tc_ty_str(ctx, ty));
        }
    }
}
