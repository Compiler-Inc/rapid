#define _POSIX_C_SOURCE 200809L

#include "typecheck_image.h"

/* Member lookup. */

TcType *tc_build_owner_self_type(TcContext *ctx, const TcTypeDef *td, uint32_t td_idx) {
    TcPrimKind pk;
    if (td->is_builtin && tc_lookup_prim_kind(td->name, &pk)) {
        return tc_mk_prim(ctx, pk);
    }
    if (td->gen_param_count == 0) {
        return tc_mk_nominal(ctx, td->module, td->name, NULL, 0, td_idx);
    }
    TcType **gargs = ARENA_ALLOC_N(&ctx->arena, TcType *, td->gen_param_count);
    for (uint32_t i = 0; i < td->gen_param_count; i++) {
        gargs[i] = tc_mk_own_arg(ctx, &td->gen_params[i]);
    }
    if (sv_eq_cstr(td->name, "Array") && td->gen_param_count == 1) return tc_mk_array(ctx, gargs[0]);
    if (sv_eq_cstr(td->name, "Set") && td->gen_param_count == 1) return tc_mk_set(ctx, gargs[0]);
    if (sv_eq_cstr(td->name, "Optional") && td->gen_param_count == 1) return tc_mk_opt(ctx, gargs[0]);
    if (sv_eq_cstr(td->name, "Dictionary") && td->gen_param_count == 2) return tc_mk_dict(ctx, gargs[0], gargs[1]);
    return tc_mk_nominal(ctx, td->module, td->name, gargs, td->gen_param_count, td_idx);
}

/* The entry of a type that the checker has a kind of its own for. A type of the program can have
 * the same name. */
static uint32_t library_type(TcContext *ctx, const char *name) {
    /* CGFloat is the one type that the language converts by itself and Swift does not declare. */
    static const char *const modules[] = {"Swift", "CoreFoundation", "CoreGraphics"};
    for (uint32_t i = 0; ctx->opts.image && i < 3u; ++i) {
        SdkDeclId id = sdk_find_nominal(ctx->opts.image, sv_from_cstr(modules[i]), sv_from_cstr(name));
        if (id != SDK_NONE) return tc_image_typedef(ctx, id);
    }
    return tc_find_typedef_idx(ctx, sv_from_cstr(name));
}

uint32_t tc_get_type_def_for_type(TcContext *ctx, TcType *ty) {
    ty = tc_underlying_type(ctx, ty);
    switch (ty->kind) {
        case TC_TY_GEN_PARAM:
            if (ctx->opts.image) return tc_image_param_def(ctx, ty);
            /* fall through */
        case TC_TY_VAR: {
            const AstType *bound = NULL;
            if (ty->kind == TC_TY_VAR) bound = ctx->tvars[ty->as.var.id].constraint;
            else for (uint32_t i = 0; i < ctx->active_gen_count; ++i)
                if (ctx->active_gens[i].id == ty->as.gen_param.id)
                    bound = ctx->active_gens[i].constraint;
            /* Inside a protocol its associated types keep their own bounds. */
            if (!bound && ty->kind == TC_TY_GEN_PARAM && ctx->cur_owner_idx < ctx->typedef_count &&
                ctx->typedefs[ctx->cur_owner_idx].kind == TC_NOM_PROTOCOL) {
                TcAssociated *a = tc_lookup_associated(&ctx->typedefs[ctx->cur_owner_idx], ty->as.gen_param.name);
                if (a && a->type && a->type->kind == TC_TY_GEN_PARAM && a->type->as.gen_param.id == ty->as.gen_param.id && a->decl->kind == DECL_ASSOCIATEDTYPE && a->decl->as.alias_decl.inherit_count)
                    bound = a->decl->as.alias_decl.inherits[0];
            }
            return tc_bound_typedef(ctx, bound);
        }
        case TC_TY_PRIM:
            return library_type(ctx, tc_prim_name(ty->as.prim));
        case TC_TY_ARRAY:
            return library_type(ctx, "Array");
        case TC_TY_SET:
            return library_type(ctx, "Set");
        case TC_TY_DICT:
            return library_type(ctx, "Dictionary");
        case TC_TY_OPTIONAL:
            return library_type(ctx, "Optional");
        case TC_TY_NOMINAL:
            if (ty->as.nominal.type_def_idx == TC_NO_INDEX) {
                uint32_t resolved = tc_find_typedef_idx_in_mod(ctx, ty->as.nominal.module, ty->as.nominal.name);
                if (resolved != TC_NO_INDEX) tc_bind_nominal(ctx, ty, resolved);
            }
            if (ctx->opts.image && ctx->body_rules) {
                uint32_t self = tc_image_self_def(ctx, ty);
                if (self != TC_NO_INDEX) return self;
            }
            return ty->as.nominal.type_def_idx;
        default:
            return TC_NO_INDEX;
    }
}

void tc_extract_type_args(TcContext *ctx, TcType *ty, TcTypeArgs *out) {
    *out = (TcTypeArgs){0};
    if (!ty) return;
    ty = tc_underlying_type(ctx, ty);
    switch (ty->kind) {
        case TC_TY_ARRAY:
        case TC_TY_SET:
        case TC_TY_OPTIONAL:
            out->items = out->pair;
            out->pair[0] = ty->as.inner;
            out->count = 1;
            break;
        case TC_TY_DICT:
            out->items = out->pair;
            out->pair[0] = ty->as.dict.key;
            out->pair[1] = ty->as.dict.val;
            out->count = 2;
            break;
        case TC_TY_NOMINAL:
            out->items = ty->as.nominal.type_args;
            out->count = ty->as.nominal.type_arg_count;
            break;
        default:
            break;
    }
}

void tc_bind_type_args(TcContext *ctx, TcSubst *sub, TcType *ty, uint32_t tid) {
    TcTypeArgs args;
    tc_extract_type_args(ctx, ty, &args);
    if (!args.count || tid >= ctx->typedef_count) return;
    const TcTypeDef *td = &ctx->typedefs[tid];
    for (uint32_t i = 0; i < args.count && i < td->gen_param_count; ++i)
        tc_subst_add(sub, td->gen_params[i].id, args.items[i]);
}

bool tc_is_value_type_def(const TcTypeDef *td) {
    return td && !td->only_extended && (td->kind == TC_NOM_STRUCT || td->kind == TC_NOM_ENUM);
}

static bool member_init_sig_eq(TcContext *ctx, const TcMemberDef *a, const TcMemberDef *b) {
    if (a->param_count != b->param_count) return false;
    for (uint32_t i = 0; i < a->param_count; i++) {
        if (!sv_eq(a->params[i].label, b->params[i].label)) return false;
        /* The older table repeats a declaration without the types it cannot name. */
        if (a->is_from_sdk && b->is_from_sdk && (tc_type_has_unknown(ctx, a->params[i].type, 0) ||
            tc_type_has_unknown(ctx, b->params[i].type, 0))) continue;
        if (a->params[i].type == b->params[i].type) continue;
        char ba[128], bb[128];
        tc_format_type(ctx, a->params[i].type, ba, sizeof(ba));
        tc_format_type(ctx, b->params[i].type, bb, sizeof(bb));
        if (strcmp(ba, bb) != 0) return false;
    }
    return true;
}

bool tc_member_list_has_init_sig(TcContext *ctx, const TcMemberDef *list, uint32_t count,
                                 const TcMemberDef *cand) {
    for (uint32_t i = 0; i < count; i++) {
        if (list[i].kind == TC_MEM_INIT && member_init_sig_eq(ctx, &list[i], cand)) {
            return true;
        }
    }
    return false;
}

/* A method of a class hides those of its superclass that it overrides, and
 * the others stay overloads beside it. */
static bool only_functions(const TcMemberDef *list, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) if (list[i].kind != TC_MEM_FUNC) return false;
    return count != 0;
}

/* Whether two methods agree as far as is known. A module or a table can
 * name the parameters of a generic superclass, which says nothing here. */
static bool may_restate(TcContext *ctx, const TcMemberDef *own, const TcMemberDef *base) {
    if (own->param_count != base->param_count) return false;
    bool unread = !own->ast_decl || !base->ast_decl;
    for (uint32_t i = 0; i < own->param_count; ++i) {
        StrView a = own->params[i].label, b = base->params[i].label;
        if (sv_eq_cstr(a, "_")) a = sv_empty();
        if (sv_eq_cstr(b, "_")) b = sv_empty();
        if (!sv_eq(a, b)) return false;
        unread |= tc_type_has_unknown(ctx, base->params[i].type, 0) || tc_type_has_unknown(ctx, own->params[i].type, 0);
    }
    return unread;
}

static bool overridden(TcContext *ctx, uint32_t tid, const TcMemberDef *own, uint32_t count,
                       const TcMemberDef *inherited) {
    TcMemberDef seen = *inherited, *base = &seen;
    tc_seen_from_subclass(ctx, base, tid);
    for (uint32_t i = 0; i < count; ++i) {
        if (own[i].is_static != base->is_static) continue;
        if (member_init_sig_eq(ctx, &own[i], base) || may_restate(ctx, &own[i], base)) return true;
        /* An override can take a more general type, and a header writes the
         * labels and types of its methods in another way. */
        if (own[i].ast_decl && (own[i].ast_decl->mods & MOD_OVERRIDE) && own[i].param_count == base->param_count &&
            (base->is_from_sdk || base->is_objc)) return true;
    }
    return false;
}

/* A protocol requirement alone supplies no implementation to a concrete
 * receiver. Reach each ancestor once even when a diamond names it twice.
 * Keep differently labelled and differently typed overloads available. */
static uint32_t collect_protocol_members(TcContext *ctx, uint32_t root, StrView name,
                                         bool want_static, bool want_instance,
                                         TcMemberDef *out, uint32_t found, uint32_t limit) {
    uint32_t queue[TC_MAX_OVERLOAD_CANDS] = {root}, count = 1;
    const AstWhereClause *conditions[TC_MAX_OVERLOAD_CANDS] = {0};
    bool defaults_only = ctx->typedefs[root].kind != TC_NOM_PROTOCOL;
    for (uint32_t q = 0; q < count && found < limit; ++q) {
        TcTypeDef *td = &ctx->typedefs[queue[q]];
        for (uint32_t i = 0; i < td->inherit_count && count < TC_MAX_OVERLOAD_CANDS; ++i) {
            uint32_t idx = tc_find_typedef_idx(ctx, td->inherits[i]);
            if (idx == TC_NO_INDEX || ctx->typedefs[idx].kind != TC_NOM_PROTOCOL) continue;
            uint32_t k = 0;
            while (k < count && queue[k] != idx) ++k;
            if (k == count) {
                conditions[count] = conditions[q];
                queue[count++] = idx;
            }
        }
        if (q == 0) {
            for (TcConditionalConformance *c = td->conditional;
                 c && count < TC_MAX_OVERLOAD_CANDS; c = c->next) {
                uint32_t idx = tc_find_typedef_idx(ctx, c->protocol);
                if (idx == TC_NO_INDEX || ctx->typedefs[idx].kind != TC_NOM_PROTOCOL ||
                    tc_td_declares_protocol(td, c->protocol)) continue;
                conditions[count] = c->where;
                queue[count++] = idx;
            }
        }
        if (q == 0) continue; /* direct members already collected */
        for (uint32_t i = tc_next_member_named(td, name, 0); i != TC_NO_INDEX && found < limit; i = tc_next_member_named(td, name, i + 1u)) {
            const TcMemberDef *m = &td->members[i];
            if (defaults_only && !m->is_protocol_default) continue;
            if (m->kind == TC_MEM_INIT || (m->is_static ? want_static : want_instance)) {
                out[found] = *m;
                out[found++].conformance_where = conditions[q];
            }
        }
    }
    return found;
}

/* What Self means in the signatures of a library type. In a protocol it is
 * whatever conforms, which tc_subst puts in for each use. */
static TcType *table_self(TcContext *ctx, uint32_t tid) {
    const TcTypeDef *td = &ctx->typedefs[tid];
    if (td->kind == TC_NOM_PROTOCOL)
        return tc_mk_nominal(ctx, sv_empty(), sv_from_cstr("Self"), NULL, 0, tid);
    return tc_build_owner_self_type(ctx, td, tid);
}

/* Members that this module adds to a library protocol, for a library type
 * which conforms to it. The entry of the type does not list the protocol. */
static uint32_t extension_members(TcContext *ctx, uint32_t root, StrView name, bool want_static,
                                  bool want_instance, TcMemberDef *out, uint32_t found, uint32_t limit) {
    if (ctx->typedefs[root].ast_decl || ctx->typedefs[root].kind == TC_NOM_PROTOCOL) return found;
    TcType *self = NULL;
    for (uint32_t p = 0; p < ctx->extended_count; ++p) {
        uint32_t idx = ctx->extended_protocols[p];
        int conforms = idx == root ? 0 : -1;
        for (uint32_t i = 0; i < ctx->typedefs[idx].member_count && found < limit && conforms; ++i) {
            const TcMemberDef *m = &ctx->typedefs[idx].members[i];
            if (!m->is_protocol_default || !m->ast_decl || !sv_eq(m->name, name)) continue;
            if (m->kind != TC_MEM_INIT && !(m->is_static ? want_static : want_instance)) continue;
            bool seen = false;
            for (uint32_t k = 0; k < found && !seen; ++k) seen = out[k].ast_decl == m->ast_decl;
            if (seen) continue;
            if (conforms < 0) {
                if (!self) self = tc_build_owner_self_type(ctx, &ctx->typedefs[root], root);
                conforms = tc_check_type_conforms(ctx, self, ctx->typedefs[idx].name, 0);
            }
            if (conforms) out[found++] = ctx->typedefs[idx].members[i];
        }
    }
    return found;
}

/* The type that a path such as Outer.Name means where the attribute is written. */
static bool attribute_names_type(TcContext *ctx, StrView path, uint32_t *tid) {
    TcNameRef ref = {.tid = TC_NO_INDEX};
    for (uint32_t start = 0, end = 0; end <= path.len; ++end) {
        if (end < path.len && path.ptr[end] != '.') continue;
        StrView part = sv_make(path.ptr + start, end - start);
        if (!(start ? tc_lookup_nested_type(ctx, ref.tid, part, &ref) : tc_lookup_type(ctx, part, &ref)) ||
            ref.tid >= ctx->typedef_count) return false;
        start = end + 1u;
    }
    *tid = ref.tid;
    return true;
}

/* A library type whose members are not all known can have one too, unless it is there for something else. */
static bool has_wrapped_value(TcContext *ctx, uint32_t tid) {
    TcMemberDef value;
    return tc_collect_members_rec(ctx, tid, sv_from_cstr("wrappedValue"), false, true, &value, 1, 0) &&
           (!value.not_known || !tc_declares_builder(ctx, tid));
}

bool tc_attribute_is_wrapper(TcContext *ctx, const AstAttr *attr, uint32_t *tid) {
    StrView name = attr->name;
    if (name.len && name.ptr[0] == '@') name = sv_make(name.ptr + 1, name.len - 1);
    for (uint32_t i = 0; i < name.len; ++i)
        if (name.ptr[i] == '<') name.len = i;
    TcMemberDef value;
    /* Where the name leads to a type, no other one of that name counts. */
    if (ctx->opts.image && attribute_names_type(ctx, name, tid))
        return tc_collect_members_rec(ctx, *tid, sv_from_cstr("wrappedValue"), false, true, &value, 1, 0) != 0;
    for (uint32_t i = name.len; i > 0; --i)
        if (name.ptr[i - 1] == '.') { name = sv_make(name.ptr + i, name.len - i); break; }
    if (!name.len || !isupper((unsigned char)name.ptr[0])) return false;
    /* An unrelated nested type can have the same name. */
    TcNameRef seen;
    bool path = attr->name.len && memchr(attr->name.ptr, '.', attr->name.len);
    if (!path && !ctx->opts.image && tc_lookup_type(ctx, name, &seen) && !seen.alias && seen.tid < ctx->typedef_count &&
        ctx->typedefs[seen.tid].ast_decl &&
        has_wrapped_value(ctx, seen.tid)) {
        *tid = seen.tid;
        return true;
    }
    for (uint32_t i = tc_first_type_named(ctx, name); i != TC_NO_INDEX; i = tc_next_type_named(ctx, name, i)) {
        *tid = i;
        if (has_wrapped_value(ctx, i)) return true;
    }
    *tid = tc_sdk_find_and_register_type(ctx, sv_empty(), name);
    if (*tid == TC_NO_INDEX) return false;
    return has_wrapped_value(ctx, *tid);
}

/* $x and _x of a property declared with a wrapper. */
static uint32_t wrapper_member(TcContext *ctx, uint32_t td_idx, StrView name, bool is_static,
                               TcMemberDef *out) {
    if (name.len < 2 || (name.ptr[0] != '$' && name.ptr[0] != '_')) return 0;
    StrView base = sv_make(name.ptr + 1, name.len - 1);
    TcTypeDef *td = &ctx->typedefs[td_idx];
    for (uint32_t i = tc_next_member_named(td, base, 0); i != TC_NO_INDEX; i = tc_next_member_named(td, base, i + 1u)) {
        TcMemberDef m = td->members[i];
        if (!m.wrapping || m.is_static != is_static) continue;
        const TcWrapping *w = m.wrapping;
        bool storage = name.ptr[0] == '_';
        if (!storage && !w->projected) return 0;
        m.name = name;
        m.is_computed = true;
        m.wrapping = NULL;
        m.type = m.ret_type = storage ? w->levels[0].type : w->projected;
        if (!storage) {
            TcIndexAccess access = tc_property_access(ctx, &w->projection, w->levels[0].tid);
            m.is_mutable = access != TC_INDEX_GET;
            m.setter_unknown = access == TC_INDEX_REF_SET;
        } else {
            m.is_mutable = true;
        }
        *out = m;
        return 1;
    }
    return 0;
}

/* A class without a designated initializer has those of its superclass. One
 * that overrides them all keeps the convenience initializers. The library
 * table does not tell which are designated, so one override is enough. */
static bool inherits_initializers(const TcTypeDef *td) {
    return !td->has_explicit_init || (!td->is_from_sdk && !td->is_from_rmod &&
                                      (!td->has_designated_init || td->overrides_init));
}

/* Keep a written Self until substitution knows the receiver. Looking up T: Base uses
 * Base's own declaration index even though the result of T.make() is T. */
static void keep_dynamic_result(TcContext *ctx, TcMemberDef *m) {
    const AstDecl *d = m->ast_decl;
    const AstType *written = NULL;
    if (!d || m->kind == TC_MEM_INIT || m->owner_type_idx >= ctx->typedef_count ||
        ctx->typedefs[m->owner_type_idx].kind != TC_NOM_CLASS) return;
    if (d->kind == DECL_FUNC || d->kind == DECL_SUBSCRIPT) written = d->as.func_decl.ret_type;
    for (uint32_t b = 0; d->kind == DECL_VAR && b < d->as.var_decl.binding_count; ++b) {
        const AstPatternBinding *pb = &d->as.var_decl.bindings[b];
        if (pb->pattern && pb->pattern->kind == PAT_IDENT && sv_eq(pb->pattern->as.ident.name, m->name)) written = pb->type;
    }
    bool optional = written && written->kind == TYPE_OPTIONAL;
    if (optional) written = written->as.unary.inner;
    if (!written || written->kind != TYPE_SELF) return;
    TcType *self = tc_mk_nominal(ctx, sv_empty(), sv_from_cstr("Self"), NULL, 0, m->owner_type_idx);
    if (optional) self = tc_mk_opt(ctx, self);
    if (m->kind == TC_MEM_VAR) m->type = self;
    m->ret_type = self;
}

/* Inside `extension P where Self == T`, `tc_enter_bounds` rewrites `cur_owner_idx` from `P` to `T`
 * while keeping `fixed_self` and `self_where` set; private members from that same extension remain visible. */
static bool same_constrained_extension(const TcContext *ctx, const TcMemberDef *m) {
    return m->is_protocol_default && ctx->fixed_self && ctx->self_where && m->extension_where == ctx->self_where &&
           m->file == ctx->cur_file && m->ast_decl && (m->ast_decl->mods & MOD_PRIVATE) &&
           m->owner_type_idx < ctx->typedef_count && ctx->typedefs[m->owner_type_idx].kind == TC_NOM_PROTOCOL &&
           !tc_spi_hidden(ctx, m->ast_decl, m->file);
}

/* A member of an @_spi group that this file did not import is as good as not there. A private one of another file is still
 * found when it is the only one. */
static bool is_skipped(const TcContext *ctx, const TcMemberDef *m, bool visible) {
    return visible ? (tc_hidden_member(ctx, m) && !same_constrained_extension(ctx, m))
                   : tc_spi_hidden(ctx, m->ast_decl, m->file);
}

/* Whether `m` is a member that code here sees, and not only one that could be there. */
bool tc_member_is_seen(const TcContext *ctx, const TcMemberDef *m) {
    return !m->not_known && (!tc_hidden_member(ctx, m) || same_constrained_extension(ctx, m));
}

/* Unwrap a typealias definition to the nominal or builtin definition it names. */
static uint32_t unwrap_alias_def(TcContext *ctx, uint32_t tid) {
    for (uint32_t depth = 0; depth < 16u && tid < ctx->typedef_count &&
         ctx->typedefs[tid].kind == TC_NOM_TYPEALIAS; ++depth) {
        TcType *target = tc_image_id(ctx, tid) != SDK_NONE
            ? tc_image_alias_target(ctx, tid) : tc_alias_target(ctx, tid);
        if (!target) break;
        uint32_t next = tc_get_type_def_for_type(ctx, target);
        if (next == TC_NO_INDEX || next == tid) break;
        tid = next;
    }
    return tid;
}

/* Within a declaring type, order declarations from this module ahead of imported modules
 * and SDK images, matching tc_compare_declarations for overloaded calls. */
static uint32_t member_origin_rank(const TcMemberDef *m) {
    if (m->origin == TC_ORIGIN_IMAGE) return 2u;
    if (m->origin == TC_ORIGIN_MODULE) return 1u;
    if (m->ast_decl) return tc_is_imported(m->file) ? 1u : 0u;
    return 2u;
}

/* With an image one list has the members of the program and of the library. One that may lack a
 * member, or does not fit, ends with an entry that is not known. */
static uint32_t image_members(TcContext *ctx, uint32_t tid, StrView name, const TcImageMembers *all,
                              bool want_static, bool want_instance, TcMemberDef *out, uint32_t max_out) {
    uint32_t found = 0;
    bool more = all->unknown;
    const bool derived = name.len > 1u && (name.ptr[0] == '$' || name.ptr[0] == '_');
    if (!all->count && !more && !derived) return 0;
    /* When every declaration is hidden, retain the original diagnostic fallback.
     * Otherwise the first visible one also starts the output scan. */
    uint32_t first = 0;
    while (first < all->count && is_skipped(ctx, all->items[first], true)) ++first;
    const bool visible = first != all->count;
    for (uint32_t i = visible ? first : 0; i < all->count; ++i) {
        const TcMemberDef *m = all->items[i];
        if (i != first && is_skipped(ctx, m, visible)) continue;
        bool init = m->kind == TC_MEM_INIT;
        if (!init && !(m->is_static ? want_static : want_instance)) continue;
        if (found == max_out) {
            more = true;
            break;
        }
        out[found] = *m;
        keep_dynamic_result(ctx, &out[found]);
        /* A subclass inherits its initializer. A protocol composition only supplies
         * a class bound. Keep that owner until the receiver binds its arguments. */
        if (init && m->owner_type_idx != tid && ctx->typedefs[tid].kind != TC_NOM_PROTOCOL &&
            ctx->typedefs[m->owner_type_idx].kind != TC_NOM_PROTOCOL) {
            tc_inherit_signature(ctx, &out[found], tid);
            out[found].owner_type_idx = tid;
        }
        ++found;
    }
    if (found > 1 && !tc_is_imported(ctx->cur_file)) {
        for (uint32_t i = 1; i < found; ++i) {
            if (out[i].kind == TC_MEM_INIT) continue;
            uint32_t rank = member_origin_rank(&out[i]);
            uint32_t owner = out[i].owner_type_idx;
            uint32_t j = i;
            while (j > 0 && out[j - 1].kind != TC_MEM_INIT &&
                   out[j - 1].owner_type_idx == owner &&
                   member_origin_rank(&out[j - 1]) > rank) --j;
            if (j != i) {
                TcMemberDef tmp = out[i];
                memmove(out + j + 1u, out + j, (i - j) * sizeof(*out));
                out[j] = tmp;
            }
        }
    }
    if (!found && want_instance && max_out) found = wrapper_member(ctx, tid, name, false, out);
    if (!found && want_static && max_out) found = wrapper_member(ctx, tid, name, true, out);
    /* A subclass has those of its superclasses, also where it overrides the property itself. */
    TcType *type = !found && derived && max_out && ctx->typedefs[tid].kind == TC_NOM_CLASS
                       ? tc_build_owner_self_type(ctx, &ctx->typedefs[tid], tid) : NULL;
    for (uint32_t above = tid, depth = 0; type && !found && depth < 64u; ++depth) {
        type = tc_image_superclass(ctx, type, above);
        above = !type || type->kind == TC_TY_ERROR ? TC_NO_INDEX : tc_get_type_def_for_type(ctx, type);
        if (above == TC_NO_INDEX) break;
        if (want_instance) found = wrapper_member(ctx, above, name, false, out);
        if (!found && want_static) found = wrapper_member(ctx, above, name, true, out);
    }
    if (!more || !max_out) return found;
    if (found == max_out) --found;
    out[found] = (TcMemberDef){.name = name, .kind = sv_eq_cstr(name, "init") ? TC_MEM_INIT : TC_MEM_FUNC,
                               .owner_type_idx = tid, .not_known = true,
                               .is_static = !want_instance, .type = tc_mk_unknown(ctx), .ret_type = tc_mk_unknown(ctx),
                               .origin = TC_ORIGIN_IMAGE};
    return found + 1u;
}

/* Whether a library signature has the labels of the call, in their order. An
 * unlabelled argument can also continue a variadic parameter. */
static bool has_labels(const TcContext *ctx, const char *labels, const char *types) {
    bool variadic = types && strstr(types, "...");
    for (uint32_t i = 0; i < ctx->init_arg_count; ++i) {
        StrView want = ctx->init_args[i].label;
        bool found = false;
        while (labels && *labels && !found) {
            size_t n = strcspn(labels, ":");
            bool blank = !n || (n == 1 && labels[0] == '_');
            found = want.len ? n == want.len && !memcmp(labels, want.ptr, n) : blank;
            labels += n + (labels[n] != 0);
        }
        if (!found) return !want.len && variadic;
    }
    return true;
}

/* The same for a declaration that the older table gave to a library type. */
static bool takes_labels(const TcContext *ctx, const TcMemberDef *m) {
    if (!m->is_from_sdk) return true;
    for (uint32_t i = 0; i < ctx->init_arg_count; ++i) {
        StrView want = ctx->init_args[i].label;
        bool found = false;
        for (uint32_t k = 0; k < m->param_count && !found; ++k)
            found = m->params[k].label.len ? sv_eq(m->params[k].label, want) || (!want.len && sv_eq_cstr(m->params[k].label, "_"))
                                           : !want.len;
        if (!found && (want.len || !m->param_count || !m->params[m->param_count - 1u].is_variadic)) return false;
    }
    return true;
}

/* A class has one superclass, so a long chain costs little. The bound ends chains that go in a circle. */
enum { MAX_SUPERCLASSES = 32 };

uint32_t tc_collect_members_rec(TcContext *ctx, uint32_t td_idx, StrView name,
                                bool want_static, bool want_instance,
                                TcMemberDef *out, uint32_t max_out, uint32_t depth) {
    if (td_idx == TC_NO_INDEX || td_idx >= ctx->typedef_count || depth > MAX_SUPERCLASSES) return 0;
    if (ctx->opts.image) {
        uint32_t tid = unwrap_alias_def(ctx, td_idx);
        return image_members(ctx, tid, name, tc_image_members(ctx, tid, name), want_static, want_instance, out, max_out);
    }
    uint32_t found = 0;
    bool is_init_lookup = sv_eq_cstr(name, "init");

    {
        TcTypeDef *td = &ctx->typedefs[td_idx];
        bool visible = false;
        for (uint32_t i = tc_next_member_named(td, name, 0); i != TC_NO_INDEX && !visible; i = tc_next_member_named(td, name, i + 1u))
            visible = !tc_hidden_member(ctx, &td->members[i]);
        for (uint32_t i = tc_next_member_named(td, name, 0); i != TC_NO_INDEX && found < max_out; i = tc_next_member_named(td, name, i + 1u)) {
            TcMemberDef *m = &td->members[i];
            if (is_skipped(ctx, m, visible)) continue;
            if (m->kind == TC_MEM_INIT) {
                if ((want_static || want_instance) && takes_labels(ctx, m) &&
                    !tc_member_list_has_init_sig(ctx, out, found, m)) {
                    out[found++] = *m;
                }
                continue;
            }
            if ((want_static && m->is_static) || (want_instance && !m->is_static)) {
                out[found++] = *m;
            }
        }
    }

    /* Check RSWK2 Swift members if this is an RSWK2-backed type */
    if (ctx->opts.sdk_v2 && found < max_out && ctx->typedefs[td_idx].sdk_v2_type_idx != TC_NO_INDEX) {
        char nbuf[128];
        if (name.len > 0 && name.len < sizeof(nbuf)) {
            memcpy(nbuf, name.ptr, name.len);
            nbuf[name.len] = '\0';
            size_t sc = 0;
            uint32_t sv2_idx = ctx->typedefs[td_idx].sdk_v2_type_idx;
            const SdkV2Member *sms = sdk_v2_find_member_in_type(ctx->opts.sdk_v2, sv2_idx, nbuf, &sc);
            TcType *owner_self = table_self(ctx, td_idx);
            for (size_t i = 0; i < sc && found < max_out; i++) {
                if (sms[i].kind == SDK_V2_MEMBER_TYPEALIAS) continue;
                bool is_stat = (sms[i].flags & (SDK_V2_MEM_FLAG_STATIC | SDK_V2_MEM_FLAG_CLASS_MEMBER)) != 0 ||
                               sms[i].kind == SDK_V2_MEMBER_CASE;
                if (sms[i].kind == SDK_V2_MEMBER_INIT) {
                    if (!has_labels(ctx, sdk_v2_str(ctx->opts.sdk_v2, sms[i].param_labels_off),
                                    sdk_v2_str(ctx->opts.sdk_v2, sms[i].param_types_off))) continue;
                    TcMemberDef md = tc_sdk_v2_member_to_def(ctx, &sms[i], td_idx, owner_self);
                    if (!tc_member_list_has_init_sig(ctx, out, found, &md)) out[found++] = md;
                } else if ((want_static && is_stat) || (want_instance && !is_stat)) {
                    out[found++] = tc_sdk_v2_member_to_def(ctx, &sms[i], td_idx, owner_self);
                }
            }
        }
    }

    /* Check RSWK2 ObjC class properties & selectors (walking superclass chain) */
    if (ctx->opts.sdk_v2 && ctx->typedefs[td_idx].sdk_v2_objc_idx != TC_NO_INDEX && found < max_out) {
        const SdkSwiftV2 *v2 = ctx->opts.sdk_v2;
        uint32_t oidx = ctx->typedefs[td_idx].sdk_v2_objc_idx;
        TcType *owner_self = tc_build_owner_self_type(ctx, &ctx->typedefs[td_idx], td_idx);
        const SdkV2ObjcClass *cls = (oidx < v2->hdr->nobjc_classes) ? &v2->objc_classes[oidx] : NULL;
        uint32_t odepth = 0;
        while (cls && odepth < 16u && found < max_out) {
            /* A class can have a property and methods of one base name. */
            bool methods = is_init_lookup || found == 0;
            if (!is_init_lookup) {
                size_t pc = 0;
                const SdkV2ObjcProp *ps = sdk_v2_objc_class_props(v2, cls, &pc);
                for (size_t i = 0; i < pc && found < max_out; i++) {
                    if (!sv_eq_cstr(name, tc_objc_prop_name(v2, &ps[i]))) continue;
                    bool is_stat = (ps[i].flags & SDK_V2_OBJC_PROP_CLASS) != 0;
                    if (!((want_static && is_stat) || (want_instance && !is_stat))) continue;
                    TcMemberDef md;
                    if (tc_objc_prop_to_def(ctx, &ps[i], td_idx, owner_self, &md)) {
                        md.name = name;
                        out[found++] = md;
                    }
                }
            }
            if (methods) {
                size_t sc = 0;
                const SdkV2ObjcSel *ss = sdk_v2_objc_class_sels(v2, cls, &sc);
                for (size_t i = 0; i < sc && found < max_out; i++) {
                    const char *sn = sdk_v2_str(v2, ss[i].name_off);
                    if (is_init_lookup) {
                        bool sel_is_init = (strcmp(sn, "init") == 0) ||
                                           (strncmp(sn, "initWith", 8) == 0 && sn[8] != '\0');
                        if (!sel_is_init) continue;
                    } else {
                        if (ss[i].flags & (SDK_V2_OBJC_SEL_GETTER | SDK_V2_OBJC_SEL_SETTER)) continue;
                        const char *colon = strchr(sn, ':');
                        StrView base_sn = colon ? sv_make(sn, (uint32_t)(colon - sn)) : sv_from_cstr(sn);
                        if (!sv_eq(base_sn, name)) continue;
                    }
                    bool is_stat = (ss[i].flags & SDK_V2_OBJC_SEL_CLASS) != 0;
                    if (!is_init_lookup && !((want_static && is_stat) || (want_instance && !is_stat))) continue;
                    if (is_init_lookup && is_stat) continue;
                    TcMemberDef md;
                    if (tc_objc_sel_to_def(ctx, &ss[i], td_idx, owner_self, &md)) {
                        if (!is_init_lookup || !tc_member_list_has_init_sig(ctx, out, found, &md)) {
                            out[found++] = md;
                        }
                    }
                }
            }
            if (!is_init_lookup && found > 0) break;
            cls = sdk_v2_objc_superclass(v2, cls);
            odepth++;
        }
    }

    /* Check RSWK1 SDK members if this is an RSWK1-backed type */
    if (ctx->opts.sdk && found < max_out && ctx->typedefs[td_idx].sdk_type_idx != TC_NO_INDEX) {
        char nbuf[128];
        if (name.len > 0 && name.len < sizeof(nbuf)) {
            memcpy(nbuf, name.ptr, name.len);
            nbuf[name.len] = '\0';
            size_t sc = 0;
            uint32_t s1_idx = ctx->typedefs[td_idx].sdk_type_idx;
            const SdkMember *sms = sdk_find_member_in_type(ctx->opts.sdk, s1_idx, nbuf, &sc);
            TcType *owner_self = tc_build_owner_self_type(ctx, &ctx->typedefs[td_idx], td_idx);
            for (size_t i = 0; i < sc && found < max_out; i++) {
                bool is_stat = (sms[i].flags & SDK_MEM_FLAG_STATIC) != 0 || sms[i].kind == SDK_MEMBER_CASE;
                if (sms[i].kind == SDK_MEMBER_INIT) {
                    TcMemberDef md = tc_sdk_member_to_def(ctx, &sms[i], &ctx->typedefs[td_idx], owner_self);
                    if (!tc_member_list_has_init_sig(ctx, out, found, &md)) out[found++] = md;
                } else if ((want_static && is_stat) || (want_instance && !is_stat)) {
                    out[found++] = tc_sdk_member_to_def(ctx, &sms[i], &ctx->typedefs[td_idx], owner_self);
                }
            }
        }
    }

    /* Inherited superclass members & designated initializers (classes) */
    if ((ctx->typedefs[td_idx].kind == TC_NOM_CLASS || (ctx->typedefs[td_idx].part_count && !is_init_lookup)) &&
        (found == 0 || (!is_init_lookup && only_functions(out, found)) || (is_init_lookup && inherits_initializers(&ctx->typedefs[td_idx])))) {
        /* For Swift classes: only inherit superclass inits if all new stored properties have defaults */
        bool can_inherit_init = true;
        if (is_init_lookup && !ctx->typedefs[td_idx].is_from_sdk && !ctx->typedefs[td_idx].has_explicit_init) {
            TcTypeDef *td = &ctx->typedefs[td_idx];
            for (uint32_t m = 0; m < td->member_count; m++) {
                TcMemberDef *fm = &td->members[m];
                if (fm->is_static || fm->is_computed) continue;
                /* An override adds no storage, and a wrapper can supply the value itself. */
                if (fm->ast_decl && ((fm->ast_decl->mods & MOD_OVERRIDE) || fm->ast_decl->attrs.count)) continue;
                if ((fm->kind == TC_MEM_VAR || fm->kind == TC_MEM_LET) && !fm->has_init_expr) {
                    TcType *ft = tc_resolve(ctx, fm->type);
                    if (ft && ft->kind != TC_TY_OPTIONAL) {
                        can_inherit_init = false;
                        break;
                    }
                }
            }
        }
        if (!is_init_lookup || can_inherit_init) {
            uint32_t icount = ctx->typedefs[td_idx].inherit_count, own = found;
            for (uint32_t i = 0; i < icount && found < max_out; i++) {
                StrView inh = ctx->typedefs[td_idx].inherits[i];
                uint32_t p_idx = tc_find_typedef_idx(ctx, inh);
                if (p_idx == TC_NO_INDEX) p_idx = tc_sdk_find_and_register_type(ctx, sv_empty(), inh);
                if (p_idx != TC_NO_INDEX && p_idx != td_idx && ctx->typedefs[p_idx].kind == TC_NOM_CLASS) {
                    TcMemberDef super_ms[TC_MAX_OVERLOAD_CANDS];
                    uint32_t sn = tc_collect_members_rec(ctx, p_idx, name, want_static, want_instance,
                                                         super_ms, TC_MAX_OVERLOAD_CANDS, depth + 1u);
                    for (uint32_t k = 0; k < sn && found < max_out; k++) {
                        if (is_init_lookup && super_ms[k].kind == TC_MEM_INIT) {
                            if (ctx->typedefs[td_idx].has_designated_init && super_ms[k].ast_decl &&
                                !(super_ms[k].ast_decl->mods & (MOD_CONVENIENCE | MOD_REQUIRED))) continue;
                            if (tc_member_list_has_init_sig(ctx, out, found, &super_ms[k])) continue;
                            /* Rewrite inherited init return type to the subclass self type */
                            super_ms[k].owner_type_idx = td_idx;
                            tc_inherit_signature(ctx, &super_ms[k], td_idx);
                        }
                        bool value = super_ms[k].kind == TC_MEM_VAR || super_ms[k].kind == TC_MEM_LET;
                        if (own && !is_init_lookup && !value &&
                            (super_ms[k].kind != TC_MEM_FUNC || overridden(ctx, td_idx, out, own, &super_ms[k]))) continue;
                        keep_dynamic_result(ctx, &super_ms[k]);
                        /* A method does not hide a property of its base name. Without a call the
                         * name means the property, so that comes first. */
                        if (own && value) memmove(out + 1, out, found * sizeof(*out));
                        out[own && value ? 0 : found] = super_ms[k];
                        ++found;
                    }
                    break; /* a second class in the list is an error in the source */
                }
            }
        }
    }
    if (!found && want_instance && max_out) found = wrapper_member(ctx, td_idx, name, false, out);
    if (!found && want_static && max_out) found = wrapper_member(ctx, td_idx, name, true, out);
    if ((ctx->typedefs[td_idx].inherit_count || ctx->typedefs[td_idx].conditional) && found < max_out)
        found = collect_protocol_members(ctx, td_idx, name, want_static, want_instance,
                                         out, found, max_out);
    if (ctx->extended_count && depth == 0 && found < max_out)
        found = extension_members(ctx, td_idx, name, want_static, want_instance, out, found, max_out);
    if (ctx->opts.sdk_v2 && found < max_out && depth == 0 && name.len < 128u && tc_sdk_may_declare(ctx, name)) {
        uint32_t list[128];
        uint32_t n = tc_table_closure(ctx, td_idx, list, 128u);
        /* What a protocol gives to a type under a condition holds under the same one. */
        const TcConditionalConformance *given[128];
        uint32_t always = n;
        for (TcConditionalConformance *c = ctx->typedefs[td_idx].ast_decl ? ctx->typedefs[td_idx].conditional : NULL;
             c && n < 128u; c = c->next) {
            uint32_t protocol = tc_find_typedef_idx(ctx, c->protocol);
            if (protocol == TC_NO_INDEX) protocol = tc_sdk_find_and_register_type(ctx, sv_empty(), c->protocol);
            if (protocol == TC_NO_INDEX) continue;
            uint32_t more[128], count = tc_table_closure(ctx, protocol, more, 128u);
            for (uint32_t i = 0; i < count && n < 128u; ++i) {
                bool known = false;
                for (uint32_t k = 0; k < n && !known; ++k) known = list[k] == more[i];
                if (known) continue;
                given[n] = c;
                list[n++] = more[i];
            }
        }
        uint32_t own = ctx->typedefs[td_idx].sdk_v2_type_idx, direct = found;
        uint32_t twin = n ? tc_table_index_of(ctx, td_idx) : TC_NO_INDEX;
        char text[128];
        memcpy(text, name.ptr, name.len);
        text[name.len] = '\0';
        const SdkSwiftV2 *v2 = ctx->opts.sdk_v2;
        TcType *self = n ? table_self(ctx, td_idx) : NULL;
        for (uint32_t i = 0; i < n && found < max_out; ++i) {
            if (list[i] == own) continue; /* already collected above */
            bool protocol = v2->types[list[i]].kind == SDK_V2_TYPE_PROTOCOL;
            /* A requirement restates what the type itself declares. */
            bool restated = protocol && direct && out[0].kind != TC_MEM_FUNC && out[0].kind != TC_MEM_INIT;
            size_t count = 0;
            const SdkV2Member *m = sdk_v2_find_member_in_type(v2, list[i], text, &count);
            for (size_t k = 0; k < count && found < max_out; ++k) {
                if (m[k].kind == SDK_V2_MEMBER_TYPEALIAS) continue;
                bool fixed = (m[k].flags & (SDK_V2_MEM_FLAG_STATIC | SDK_V2_MEM_FLAG_CLASS_MEMBER)) ||
                             m[k].kind == SDK_V2_MEMBER_CASE;
                bool init = m[k].kind == SDK_V2_MEMBER_INIT;
                if (restated && m[k].kind != SDK_V2_MEMBER_FUNC) continue;
                if (!init && !(fixed ? want_static : want_instance)) continue;
                if (init && !has_labels(ctx, sdk_v2_str(v2, m[k].param_labels_off),
                                        sdk_v2_str(v2, m[k].param_types_off))) continue;
                bool seen = false;
                TcMemberDef md = tc_sdk_v2_member_to_def(ctx, &m[k], td_idx, self);
                uint32_t twin_of = 0;
                for (uint32_t j = 0; j < found && !seen; ++j)
                    if ((seen = out[j].kind == md.kind && member_init_sig_eq(ctx, &out[j], &md))) twin_of = j;
                /* reversed() also makes an array, when one is asked for. */
                if (seen && md.kind == TC_MEM_FUNC && !md.gen_param_count && protocol && out[twin_of].ret_type &&
                    md.ret_type && !tc_type_same(ctx, out[twin_of].ret_type, md.ret_type)) {
                    seen = false;
                    md.is_disfavored = true;
                }
                /* Optional is a View only when its value is one. */
                md.unproven = protocol && ctx->typedefs[td_idx].gen_param_count && twin != TC_NO_INDEX &&
                              v2->types[list[i]].mod_idx != v2->types[twin].mod_idx;
                if (i >= always) md.conformance_where = given[i]->where;
                if (!seen) out[found++] = md;
            }
        }
    }
    return found;
}

/* All of them, however many there are. The list lives as long as the check of the expression. */
TcMemberDef *tc_all_members(TcContext *ctx, uint32_t tid, StrView name, bool want_static, bool want_instance,
                            uint32_t *count) {
    if (ctx->opts.image && tid < ctx->typedef_count) {
        tid = unwrap_alias_def(ctx, tid);
        const TcImageMembers *list = tc_image_members(ctx, tid, name);
        /* The list bounds the filtered result. An empty result may supply a
         * wrapper, and an incomplete list also needs its final marker. */
        uint32_t room = (list->count ? list->count : 1u) + list->unknown;
        TcMemberDef *all = TC_SCRATCH_N(ctx, TcMemberDef, room);
        *count = image_members(ctx, tid, name, list, want_static, want_instance, all, room);
        return all;
    }
    for (uint32_t room = TC_MAX_OVERLOAD_CANDS;; room *= 2u) {
        TcMemberDef *all = TC_SCRATCH_N(ctx, TcMemberDef, room);
        *count = tc_collect_members_rec(ctx, tid, name, want_static, want_instance, all, room, 0);
        if (*count < room) return all;
    }
}
