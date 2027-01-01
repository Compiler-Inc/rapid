#define _POSIX_C_SOURCE 200809L

#include "typecheck_image.h"

/* Type names, associated types and projections. */

static TcType *project_known(TcContext *ctx, TcType *base, StrView name);

/* Dependent members share the normal substitution machinery. Different
 * candidates have separate fresh variables even for the same declaration. */
TcType *tc_intern_projection(TcContext *ctx, TcType *base, StrView name) {
    uint32_t id = base->as.gen_param.id;
    TcProjection **bucket = &ctx->projections[id % 4096u];
    for (TcProjection *p = *bucket; p; p = p->next) {
        if (p->base_id == id && sv_eq(p->member, name)) return p->type;
    }
    StrView bn = base->as.gen_param.name;
    char *full = tc_arena_printf(&ctx->arena, "%.*s.%.*s", (int)bn.len, bn.ptr, (int)name.len, name.ptr);
    TcProjection *p = ARENA_ALLOC(&ctx->arena, TcProjection);
    p->base_id = id;
    p->base = base;
    p->member = arena_copy_sv(&ctx->arena, name);
    p->type = tc_mk_gen(ctx, sv_from_cstr(full), ctx->next_gen_id++);
    tc_place_member(ctx, p->type->as.gen_param.id, p, NULL);
    p->next = *bucket;
    *bucket = p;
    return p->type;
}

static TcAssociated *associated_from(TcAssociated *a, StrView name) {
    while (a && !sv_eq(a->decl->as.alias_decl.name.name, name)) a = a->next;
    return a;
}

TcAssociated *tc_lookup_associated(const TcTypeDef *td, StrView name) {
    return associated_from(td->associated, name);
}

/* The one that code here sees: several files can each give a type a private alias of one name. */
TcAssociated *tc_visible_associated(const TcContext *ctx, uint32_t tid, StrView name) {
    TcAssociated *a = tc_lookup_associated(&ctx->typedefs[tid], name);
    while (a && tc_hidden_associated(ctx, a, tid)) a = associated_from(a->next, name);
    return a;
}

/* Recover the type occupying an associated-type position in a witness.
 * The containing type must match before its arguments can be compared. */
TcType *tc_witness_argument(TcContext *ctx, TcType *pattern, TcType *actual, uint32_t id, unsigned depth) {
    if (!pattern || !actual || depth > 24u) return NULL;
    pattern = tc_unwrap_alias(ctx, tc_resolve(ctx, pattern));
    actual = tc_unwrap_alias(ctx, tc_resolve(ctx, actual));
    if (pattern->kind == TC_TY_GEN_PARAM)
        return pattern->as.gen_param.id == id ? actual : NULL;
    if (pattern->kind != actual->kind) return NULL;
    TcType *match;
    switch (pattern->kind) {
        case TC_TY_METATYPE:
        case TC_TY_OPTIONAL:
        case TC_TY_SET:
        case TC_TY_ARRAY:
            return tc_witness_argument(ctx, pattern->as.inner, actual->as.inner, id, depth + 1);
        case TC_TY_DICT:
            match = tc_witness_argument(ctx, pattern->as.dict.key, actual->as.dict.key, id, depth + 1);
            return match ? match : tc_witness_argument(ctx, pattern->as.dict.val, actual->as.dict.val, id, depth + 1);
        case TC_TY_TUPLE:
            if (pattern->as.tuple.count != actual->as.tuple.count) return NULL;
            for (uint32_t i = 0; i < pattern->as.tuple.count; ++i) {
                match = tc_witness_argument(ctx, pattern->as.tuple.elems[i].type,
                                         actual->as.tuple.elems[i].type, id, depth + 1);
                if (match) return match;
            }
            break;
        case TC_TY_NOMINAL:
            if (!sv_eq(pattern->as.nominal.name, actual->as.nominal.name) ||
                pattern->as.nominal.type_arg_count != actual->as.nominal.type_arg_count) return NULL;
            for (uint32_t i = 0; i < pattern->as.nominal.type_arg_count; ++i) {
                match = tc_witness_argument(ctx, pattern->as.nominal.type_args[i],
                                         actual->as.nominal.type_args[i], id, depth + 1);
                if (match) return match;
            }
            break;
        case TC_TY_FUNC:
            if (pattern->as.func.param_count != actual->as.func.param_count) return NULL;
            for (uint32_t i = 0; i < pattern->as.func.param_count; ++i) {
                match = tc_witness_argument(ctx, pattern->as.func.params[i].type,
                                         actual->as.func.params[i].type, id, depth + 1);
                if (match) return match;
            }
            return tc_witness_argument(ctx, pattern->as.func.ret, actual->as.func.ret, id, depth + 1);
        default: break;
    }
    return NULL;
}

/* Look through protocol refinements while keeping the declaring protocol
 * available for matching its requirements against concrete members. */
static TcAssociated *protocol_associated(TcContext *ctx, const TcTypeDef **owner,
                                         StrView name, unsigned depth) {
    uint32_t owner_tid = (uint32_t)(*owner - ctx->typedefs);
    if (ctx->opts.image && (*owner)->kind == TC_NOM_PROTOCOL) {
        TcAssociated *known = tc_image_associated(ctx, owner_tid, name);
        *owner = &ctx->typedefs[known ? known->owner : owner_tid];
        if (known) return known;
    }
    const TcTypeDef *td = *owner;
    if (depth > 8u || td->kind != TC_NOM_PROTOCOL) return NULL;
    TcAssociated *a = tc_lookup_associated(td, name);
    if (a) return a;
    for (uint32_t i = 0; i < td->inherit_count; ++i) {
        uint32_t parent = tc_find_typedef_idx(ctx, td->inherits[i]);
        if (parent == TC_NO_INDEX) continue;
        const TcTypeDef *base = &ctx->typedefs[parent];
        a = protocol_associated(ctx, &base, name, depth + 1);
        td = &ctx->typedefs[owner_tid];
        if (a) {
            *owner = base;
            return a;
        }
    }
    return NULL;
}

/* Whether a protocol that the type conforms to asks for this name. */
bool tc_requires_associated(TcContext *ctx, uint32_t tid, StrView name) {
    if (ctx->opts.image) return tc_image_requires(ctx, tid, name);
    const TcTypeDef *owner = &ctx->typedefs[tid];
    if (owner->kind == TC_NOM_PROTOCOL) return protocol_associated(ctx, &owner, name, 0) != NULL;
    for (uint32_t i = 0; i < ctx->typedefs[tid].inherit_count; ++i) {
        uint32_t parent = tc_find_typedef_idx(ctx, ctx->typedefs[tid].inherits[i]);
        if (parent == TC_NO_INDEX) continue;
        owner = &ctx->typedefs[parent];
        if (protocol_associated(ctx, &owner, name, 0)) return true;
    }
    return false;
}

/* `func read() throws(Failure)` is met by a method that throws(Dry), by one
 * that throws any error and by one that throws nothing, which means Never. */
static TcType *thrown_witness(TcContext *ctx, const TcMemberDef *req, const TcMemberDef *impl, StrView name) {
    const AstDecl *want = req->ast_decl, *have = impl->ast_decl;
    const AstType *error = want && want->kind == DECL_FUNC ? want->as.func_decl.throws_type : NULL;
    if (!error || error->kind != TYPE_NAMED || error->as.named.base || !sv_eq(error->as.named.name.name, name)) return NULL;
    if (!impl->is_throws) return tc_mk_prim(ctx, TC_PRIM_NEVER);
    if (!have || have->kind != DECL_FUNC) return NULL;
    if (!have->as.func_decl.throws_type) return tc_error_existential(ctx);
    /* A witness that says throws(Failure) too does not tell what Failure is. */
    for (const TcThrownWitness *w = ctx->thrown_witness; w; w = w->outer)
        if (w->decl == have) return NULL;
    TcThrownWitness here = {ctx->thrown_witness, have};
    ctx->thrown_witness = &here;
    bool silent = ctx->silent, failed = ctx->spec_had_error;
    ctx->silent = true; /* the declaration itself reports a wrong type */
    TcType *type = tc_resolve_ast_type(ctx, have->as.func_decl.throws_type);
    ctx->thrown_witness = here.outer;
    ctx->silent = silent;
    ctx->spec_had_error = failed;
    return type;
}

/* Explicit nested aliases take precedence over inferred witnesses and defaults. */

static TcType *associated_witness(TcContext *ctx, const TcTypeDef *td, StrView name) {
    TcAssociated *a = tc_lookup_associated(td, name);
    if (a) return a->type;
    TcType *fallback = NULL;
    for (uint32_t i = 0; i < td->inherit_count; ++i) {
        uint32_t index = tc_find_typedef_idx(ctx, td->inherits[i]);
        if (index == TC_NO_INDEX) continue;
        const TcTypeDef *proto = &ctx->typedefs[index];
        a = protocol_associated(ctx, &proto, name, 0);
        if (!a) continue;
        if (td->kind == TC_NOM_PROTOCOL) return a->type;
        if (a->default_type) fallback = a->default_type;
        if (a->decl->kind == DECL_TYPEALIAS) return a->type;
        for (uint32_t j = 0; j < proto->member_count; ++j) {
            const TcMemberDef *req = &proto->members[j];
            if (!a->type || a->type->kind != TC_TY_GEN_PARAM || req->is_protocol_default) continue;
            uint32_t id = a->type->as.gen_param.id;
            /* A default in an extension of the protocol comes last. */
            for (uint32_t k = 0; k < td->member_count + proto->member_count; ++k) {
                bool own = k < td->member_count;
                const TcMemberDef *impl = own ? &td->members[k] : &proto->members[k - td->member_count];
                if (!own && (!impl->is_protocol_default ||
                             (impl->extension_where && impl->extension_where->req_count))) continue;
                if (impl->is_static != req->is_static || !sv_eq(impl->name, req->name) ||
                    impl->param_count != req->param_count || !impl->ret_type) continue;
                if ((req->kind == TC_MEM_FUNC) != (impl->kind == TC_MEM_FUNC)) continue;
                bool matches = true;
                for (uint32_t l = 0; l < req->param_count; ++l) {
                    if (!sv_eq(req->params[l].label, impl->params[l].label)) matches = false;
                }
                if (!matches) continue;
                TcType *match = tc_witness_argument(ctx, req->ret_type, impl->ret_type, id, 0);
                for (uint32_t l = 0; !match && l < req->param_count; ++l)
                    match = tc_witness_argument(ctx, req->params[l].type, impl->params[l].type, id, 0);
                if (!match) match = thrown_witness(ctx, req, impl, name);
                if (match) return match;
            }
        }
    }
    return fallback;
}

static bool unconditional_member(const TcMemberDef *m) {
    return !m->not_known && !m->is_protocol_default && (!m->extension_where || !m->extension_where->req_count);
}

/* The positions of a collection have the type of its startIndex, and the
 * subscript for one position gives an element. */
static TcType *collection_witness(TcContext *ctx, const TcTypeDef *td, StrView name) {
    bool element = sv_eq_cstr(name, "Element");
    if (!element && !sv_eq_cstr(name, "Index")) return NULL;
    TcType *index = NULL, *end = NULL;
    for (uint32_t i = 0; i < td->member_count; ++i) {
        const TcMemberDef *m = &td->members[i];
        if (m->is_static || (m->kind != TC_MEM_VAR && m->kind != TC_MEM_LET)) continue;
        if (ctx->opts.image && !unconditional_member(m)) continue;
        if (!index && sv_eq_cstr(m->name, "startIndex")) index = m->ret_type;
        if (!end && sv_eq_cstr(m->name, "endIndex")) end = m->ret_type;
    }
    if (!index || (!ctx->opts.image && !element)) return index;
    if (ctx->opts.image && (!end || !tc_type_same(ctx, index, end) || tc_type_has_unknown(ctx, index, 0))) return NULL;
    TcType *value = NULL;
    for (uint32_t i = 0; i < td->member_count; ++i) {
        const TcMemberDef *m = &td->members[i];
        if (m->kind != TC_MEM_SUBSCRIPT || m->is_static || m->param_count != 1 || m->gen_param_count ||
            (m->params[0].label.len && !sv_eq_cstr(m->params[0].label, "_")) || !m->params[0].type ||
            !tc_type_same(ctx, m->params[0].type, index)) continue;
        if (!ctx->opts.image) return m->ret_type;
        if (!unconditional_member(m) || !m->ret_type ||
            tc_type_has_unknown(ctx, m->ret_type, 0) || (value && !tc_type_same(ctx, value, m->ret_type))) return NULL;
        value = m->ret_type;
    }
    if (!value) return NULL;
    return element ? value : index;
}

/* Infer the position and element together when a source collection
 * has several subscripts. Keep an inherited conformance on its owner. */
static bool adopts_collection(TcContext *ctx, uint32_t owner) {
    if (owner >= ctx->typedef_count) return false;
    const uint32_t *protocols;
    bool unknown;
    uint32_t n = tc_image_protocols(ctx, owner, &protocols, &unknown);
    for (uint32_t i = 0; i < n; ++i)
        if (protocols[i] < ctx->typedef_count && tc_image_id(ctx, protocols[i]) != SDK_NONE &&
            sv_eq_cstr(ctx->typedefs[protocols[i]].name, "Collection"))
            return true;
    return false;
}

TcType *tc_collection_member(TcContext *ctx, uint32_t owner, StrView name) {
    /* When reading signatures of this module, imported collections
     * already have their complete set of declared subscripts. */
    if (!ctx->opts.image || owner >= ctx->typedef_count ||
        (!ctx->members_entered && (!tc_is_imported(ctx->typedefs[owner].file) || ctx->reading)) ||
        (!sv_eq_cstr(name, "Element") && !sv_eq_cstr(name, "Index"))) return NULL;
    if (!ctx->typedefs[owner].ast_decl || ctx->typedefs[owner].kind == TC_NOM_PROTOCOL ||
        !adopts_collection(ctx, owner)) return NULL;
    if (ctx->typedefs[owner].kind == TC_NOM_CLASS) {
        TcType *super = tc_superclass(ctx, owner);
        if (super && (super->kind != TC_TY_NOMINAL || adopts_collection(ctx, super->as.nominal.type_def_idx))) return NULL;
    }
    const TcTypeDef type = ctx->typedefs[owner];
    return collection_witness(ctx, &type, name);
}

/* Some sequence wrappers carry a collection as their generic argument,
 * and zip carries two. A user sequence can supply Element directly or
 * through makeIterator()/Iterator and the return type of next(). */
static TcType *sequence_witness(TcContext *ctx, const TcTypeDef *td, TcType *base) {
    StrView element = sv_from_cstr("Element");
    if (td->is_builtin) {
        uint32_t n = base->as.nominal.type_arg_count;
        TcType **args = base->as.nominal.type_args;
        if (sv_eq_cstr(td->name, "Zip2Sequence") && n == 2) {
            TcType *a = tc_project_type(ctx, args[0], element);
            TcType *b = tc_project_type(ctx, args[1], element);
            if (!a || !b) return NULL;
            TcTupleElem pair[] = {{sv_empty(), a}, {sv_empty(), b}};
            return tc_mk_tuple(ctx, pair, 2);
        }
        if (n != 1) return NULL;
        if (sv_eq_cstr(td->name, "IndexingIterator") ||
            sv_eq_cstr(td->name, "ReversedCollection") || sv_eq_cstr(td->name, "Slice"))
            return tc_project_type(ctx, args[0], element);
        if (sv_eq_cstr(td->name, "EnumeratedSequence")) {
            TcType *item = tc_project_type(ctx, args[0], element);
            if (!item) return NULL;
            TcTupleElem pair[] = {{sv_from_cstr("offset"), tc_mk_int(ctx)},
                                  {sv_from_cstr("element"), item}};
            return tc_mk_tuple(ctx, pair, 2);
        }
        if (sv_eq_cstr(td->name, "Range") || sv_eq_cstr(td->name, "ClosedRange") ||
            sv_eq_cstr(td->name, "PartialRangeFrom") || tc_nominal_is_subtype_of(ctx, base->as.nominal.type_def_idx, sv_from_cstr("Sequence"), 0))
            return args[0];
        return NULL;
    }
    TcType *iterator = associated_witness(ctx, td, sv_from_cstr("Iterator"));
    for (uint32_t i = 0; i < td->member_count; ++i) {
        const TcMemberDef *m = &td->members[i];
        if (m->is_static || m->kind != TC_MEM_FUNC || m->param_count || !m->ret_type) continue;
        if (sv_eq_cstr(m->name, "makeIterator") || sv_eq_cstr(m->name, "makeAsyncIterator")) iterator = m->ret_type;
        if (sv_eq_cstr(m->name, "next") && m->ret_type->kind == TC_TY_OPTIONAL &&
            (tc_nominal_is_subtype_of(ctx, base->as.nominal.type_def_idx,
                                      sv_from_cstr("IteratorProtocol"), 0) ||
             tc_nominal_is_subtype_of(ctx, base->as.nominal.type_def_idx,
                                      sv_from_cstr("AsyncIteratorProtocol"), 0)))
            return m->ret_type->as.inner;
    }
    if (!iterator || (!tc_nominal_is_subtype_of(ctx, base->as.nominal.type_def_idx,
                                                sv_from_cstr("Sequence"), 0) &&
                      !tc_nominal_is_subtype_of(ctx, base->as.nominal.type_def_idx,
                                                sv_from_cstr("AsyncSequence"), 0))) return NULL;
    return tc_project_type(ctx, iterator, element);
}

/* `func distance(to: Self) -> Self.Stride` in the table and `func distance(to:
 * Mark) -> Int` in a type of this module say that its Stride is Int. The same
 * goes for `var rawValue: Self.RawValue` and `var rawValue: String`. */
static TcType *table_witness(TcContext *ctx, uint32_t tid, TcType *base, StrView name) {
    if (!ctx->typedefs[tid].ast_decl || ctx->typedefs[tid].kind == TC_NOM_PROTOCOL) return NULL;
    const SdkSwiftV2 *v2 = ctx->opts.sdk_v2;
    uint32_t list[64], n = tc_table_closure(ctx, tid, list, 64u);
    for (uint32_t i = 0; i < n; ++i) {
        const SdkV2Type *proto = &v2->types[list[i]];
        if (proto->kind != SDK_V2_TYPE_PROTOCOL) continue;
        for (uint32_t k = 0; k < proto->member_count; ++k) {
            const SdkV2Member *req = &v2->members[proto->member_start + k];
            StrView ret = sv_from_cstr(sdk_v2_str(v2, req->return_type_off));
            bool method = req->kind == SDK_V2_MEMBER_FUNC;
            if ((!method && req->kind != SDK_V2_MEMBER_VAR) || ret.len != name.len + 5u ||
                !sv_starts_with_cstr(ret, "Self.") || memcmp(ret.ptr + 5, name.ptr, name.len)) continue;
            StrView called = sv_from_cstr(sdk_v2_str(v2, req->name_off));
            const TcTypeDef *td = &ctx->typedefs[tid];
            for (uint32_t m = 0; m < td->member_count; ++m) {
                const TcMemberDef *own = &td->members[m];
                if ((own->kind == TC_MEM_FUNC) != method || own->gen_param_count || !own->ret_type ||
                    !sv_eq(own->name, called) || own->is_static != ((req->flags & SDK_V2_MEM_FLAG_STATIC) != 0)) continue;
                const char *labels = method ? sdk_v2_str(v2, req->param_labels_off) : "";
                bool same = true;
                for (uint32_t p = 0; same && p < own->param_count; ++p) {
                    StrView label = own->params[p].label.len ? own->params[p].label : sv_from_cstr("_");
                    same = !strncmp(labels, label.ptr, label.len) && labels[label.len] == ':';
                    if (same) labels += label.len + 1u;
                }
                if (!same || *labels) continue;
                TcSubst sub = {.self_type = base};
                tc_bind_type_args(ctx, &sub, base, tid);
                return tc_subst(ctx, own->ret_type, &sub, 0);
            }
        }
    }
    return NULL;
}

static bool table_primary(TcContext *ctx, uint32_t idx, StrView name);

/* The table lists associated types as aliases of the conforming type. A
 * library type without such an entry has an inferred witness that is not
 * recorded, so its projection is unknown and never missing. */
TcType *tc_project_type(TcContext *ctx, TcType *base, StrView name) {
    if (ctx->opts.image) return tc_image_project(ctx, base, name);
    TcType *ty = project_known(ctx, base, name);
    if (ty || !base || !ctx->opts.sdk_v2) return ty;
    base = tc_unwrap_alias(ctx, tc_resolve(ctx, base));
    if (base->kind == TC_TY_ERROR) return base;
    if (base->kind == TC_TY_VAR || base->kind == TC_TY_GEN_PARAM || name.len >= 128u) return NULL;
    uint32_t tid = tc_get_type_def_for_type(ctx, base);
    if (tid == TC_NO_INDEX) return NULL;
    /* In struct Map<Upstream, Output>: Publisher the parameter is the witness. */
    for (uint32_t i = 0; base->kind == TC_TY_NOMINAL && i < base->as.nominal.type_arg_count &&
                         i < ctx->typedefs[tid].gen_param_count; ++i)
        if (sv_eq(ctx->typedefs[tid].gen_params[i].name, name) && ctx->typedefs[tid].kind != TC_NOM_PROTOCOL &&
            table_primary(ctx, tid, name)) return base->as.nominal.type_args[i];
    uint32_t own = tc_table_index_of(ctx, tid), list[64], n = 0;
    if (own == TC_NO_INDEX) {
        ty = table_witness(ctx, tid, base, name);
        if (ty) return ty;
        /* A type of the source has the aliases that its library protocols declare. */
        if (!(n = tc_table_closure(ctx, tid, list, 64u))) return NULL;
    } else tc_table_entries(ctx, own, list, &n, 2u);
    char text[128];
    memcpy(text, name.ptr, name.len);
    text[name.len] = '\0';
    for (uint32_t i = 0; i < n; ++i) {
        size_t count = 0;
        const SdkV2Member *m = sdk_v2_find_member_in_type(ctx->opts.sdk_v2, list[i], text, &count);
        for (size_t k = 0; k < count; ++k) {
            if (m[k].kind != SDK_V2_MEMBER_TYPEALIAS) continue;
            const char *target = sdk_v2_str(ctx->opts.sdk_v2, m[k].return_type_off);
            if (!target[0] || ctx->sequence_depth >= 32u) continue;
            TcType *saved = ctx->sdk_self;
            ctx->sdk_self = base;
            ++ctx->sequence_depth;
            ty = tc_parse_sdk_type_sv(ctx, sv_from_cstr(target), ctx->typedefs[tid].gen_params,
                                      ctx->typedefs[tid].gen_param_count);
            --ctx->sequence_depth;
            ctx->sdk_self = saved;
            TcSubst sub = {.self_type = base};
            tc_bind_type_args(ctx, &sub, base, tid);
            return tc_subst(ctx, ty, &sub, 0);
        }
    }
    return tc_mk_error(ctx);
}

/* A typealias declared in a protocol that bounds the parameter. */
static TcType *bound_alias(TcContext *ctx, TcType *base, StrView name) {
    const AstType *bound = NULL, *parts[16];
    for (uint32_t i = ctx->active_gen_count; i && !bound; --i)
        if (ctx->active_gens[i - 1u].id == base->as.gen_param.id) bound = ctx->active_gens[i - 1u].constraint;
    uint32_t n = bound && ctx->sequence_depth < 32u ? tc_bound_parts(ctx, bound, parts, 0, 16u) : 0;
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t idx = parts[i]->kind == TYPE_NAMED ? tc_find_typedef_idx(ctx, parts[i]->as.named.name.name) : TC_NO_INDEX;
        if (idx == TC_NO_INDEX) continue;
        const TcTypeDef *td = &ctx->typedefs[idx];
        TcAssociated *a = protocol_associated(ctx, &td, name, 0);
        if (!a || a->decl->kind != DECL_TYPEALIAS || !a->type) continue;
        TcSubst sub = {.self_type = base};
        ++ctx->sequence_depth;
        TcType *type = tc_subst(ctx, a->type, &sub, 0);
        --ctx->sequence_depth;
        return type;
    }
    return NULL;
}

/* Whether a library protocol that `idx` refines has a primary associated type of this name. */
static bool table_primary(TcContext *ctx, uint32_t idx, StrView name) {
    uint32_t list[32], count = tc_table_closure(ctx, idx, list, 32u);
    for (uint32_t k = 0; k < count; ++k) {
        const char *gens = sdk_v2_str(ctx->opts.sdk_v2, ctx->opts.sdk_v2->types[list[k]].generic_params_off);
        for (const char *at = gens; *at; ++at)
            if ((at == gens || !isalnum((unsigned char)at[-1])) && !strncmp(at, name.ptr, name.len) &&
                !isalnum((unsigned char)at[name.len])) return true;
    }
    return false;
}

/* A library protocol without primary associated types that refines one with
 * them, as StringProtocol does Collection<Element>, has probably fixed them.
 * The table leaves out to what. */
static bool hides_member(TcContext *ctx, TcType *base, StrView name) {
    const AstType *bound = NULL, *parts[16];
    if (!ctx->opts.sdk_v2) return false;
    for (uint32_t i = ctx->active_gen_count; i && !bound; --i)
        if (ctx->active_gens[i - 1u].id == base->as.gen_param.id) bound = ctx->active_gens[i - 1u].constraint;
    for (uint32_t i = 0, n = bound ? tc_bound_parts(ctx, bound, parts, 0, 16u) : 0; i < n; ++i) {
        uint32_t idx = parts[i]->kind == TYPE_NAMED ? tc_find_typedef_idx(ctx, parts[i]->as.named.name.name) : TC_NO_INDEX;
        if (idx == TC_NO_INDEX || ctx->typedefs[idx].is_builtin || ctx->typedefs[idx].ast_decl ||
            ctx->typedefs[idx].kind != TC_NOM_PROTOCOL || ctx->typedefs[idx].gen_param_count) continue;
        if (table_primary(ctx, idx, name)) return true;
    }
    return false;
}

static TcType *project_known(TcContext *ctx, TcType *base, StrView name) {
    if (!base) return NULL;
    base = tc_unwrap_alias(ctx, tc_resolve(ctx, base));
    if (base->kind == TC_TY_GEN_PARAM) {
        /* A sequence and its iterator have the same elements. */
        uint32_t id = base->as.gen_param.id;
        const TcProjection *of = id < ctx->gen_slot_cap ? ctx->gen_slots[id].projection : NULL;
        if (of && sv_eq_cstr(name, "Element") &&
            ((sv_eq_cstr(of->member, "Iterator") && tc_gen_param_satisfies_proto(ctx, of->base, "Sequence")) ||
             (sv_eq_cstr(of->member, "AsyncIterator") && tc_gen_param_satisfies_proto(ctx, of->base, "AsyncSequence"))))
            return project_known(ctx, of->base, name);
        TcType *same = bound_alias(ctx, base, name);
        if (!same && hides_member(ctx, base, name)) return tc_mk_unknown(ctx);
        return tc_apply_body_eqs(ctx, same ? same : tc_intern_projection(ctx, base, name));
    }
    if (base->kind == TC_TY_METATYPE) base = tc_resolve(ctx, base->as.inner);
    if (sv_eq_cstr(name, "Element")) {
        if (base->kind == TC_TY_ARRAY || base->kind == TC_TY_SET) return base->as.inner;
        if (base->kind == TC_TY_PRIM &&
            (base->as.prim == TC_PRIM_STRING || base->as.prim == TC_PRIM_SUBSTRING))
            return tc_mk_prim(ctx, TC_PRIM_CHARACTER);
        if (base->kind == TC_TY_DICT) {
            TcTupleElem pair[] = {{sv_from_cstr("key"), base->as.dict.key},
                                  {sv_from_cstr("value"), base->as.dict.val}};
            return tc_mk_tuple(ctx, pair, 2);
        }
    }
    if (base->kind == TC_TY_ARRAY) {
        if (sv_eq_cstr(name, "Index")) return tc_mk_int(ctx);
        if (sv_eq_cstr(name, "SubSequence")) return tc_iteration_type(ctx, "ArraySlice", base->as.inner);
    }
    if (base->kind == TC_TY_PRIM &&
        (base->as.prim == TC_PRIM_STRING || base->as.prim == TC_PRIM_SUBSTRING)) {
        if (sv_eq_cstr(name, "SubSequence")) return tc_mk_prim(ctx, TC_PRIM_SUBSTRING);
        if (sv_eq_cstr(name, "Index")) {
            StrView index = sv_from_cstr("String.Index");
            return tc_mk_nominal(ctx, sv_from_cstr("Swift"), index, NULL, 0, tc_find_typedef_idx(ctx, index));
        }
    }
    if (base->kind == TC_TY_PRIM && tc_prim_is_numeric(base->as.prim)) {
        if (sv_eq_cstr(name, "Stride")) return tc_prim_is_int(base->as.prim) ? tc_mk_int(ctx) : base;
        if (sv_eq_cstr(name, "Magnitude") && tc_prim_is_float(base->as.prim)) return base;
    }
    if (base->kind == TC_TY_OPTIONAL && sv_eq_cstr(name, "Wrapped")) return base->as.inner;
    if (base->kind == TC_TY_DICT) {
        if (sv_eq_cstr(name, "Key")) return base->as.dict.key;
        if (sv_eq_cstr(name, "Value")) return base->as.dict.val;
    }
    if (base->kind != TC_TY_NOMINAL || base->as.nominal.type_def_idx >= ctx->typedef_count)
        return NULL;
    const TcTypeDef *td = &ctx->typedefs[base->as.nominal.type_def_idx];
    if (td->raw_type && sv_eq_cstr(name, "RawValue") &&
        !tc_visible_associated(ctx, base->as.nominal.type_def_idx, name)) return td->raw_type;
    if (td->ast_decl && td->kind != TC_NOM_PROTOCOL && !tc_lookup_associated(td, name)) {
        /* A nested struct of that name is the witness, whatever the members suggest. */
        TcNameRef nested = {.tid = tc_child_type(ctx, base->as.nominal.type_def_idx, name)};
        bool missing;
        if (nested.tid != TC_NO_INDEX) return tc_named_type(ctx, &nested, base, NULL, 0, &missing);
    }
    if (td->kind == TC_NOM_PROTOCOL && base->as.nominal.type_arg_count) {
        /* any Store<Int> says what Item is. */
        StrView names[TC_MAX_PRIMARY];
        uint32_t n = tc_protocol_primary(ctx, base->as.nominal.type_def_idx, base->as.nominal.type_arg_count, names);
        for (uint32_t i = 0; i < n; ++i) if (sv_eq(names[i], name)) return base->as.nominal.type_args[i];
        td = &ctx->typedefs[base->as.nominal.type_def_idx];
    }
    if (td->is_builtin && base->as.nominal.type_arg_count == 1) {
        TcType *arg = base->as.nominal.type_args[0];
        bool array = sv_eq_cstr(td->name, "ArraySlice") || sv_eq_cstr(td->name, "ContiguousArray");
        bool range = sv_eq_cstr(td->name, "Range") || sv_eq_cstr(td->name, "ClosedRange");
        if (sv_eq_cstr(name, "Index")) {
            if (array || sv_eq_cstr(td->name, "EmptyCollection") ||
                sv_eq_cstr(td->name, "CollectionOfOne") || sv_eq_cstr(td->name, "Repeated"))
                return tc_mk_int(ctx);
            if (range) return arg;
            if (sv_eq_cstr(td->name, "Slice")) return tc_project_type(ctx, arg, name);
        }
        if (sv_eq_cstr(name, "SubSequence")) {
            if (array) return tc_iteration_type(ctx, "ArraySlice", arg);
            if (sv_eq_cstr(td->name, "Slice") || sv_eq_cstr(td->name, "Range")) return base;
            if (tc_check_type_conforms(ctx, base, sv_from_cstr("Collection"), 0))
                return tc_iteration_type(ctx, "Slice", base);
        }
    }
    TcType *witness = associated_witness(ctx, td, name);
    /* A conditional requirement can infer its associated type from a
     * stored property or method only when this specialization conforms. */
    for (TcConditionalConformance *c = td->conditional; !witness && c; c = c->next) {
        uint32_t tid = base->as.nominal.type_def_idx;
        bool matches = tc_conditional_conformance(ctx, tid, base, c->protocol);
        td = &ctx->typedefs[tid];
        if (!matches) continue;
        TcTypeDef view = *td;
        view.inherits = &c->protocol;
        view.inherit_count = 1;
        witness = associated_witness(ctx, &view, name);
    }
    if (!witness && sv_eq_cstr(name, "Element") && ctx->sequence_depth < 32) {
        ++ctx->sequence_depth;
        witness = sequence_witness(ctx, td, base);
        --ctx->sequence_depth;
        td = &ctx->typedefs[base->as.nominal.type_def_idx];
        if (td->is_builtin) return witness;
    }
    if (!witness && td->ast_decl && td->kind != TC_NOM_PROTOCOL) witness = collection_witness(ctx, td, name);
    /* `class Factory<Made>: Making` chooses its parameter for the associated type of that name. */
    for (uint32_t i = 0; !witness && td->ast_decl && td->kind != TC_NOM_PROTOCOL && i < td->gen_param_count; ++i)
        if (sv_eq(td->gen_params[i].name, name) && !td->gen_params[i].is_pack &&
            tc_requires_associated(ctx, base->as.nominal.type_def_idx, name))
            witness = tc_mk_gen(ctx, td->gen_params[i].name, td->gen_params[i].id);
    td = &ctx->typedefs[base->as.nominal.type_def_idx];
    if (!witness || ctx->sequence_depth >= 32u) return witness;
    /* A default such as [Item] speaks about the other associated types. */
    TcSubst sub = {.self_type = td->kind == TC_NOM_PROTOCOL ? NULL : base};
    for (uint32_t i = 0; i < td->gen_param_count && i < base->as.nominal.type_arg_count; ++i) {
        tc_subst_add(&sub, td->gen_params[i].id, base->as.nominal.type_args[i]);
    }
    if (!sub.count && !sub.self_type) return witness;
    ++ctx->sequence_depth;
    witness = tc_subst(ctx, witness, &sub, 0);
    --ctx->sequence_depth;
    return witness;
}

/* When the arguments leave a projected type variable open, a concrete superclass
 * on the projection supplies the context for an otherwise unspecialized value. */
static bool bind_projected_class(TcContext *ctx, const TcSubst *sub, uint64_t pending, TcType *witness) {
    witness = tc_resolve(ctx, witness);
    if (witness->kind != TC_TY_VAR) return true;
    const TcTypeVar *variable = &ctx->tvars[witness->as.var.id];
    if (variable->lit_kind != TC_LIT_NONE || variable->open || variable->undecided || variable->awaited) return true;
    /* Several associated paths can lead to the same variable. Collect all their bounds
     * before choosing the most derived class, independent of projection order. */
    const AstType *parts[TC_MAX_SUBSTITUTIONS], *constraint = variable->constraint;
    uint32_t n = 0;
    for (uint32_t j = 0; j < sub->count; j++) {
        if (!(pending & (UINT64_C(1) << j))) continue;
        TcType *slot = sub->pairs[j].replacement;
        if (slot->kind != TC_TY_VAR || tc_resolve(ctx, slot) != witness) continue;
        n = tc_bound_parts(ctx, ctx->tvars[slot->as.var.id].constraint, parts, n, TC_MAX_SUBSTITUTIONS);
    }
    if (!n) return true;
    uint32_t count = tc_bound_parts(ctx, constraint, parts, n, TC_MAX_SUBSTITUTIONS);
    if (count == TC_MAX_SUBSTITUTIONS) return true;
    TcType *best = NULL;
    for (uint32_t i = 0; i < count; i++) {
        if (i == n && !best) return true;
        const AstType *part = parts[i];
        if (part->kind != TYPE_NAMED || part->as.named.base || part->as.named.generic_arg_count) return true;
        uint32_t tid = tc_bound_typedef(ctx, part);
        if (tid >= ctx->typedef_count || ctx->typedefs[tid].kind != TC_NOM_CLASS) continue;
        const TcTypeDef *type = &ctx->typedefs[tid];
        if (type->gen_param_count) return true;
        TcType *next = tc_mk_nominal(ctx, type->module, type->name, NULL, 0, tid);
        if (!best || tc_as_superclass(ctx, next, best->as.nominal.type_def_idx)) best = next;
        else if (!tc_as_superclass(ctx, best, tid)) return false;
    }
    if (!best) return true;
    for (uint32_t i = 0; i < count; i++) {
        if (!tc_check_type_conforms(ctx, best, parts[i]->as.named.name.name, 0)) return false;
    }
    return tc_unify(ctx, witness, best, NULL);
}

/* In Pair<A, ?>.Element == (A.Element, B.Element) the second projection
 * still names the declaration's B. Wait for that argument before binding
 * the whole witness, even when another tuple element is already known. */
static bool pending_witness(TcContext *ctx, TcType *base, TcType *witness) {
    if (base->kind != TC_TY_NOMINAL || base->as.nominal.type_def_idx >= ctx->typedef_count) return false;
    const TcTypeDef *td = &ctx->typedefs[base->as.nominal.type_def_idx];
    for (uint32_t i = 0; i < base->as.nominal.type_arg_count && i < td->gen_param_count; ++i) {
        TcType *arg = tc_resolve(ctx, base->as.nominal.type_args[i]);
        if (arg->kind == TC_TY_VAR && tc_names_param(ctx, witness, td->gen_params[i].id, 0)) return true;
    }
    return false;
}

bool tc_bind_projections(TcContext *ctx, TcSubst *sub, bool final) {
    uint64_t pending = 0;
    /* Newly appended projections may themselves be bases, as in
     * S.Element.Item. The substitution limit bounds this walk. */
    for (uint32_t i = 0; i < sub->count; ++i) {
        uint32_t id = sub->pairs[i].gen_id;
        for (TcProjection *p = ctx->projections[id % 4096u]; p; p = p->next) {
            if (p->base_id != id) continue;
            uint32_t pid = p->type->as.gen_param.id;
            uint32_t j = 0;
            while (j < sub->count && sub->pairs[j].gen_id != pid) ++j;
            if (j == sub->count) {
                /* In walk(s.body) of walk<S>(_ s: S), S becomes S.Body, whose
                 * Body has a Body again. Nothing asks for those far down. */
                if (i >= 32u || j >= 64u) continue;
                if (!sub->requested) sub->requested = ARENA_ALLOC(&ctx->arena, uint64_t);
                TcType *member = tc_mk_tvar(ctx, TC_LIT_NONE, false), *owner = tc_resolve(ctx, sub->pairs[i].replacement);
                ctx->tvars[member->as.var.id].open = owner->kind == TC_TY_VAR && ctx->tvars[owner->as.var.id].open;
                tc_subst_add(sub, pid, member);
            }
            TcType *base = tc_resolve(ctx, sub->pairs[i].replacement);
            /* "x" for a C is a String in the end, so C.Element is a Character. */
            if (final && ctx->opts.image && base->kind == TC_TY_VAR) base = tc_resolve(ctx, tc_literal_default(ctx, base));
            if (base->kind == TC_TY_VAR) continue;
            if (base->kind == TC_TY_ERROR) {
                if (!tc_unify(ctx, sub->pairs[j].replacement, base, NULL)) return false;
                continue;
            }
            bool opened = i < 64u && (sub->opened >> i & 1u);
            if (opened && j < 64u) sub->opened |= UINT64_C(1) << j;
            TcType *witness = opened ? tc_boxed_member(ctx, base, p->member) : tc_project_type(ctx, base, p->member);
            if (!witness || (ctx->opts.image && pending_witness(ctx, base, witness))) {
                /* A different member of the same generic owner may be the
                 * only one using this projection. Only reject an actual use. */
                if (final && sub->requested && (*sub->requested & (UINT64_C(1) << j))) return false;
                continue;
            }
            if (!tc_unify(ctx, sub->pairs[j].replacement, witness, NULL)) {
                if ((sub->equated >> j) & 1u) return false;
                TcType *slot = tc_resolve(ctx, sub->pairs[j].replacement);
                TcType *uw = tc_unwrap_alias(ctx, tc_resolve(ctx, witness));
                bool is_exist = uw && (uw->kind == TC_TY_ANY ||
                                       (uw->kind == TC_TY_NOMINAL && uw->as.nominal.type_def_idx < ctx->typedef_count &&
                                        ctx->typedefs[uw->as.nominal.type_def_idx].kind == TC_NOM_PROTOCOL));
                int32_t cost = 0;
                if (!(is_exist && slot->kind != TC_TY_VAR && tc_assignable(ctx, slot, witness, &cost)))
                    return false;
                /* An argument can be boxed as the witness. Same-type
                 * requirements must still see the actual associated type. */
                if (final) sub->pairs[j].replacement = witness;
            }
            if (final && ctx->opts.image && !opened && sub->requested && (*sub->requested & (UINT64_C(1) << j)) &&
                tc_resolve(ctx, witness)->kind == TC_TY_VAR) pending |= UINT64_C(1) << j;
        }
    }
    for (uint32_t j = 0; pending && j < sub->count; j++) {
        if ((pending & (UINT64_C(1) << j)) &&
            !bind_projected_class(ctx, sub, pending, sub->pairs[j].replacement)) return false;
    }
    return true;
}

static bool associated_bound(TcContext *ctx, TcType *witness, const AstType *bound) {
    if (!bound) return true;
    if (bound->kind == TYPE_COMPOSITION) {
        for (uint32_t i = 0; i < bound->as.comp.type_count; ++i) {
            if (!associated_bound(ctx, witness, bound->as.comp.types[i])) return false;
        }
        return true;
    }
    if (bound->kind != TYPE_NAMED) return true;
    if (tc_check_type_conforms(ctx, witness, bound->as.named.name.name, 0)) return true;
    if (ctx->opts.image && tc_excuses(ctx, tc_image_named_def(ctx, bound->as.named.name.name))) {
        ++ctx->missing_sendable;
        return true;
    }
    return false;
}

/* Resolve requirement paths on the conforming type. A path can begin with
 * Self or with an unqualified associated name, including an inferred one. */
static TcType *associated_subject(TcContext *ctx, TcType *ty, uint32_t proto,
                                  const AstType *at, uint32_t depth) {
    if (!at || depth > 24u) return NULL;
    if (at->kind == TYPE_SELF) return ty;
    if (at->kind == TYPE_NAMED) {
        const AstType *base = at->as.named.base;
        const AstType *root = at;
        while (root->kind == TYPE_NAMED && root->as.named.base) root = root->as.named.base;
        const TcTypeDef *declaring = &ctx->typedefs[proto];
        if (root->kind == TYPE_SELF ||
            (root->kind == TYPE_NAMED && !root->as.named.generic_arg_count &&
             (protocol_associated(ctx, &declaring, root->as.named.name.name, 0) ||
              table_primary(ctx, proto, root->as.named.name.name)))) {
            TcType *owner = base ? associated_subject(ctx, ty, proto, base, depth + 1u) : ty;
            return tc_project_type(ctx, owner, at->as.named.name.name);
        }
    }
    /* Resolve compound types such as [Item] in the protocol's lexical
     * context, then substitute the actual witnesses into them. */
    TcType *saved_self = ctx->cur_self_type;
    uint32_t saved_gens = ctx->active_gen_count;
    ctx->active_gen_count = 0;
    ctx->cur_self_type = tc_mk_nominal(ctx, ctx->typedefs[proto].module,
                                       ctx->typedefs[proto].name, NULL, 0, proto);
    TcType *type = tc_resolve_ast_type(ctx, at);
    ctx->active_gen_count = saved_gens;
    ctx->cur_self_type = saved_self;
    TcSubst sub = {.self_type = ty};
    return tc_subst(ctx, type, &sub, 0);
}

TcType *tc_requirement_subject(TcContext *ctx, TcType *ty, uint32_t proto, const AstType *at) {
    return associated_subject(ctx, ty, proto, at, 0);
}

static bool associated_requirements(TcContext *ctx, TcType *ty, uint32_t proto,
                                    const AstWhereClause *where) {
    for (uint32_t i = 0; i < where->req_count; ++i) {
        const AstGenericReq *req = &where->reqs[i];
        TcType *lhs = associated_subject(ctx, ty, proto, req->lhs, 0);
        if (!lhs) return false;
        /* What the table does not say is not known to be wrong. */
        if (lhs->kind == TC_TY_ERROR) continue;
        if (req->kind == REQ_CONFORM) {
            if (!associated_bound(ctx, lhs, req->rhs)) return false;
        } else {
            TcType *rhs = associated_subject(ctx, ty, proto, req->rhs, 0);
            if (!rhs || !tc_unify(ctx, lhs, rhs, NULL)) return false;
        }
    }
    return true;
}

bool tc_satisfy_associated_types(TcContext *ctx, TcType *ty, StrView protocol_name) {
    ty = tc_resolve(ctx, ty);
    /* Protocol Self is an abstract parameter. Its conformance was checked
     * by the caller, and its associated witnesses need not be concrete. */
    if (ty->kind == TC_TY_GEN_PARAM || tc_is_protocol_self(ctx, ty) ||
        ty->kind == TC_TY_VAR || ty->kind == TC_TY_ERROR || ty->opaque)
        return true;
    uint32_t idx = tc_find_typedef_idx(ctx, protocol_name);
    if (idx == TC_NO_INDEX || ctx->typedefs[idx].kind != TC_NOM_PROTOCOL) return true;
    if (ctx->opts.image) ty = tc_image_conformance_owner(ctx, ty, idx);
    for (TcAssociated *a = ctx->typedefs[idx].associated; a; a = a->next) {
        const AstDecl *d = a->decl;
        if (d->kind != DECL_ASSOCIATEDTYPE) continue;
        TcType *witness = tc_project_type(ctx, ty, d->as.alias_decl.name.name);
        if (!witness) return false;
        for (uint32_t i = 0; i < d->as.alias_decl.inherit_count; ++i) {
            if (!associated_bound(ctx, witness, d->as.alias_decl.inherits[i])) return false;
        }
        if (!associated_requirements(ctx, ty, idx, &d->as.alias_decl.where_clause)) return false;
    }
    const AstDecl *proto = ctx->typedefs[idx].ast_decl;
    return !proto || proto->kind != DECL_PROTOCOL ||
           associated_requirements(ctx, ty, idx, &proto->as.type_decl.where_clause);
}

/* The type written where a value follows, which can supply the generic
 * arguments that were left out: `let s: Set = [1]`, `x as? Array`. */
TcType *tc_resolve_open_type(TcContext *ctx, const AstType *at) {
    bool saved = ctx->open_type_args;
    ctx->open_type_args = true;
    TcType *ty = tc_resolve_ast_type(ctx, at);
    ctx->open_type_args = saved;
    return ty;
}

/* The number in [3 of T] or the parameter in [n of T]. */
static TcType *inline_array_count(TcContext *ctx, const AstExpr *e) {
    uint32_t id = 0;
    if (e->kind == EXPR_INT) return tc_mk_nominal(ctx, sv_empty(), e->as.lit, NULL, 0, TC_NO_INDEX);
    if (e->kind == EXPR_IDENT && tc_lookup_active_gen(ctx, e->as.ident.name, &id))
        return tc_mk_gen(ctx, e->as.ident.name, id);
    return tc_mk_unknown(ctx);
}

/* What the elements of a literal with `n` of them must be if it makes an InlineArray, else NULL. */
TcType *tc_inline_array_element(TcContext *ctx, TcType *want, uint32_t n, SrcLoc loc) {
    want = tc_unwrap_alias(ctx, tc_resolve(ctx, want));
    if (want->kind != TC_TY_NOMINAL || want->as.nominal.type_arg_count != 2 ||
        !sv_eq_cstr(want->as.nominal.name, "InlineArray") || want->as.nominal.type_def_idx >= ctx->typedef_count ||
        ctx->typedefs[want->as.nominal.type_def_idx].ast_decl) return NULL;
    TcType *count = tc_resolve(ctx, want->as.nominal.type_args[0]);
    StrView given = sv_from_cstr(tc_arena_printf(&ctx->arena, "%u", n));
    if (count->kind == TC_TY_VAR)
        (void)tc_unify(ctx, count, tc_mk_nominal(ctx, sv_empty(), given, NULL, 0, TC_NO_INDEX), NULL);
    else if (count->kind != TC_TY_ERROR && !(count->kind == TC_TY_NOMINAL && sv_eq(count->as.nominal.name, given)))
        tc_diag_emit(ctx, TC_DIAG_ERROR, loc, "expected '%s' elements in inline array literal, but got '%u'",
                     tc_ty_str(ctx, count), n);
    return want->as.nominal.type_args[1];
}

/* What the words in front of a function type say. */
typedef struct FuncWords {
    bool escaping, sendable, main_actor, isolated_any, caller_isolated;
    bool is_unknown;            /* one of them is not kept in TcType */
    uint8_t convention;
    TcType *actor;
} FuncWords;

static bool text_has(StrView text, const char *word) {
    const size_t n = strlen(word);
    for (size_t i = 0; i + n <= text.len; ++i)
        if (!memcmp(text.ptr + i, word, n)) return true;
    return false;
}

static void add_func_words(TcContext *ctx, FuncWords *w, AstAttrList attrs) {
    for (uint32_t i = 0; i < attrs.count; ++i) {
        const StrView args = attrs.items[i].raw_args;
        const StrView name = tc_attribute_name(ctx, &attrs.items[i]);
        if (sv_eq_cstr(name, "escaping")) w->escaping = true;
        else if (sv_eq_cstr(name, "Sendable")) w->sendable = true;
        else if (tc_names_main_actor(name)) w->main_actor = true;
        else if (sv_eq_cstr(name, "isolated")) w->isolated_any = true;
        else if (sv_eq_cstr(name, "convention"))
            w->convention = text_has(args, "block") ? TC_CONVENTION_BLOCK : text_has(args, "thin") ? TC_CONVENTION_THIN
                          : text_has(args, "swift") ? TC_CONVENTION_SWIFT : TC_CONVENTION_C;
        else if (!sv_eq_cstr(name, "autoclosure") && !sv_eq_cstr(name, "preconcurrency")) {
            TcType *actor = tc_global_actor(ctx, name);
            if (!actor) w->is_unknown = true;
            else if (!w->actor) w->actor = actor;
        }
    }
}

static void put_func_words(TcType *fn, const FuncWords *w) {
    fn->as.func.is_escaping |= w->escaping;
    fn->as.func.is_sendable |= w->sendable;
    fn->as.func.is_main_actor |= w->main_actor;
    fn->as.func.is_isolated_any |= w->isolated_any;
    fn->as.func.is_caller_isolated |= w->caller_isolated;
    fn->as.func.is_written &= !w->is_unknown;
    if (w->convention) fn->as.func.convention = w->convention;
    if (w->actor) fn->as.func.global_actor = w->actor;
}

/* The associated type of a protocol of the type around the name, as Storage in a type that takes the
 * default of that. NULL if no protocol asks for the name. */
static TcType *own_witness(TcContext *ctx, StrView name) {
    TcType *owner = ctx->opts.image && ctx->cur_self_type ? tc_resolve(ctx, ctx->cur_self_type) : NULL;
    if (owner && owner->kind == TC_TY_METATYPE) owner = tc_resolve(ctx, owner->as.inner);
    if (!owner || owner->kind != TC_TY_NOMINAL) return NULL;
    for (uint32_t tid = owner->as.nominal.type_def_idx, seen = 0; tid < ctx->typedef_count && seen < 32; seen++) {
        if (tc_image_requires(ctx, tid, name)) {
            TcType *target = seen ? tc_image_self(ctx, tid) : owner;
            TcType *witness = tc_project_type(ctx, target, name);
            return witness ? witness : tc_mk_unknown(ctx);
        }
        const TcTypeDef *td = &ctx->typedefs[tid];
        const uint32_t next = td->parent ? td->parent : td->lexical;
        if (!next) break;
        tid = next - 1u;
    }
    return NULL;
}

/* Resolve generic argument list, allowing `Pool<Req<Int>, Req.ID>` when `Req.ID` does not depend on `Req`'s type parameters. */
static TcType **resolve_generic_args(TcContext *ctx, const AstType *at) {
    uint32_t nga = at->as.named.generic_arg_count;
    if (!nga || !at->as.named.generic_args) return NULL;
    TcType **gargs = ARENA_ALLOC_N(&ctx->arena, TcType *, nga + 1u);
    for (uint32_t i = 0; i < nga; i++) {
        const AstType *ga = at->as.named.generic_args[i];
        gargs[i] = NULL;
        if (ga && ga->kind == TYPE_NAMED && ga->as.named.base &&
            ga->as.named.base->kind == TYPE_NAMED && !ga->as.named.base->as.named.generic_arg_count &&
            !ga->as.named.generic_arg_count) {
            TcNameRef bref;
            TcType *bowner = NULL;
            if (tc_lookup_written_type(ctx, ga->as.named.base, &bref, &bowner) &&
                bref.tid < ctx->typedef_count && ctx->typedefs[bref.tid].gen_param_count) {
                for (uint32_t j = 0; j < i; ++j) {
                    TcType *sib = gargs[j] ? tc_unwrap_alias(ctx, tc_resolve(ctx, gargs[j])) : NULL;
                    if (!sib || sib->kind != TC_TY_NOMINAL || sib->as.nominal.type_def_idx != bref.tid) continue;
                    TcType *m = tc_project_type(ctx, sib, ga->as.named.name.name);
                    TcType *un = tc_project_type(ctx, tc_build_owner_self_type(ctx, &ctx->typedefs[bref.tid], bref.tid),
                                                 ga->as.named.name.name);
                    if ((!m || !un) && ctx->typedefs[bref.tid].ast_decl) {
                        const AstDecl *bd = ctx->typedefs[bref.tid].ast_decl;
                        for (uint32_t k = 0; k < bd->as.type_decl.member_count; ++k) {
                            const AstDecl *mem = bd->as.type_decl.members[k];
                            if (!mem || mem->kind != DECL_TYPEALIAS || mem->as.alias_decl.generics.param_count ||
                                !mem->as.alias_decl.aliased_type ||
                                !sv_eq(mem->as.alias_decl.name.name, ga->as.named.name.name)) continue;
                            TcTypeScope bscope;
                            bool was_sil = ctx->silent, was_err = ctx->spec_had_error;
                            uint32_t was_file = ctx->cur_file;
                            ctx->silent = true;
                            ctx->spec_had_error = false;
                            ctx->cur_file = ctx->typedefs[bref.tid].file;
                            tc_enter_type(ctx, bref.tid, &bscope);
                            TcType *t = tc_resolve_ast_type(ctx, mem->as.alias_decl.aliased_type);
                            tc_leave_type(ctx, &bscope);
                            bool ok = !ctx->spec_had_error && t && t->kind != TC_TY_ERROR && !tc_names_a_param(ctx, t);
                            ctx->silent = was_sil;
                            ctx->spec_had_error = was_err;
                            ctx->cur_file = was_file;
                            if (ok) m = un = t;
                            break;
                        }
                    }
                    if (m && un && m->kind != TC_TY_ERROR && un->kind != TC_TY_ERROR &&
                        !tc_names_a_param(ctx, un) && tc_type_same(ctx, m, un)) {
                        gargs[i] = m;
                        break;
                    }
                }
                if (gargs[i]) continue;
            }
        }
        gargs[i] = tc_resolve_ast_type(ctx, ga);
    }
    return gargs;
}

TcType *tc_resolve_ast_type(TcContext *ctx, const AstType *at) {
    if (!at) return tc_mk_void(ctx);
    switch (at->kind) {
        case TYPE_ERROR:
            return tc_mk_error(ctx);
        case TYPE_ANY:
            return tc_mk_any(ctx);
        case TYPE_SELF: {
            /* A parameter can have this name too: func observe<Self>(_: (Self) -> Void). */
            const StrView name = sv_from_cstr("Self");
            uint32_t parameter = 0;
            if (ctx->opts.image && tc_lookup_active_gen(ctx, name, &parameter)) return tc_mk_gen(ctx, name, parameter);
            if (ctx->cur_self_type) {
                if (!ctx->typed_decl) tc_check_dynamic_self(ctx, at->loc);
                TcType *self = ctx->cur_self_type;
                if (self->kind == TC_TY_METATYPE) self = tc_resolve(ctx, self->as.inner);
                if (self->kind == TC_TY_NOMINAL && self->as.nominal.type_def_idx < ctx->typedef_count &&
                    ctx->typedefs[self->as.nominal.type_def_idx].kind == TC_NOM_PROTOCOL)
                    return tc_mk_nominal(ctx, sv_empty(), sv_from_cstr("Self"), NULL, 0,
                                         self->as.nominal.type_def_idx);
                return self;
            }
            return tc_mk_nominal(ctx, sv_empty(), name, NULL, 0, TC_NO_INDEX);
        }
        case TYPE_OPTIONAL:
            return tc_mk_opt(ctx, tc_resolve_ast_type(ctx, at->as.unary.inner));
        case TYPE_IUO:
            return tc_mk_iuo(ctx, tc_resolve_ast_type(ctx, at->as.unary.inner));
        case TYPE_ARRAY:
            return tc_mk_array(ctx, tc_resolve_ast_type(ctx, at->as.unary.inner));
        case TYPE_DICT: {
            TcType *kty = tc_resolve_ast_type(ctx, at->as.dict.key);
            tc_record_deferred_hashable(ctx, kty, at->loc, "dictionary key");
            return tc_mk_dict(ctx, kty, tc_resolve_ast_type(ctx, at->as.dict.value));
        }
        case TYPE_ATTRIBUTED: {
            FuncWords words = {0};
            const AstType *cur = at;
            for (; cur && cur->kind == TYPE_ATTRIBUTED; cur = cur->as.attributed.inner) {
                add_func_words(ctx, &words, cur->as.attributed.attrs);
                if (sv_eq_cstr(cur->as.attributed.specifier, "nonisolated")) words.caller_isolated = true;
            }
            TcType *inner = tc_resolve_ast_type(ctx, cur);
            TcType *fn_ty = inner;
            if (fn_ty && fn_ty->kind == TC_TY_OPTIONAL) {
                fn_ty = tc_resolve(ctx, fn_ty->as.inner);
            }
            if (!fn_ty || fn_ty->kind != TC_TY_FUNC) return inner;
            fn_ty = tc_own(ctx, fn_ty);                  /* other uses of an alias do not have these words */
            put_func_words(fn_ty, &words);
            if (inner->kind != TC_TY_OPTIONAL) return fn_ty;
            return inner->implicit_unwrap ? tc_mk_iuo(ctx, fn_ty) : tc_mk_opt(ctx, fn_ty);
        }
        case TYPE_METATYPE: {
            const AstType *base = at->as.metatype.base;
            TcType *inner = tc_resolve_ast_type(ctx, base);
            const bool of_meta = tc_unwrap_alias(ctx, tc_resolve(ctx, inner))->kind == TC_TY_METATYPE;
            const bool itself = at->as.metatype.is_protocol || base->kind == TYPE_EXISTENTIAL ||
                                (!of_meta && !tc_is_bare_protocol(ctx, base));
            return (itself ? tc_mk_meta_of : tc_mk_meta)(ctx, inner);
        }
        case TYPE_OPAQUE:
            for (uint32_t i = ctx->active_gen_count; i; --i)
                if (ctx->active_gens[i - 1u].written == at)
                    return tc_mk_gen(ctx, ctx->active_gens[i - 1u].name, ctx->active_gens[i - 1u].id);
            return tc_mk_opaque(ctx, tc_resolve_ast_type(ctx, at->as.unary.inner), at);
        case TYPE_EXISTENTIAL: {
            TcType *inner = tc_resolve_ast_type(ctx, at->as.unary.inner);
            if (inner->kind == TC_TY_NOMINAL) {
                inner = tc_own(ctx, inner);
                inner->exist |= TC_EXIST_EXPLICIT;
            }
            return inner;
        }
        case TYPE_COMPOSITION:
            if (at->as.comp.type_count == 1) return tc_resolve_ast_type(ctx, at->as.comp.types[0]);
            if (at->as.comp.type_count == 2) {
                for (unsigned i = 0; i < 2; ++i) {
                    const AstType *marker = at->as.comp.types[i];
                    if (!marker || marker->kind != TYPE_NAMED ||
                        !sv_eq_cstr(marker->as.named.name.name, "Sendable")) continue;
                    TcType *kp = tc_resolve_ast_type(ctx, at->as.comp.types[1 - i]);
                    if (tc_keypath_rank(ctx, kp) >= 0) {
                        TcType *qualified = tc_own(ctx, kp);
                        qualified->as.nominal.sendable_keypath = true;
                        return qualified;
                    }
                }
            }
            return tc_resolve_composition(ctx, at);
        case TYPE_TUPLE: {
            if (at->as.tuple.elem_count == 0) return tc_mk_void(ctx);
            if (at->as.tuple.elem_count == 1 && at->as.tuple.elems[0].label.len == 0) {
                TcType *only = tc_resolve_ast_type(ctx, at->as.tuple.elems[0].type);
                if (!tc_is_repeat(only)) return only;
                const TcTupleElem repeated = {.type = only};
                return tc_mk_tuple(ctx, &repeated, 1);
            }
            TcTupleElem *es = ARENA_ALLOC_N(&ctx->arena, TcTupleElem, at->as.tuple.elem_count);
            for (uint32_t i = 0; i < at->as.tuple.elem_count; i++) {
                es[i].label = arena_copy_sv(&ctx->arena, at->as.tuple.elems[i].label);
                es[i].type = tc_resolve_ast_type(ctx, at->as.tuple.elems[i].type);
            }
            return tc_mk_tuple(ctx, es, at->as.tuple.elem_count);
        }
        case TYPE_FUNC: {
            uint32_t np = at->as.func.param_count;
            TcType *thrown = at->as.func.throws_type ? tc_resolve_ast_type(ctx, at->as.func.throws_type) : NULL;
            /* The attributes of the function are around it: see TYPE_ATTRIBUTED. */
            TcFuncParam *ps = np > 0 ? ARENA_ALLOC_N(&ctx->arena, TcFuncParam, np) : NULL;
            for (uint32_t i = 0; i < np; i++) {
                memset(&ps[i], 0, sizeof(ps[i]));
                const AstType *pt = at->as.func.params[i];
                ps[i].is_inout = tc_written_inout(pt);
                ps[i].is_variadic = pt && pt->is_variadic;
                ps[i].type = tc_resolve_ast_type(ctx, pt);
                ps[i].facts = tc_param_facts(ctx, pt, ps[i].type, ps[i].is_variadic);
            }
            TcType *ft = tc_mk_func(ctx, ps, np, tc_resolve_ast_type(ctx, at->as.func.ret_type),
                                    at->as.func.is_throws, at->as.func.is_async);
            tc_function_facts(at, ft);
            ft->as.func.is_written = true;
            for (uint32_t i = 0; i < np; i++) ft->as.func.is_written &= !(at->as.func.params[i] && at->as.func.params[i]->is_variadic);
            if (thrown) tc_set_thrown(ctx, ft, thrown);
            return ft;
        }
        case TYPE_NAMED: {
            StrView name = at->as.named.name.name;
            uint32_t nga = at->as.named.generic_arg_count;
            if (at->as.named.of_property) {
                const TcTypeDef *around = ctx->cur_owner_idx < ctx->typedef_count ? &ctx->typedefs[ctx->cur_owner_idx] : NULL;
                for (uint32_t i = 0; around && i < around->member_count; ++i) {
                    const TcMemberDef *m = &around->members[i];
                    if ((m->kind == TC_MEM_VAR || m->kind == TC_MEM_LET) && !m->is_static && sv_eq(m->name, name)) return m->type;
                }
                return tc_mk_unknown(ctx);
            }
            /* `_` asks for the type that the value around it needs. */
            if (sv_eq_cstr(name, "_") && !nga && !at->as.named.base) {
                if (ctx->open_type_args) return tc_mk_tvar(ctx, TC_LIT_NONE, false);
                tc_diag_emit(ctx, TC_DIAG_ERROR, at->loc, "type placeholder not allowed here");
                return tc_mk_error(ctx);
            }
            /* An integer generic argument, as in InlineArray<3, Int>. */
            if (name.len && (isdigit((unsigned char)name.ptr[0]) || name.ptr[0] == '-'))
                return tc_mk_nominal(ctx, sv_empty(), name, NULL, 0, TC_NO_INDEX);
            TcType *library = tc_image_named_type(ctx, at);
            if (library) return library;

            /* Qualified type A.B -> try SDK lookup or nested */
            StrView mod_hint = sv_empty();
            if (at->as.named.base && at->as.named.base->kind == TYPE_NAMED) {
                mod_hint = at->as.named.base->as.named.name.name;
            }

            if (!nga && at->as.named.base) {
                const AstType *root = at->as.named.base;
                while (root->kind == TYPE_NAMED && root->as.named.base) root = root->as.named.base;
                uint32_t gid = 0;
                bool project = root->kind == TYPE_SELF || root->kind == TYPE_ARRAY ||
                               root->kind == TYPE_DICT || root->kind == TYPE_OPTIONAL;
                /* The members of a pack are as unknown as the pack. */
                if (root->kind == TYPE_PACK_ELEMENT || root->kind == TYPE_PACK_EXPANSION) return tc_mk_unknown(ctx);
                if (root->kind == TYPE_NAMED) {
                    StrView rn = root->as.named.name.name;
                    TcNameRef found;
                    uint32_t td = tc_lookup_type(ctx, rn, &found) ? found.tid : TC_NO_INDEX;
                    /* In a protocol the name before the dot can be an associated type. */
                    bool dependent = found.alias && tc_resolve(ctx, found.alias)->kind == TC_TY_GEN_PARAM;
                    bool fixed = td != TC_NO_INDEX && !root->as.named.generic_arg_count && tc_alias_fixes_owner(ctx, td, name);
                    project = tc_lookup_active_gen(ctx, rn, &gid) || root->as.named.generic_arg_count || dependent ||
                              ((sv_eq_cstr(rn, "String") || sv_eq_cstr(rn, "Substring")) &&
                               (sv_eq_cstr(name, "Index") || sv_eq_cstr(name, "Element") ||
                                sv_eq_cstr(name, "SubSequence"))) ||
                              (td != TC_NO_INDEX && !fixed && (ctx->opts.image ? tc_image_requires(ctx, td, name)
                                                               : associated_witness(ctx, &ctx->typedefs[td], name) != NULL));
                }
                if (project) {
                    TcType *base = tc_resolve_ast_type(ctx, at->as.named.base);
                    if (ctx->opts.image && base && base->kind == TC_TY_NOMINAL) {
                        const TcImageAnswer applies = tc_image_alias_applies(ctx, base, base->as.nominal.type_def_idx, name);
                        if (applies == TC_IMAGE_UNKNOWN) return tc_mk_unknown(ctx);
                        if (applies == TC_IMAGE_NO) {
                            tc_diag_emit(ctx, TC_DIAG_ERROR, at->loc, "type '%s' does not meet the requirements for member type '%.*s'",
                                         tc_ty_str(ctx, base), (int)name.len, name.ptr);
                            return tc_mk_error(ctx);
                        }
                    }
                    TcType *member = tc_project_type(ctx, base, name);
                    if (member && tc_resolve(ctx, member)->kind != TC_TY_ERROR) return member;
                    TcNameRef inner;
                    TcType *owner;
                    bool missing;
                    if (tc_lookup_written_type(ctx, at, &inner, &owner))
                        return tc_named_type(ctx, &inner, owner, NULL, 0, &missing);
                    if (member) return member;
                    TcType *wide = at->as.named.base->kind == TYPE_SELF ? tc_wide_self(ctx) : NULL;
                    if (wide) base = wide;
                    if (wide && (member = tc_project_type(ctx, wide, name))) return member;
                    /* An opaque result can stand for an associated type. */
                    uint32_t of = tc_get_type_def_for_type(ctx, base);
                    if (of != TC_NO_INDEX && tc_requires_associated(ctx, of, name)) return tc_mk_unknown(ctx);
                    tc_diag_emit(ctx, TC_DIAG_ERROR, at->loc, "type '%s' has no nested type '%.*s'",
                                 tc_ty_str(ctx, base), (int)name.len, name.ptr);
                    return tc_mk_error(ctx);
                }
            }

            TcType **resolved_gargs = NULL;
            if (nga && ctx->opts.image && at->as.named.base) {
                const AstType *root = at->as.named.base;
                while (root->kind == TYPE_NAMED && root->as.named.base) root = root->as.named.base;
                uint32_t gid = 0;
                if (root->kind == TYPE_SELF ||
                    (root->kind == TYPE_NAMED && tc_lookup_active_gen(ctx, root->as.named.name.name, &gid))) {
                    TcType *base = tc_resolve_ast_type(ctx, at->as.named.base);
                    resolved_gargs = resolve_generic_args(ctx, at);
                    TcType *member = tc_image_project_args(ctx, base, name, resolved_gargs, nga);
                    if (member && tc_resolve(ctx, member)->kind != TC_TY_ERROR) return member;
                }
            }

            if (nga && ctx->opts.image && !at->as.named.base && ctx->cur_self_type) {
                TcType *self = tc_resolve(ctx, ctx->cur_self_type);
                if (self->kind == TC_TY_METATYPE) self = tc_resolve(ctx, self->as.inner);
                if (self->kind == TC_TY_NOMINAL && self->as.nominal.type_def_idx < ctx->typedef_count) {
                    TcType *base = ctx->typedefs[self->as.nominal.type_def_idx].kind == TC_NOM_PROTOCOL
                                       ? tc_image_self(ctx, self->as.nominal.type_def_idx)
                                       : self;
                    resolved_gargs = resolve_generic_args(ctx, at);
                    TcType *member = tc_image_project_args(ctx, base, name, resolved_gargs, nga);
                    if (member && tc_resolve(ctx, member)->kind != TC_TY_ERROR) return member;
                }
            }

            if (nga == 0 && !at->as.named.base) {
                uint32_t gid = 0;
                const bool is_gen = tc_lookup_active_gen(ctx, name, &gid);
                if (ctx->cur_self_type) {
                    TcType *owner = tc_resolve(ctx, ctx->cur_self_type);
                    if (owner->kind == TC_TY_METATYPE) owner = tc_resolve(ctx, owner->as.inner);
                    if (owner->kind == TC_TY_NOMINAL && owner->as.nominal.type_def_idx < ctx->typedef_count) {
                        const uint32_t owner_tid = owner->as.nominal.type_def_idx;
                        const TcTypeDef *td = &ctx->typedefs[owner_tid];
                        const bool is_proto = td->kind == TC_NOM_PROTOCOL;
                        TcAssociated *a = is_proto
                            ? protocol_associated(ctx, &td, name, 0)
                            : tc_visible_associated(ctx, owner_tid, name);
                        /* An explicit typealias on the current nominal type shadows
                         * a generic parameter inherited from an enclosing type. */
                        bool shadows_outer = false;
                        if (is_gen && !is_proto && a && a->type && a->decl->kind == DECL_TYPEALIAS) {
                            for (uint32_t i = 0; i < td->outer_gens; ++i) {
                                if (td->gen_params[i].id == gid) { shadows_outer = true; break; }
                            }
                        }
                        if ((!is_gen || shadows_outer) && a && a->type) {
                            if (ctx->opts.image && is_proto) {
                                TcType *settled = tc_image_project(ctx, tc_image_self(ctx, owner_tid), name);
                                if (settled && settled->kind != TC_TY_ERROR) return settled;
                            }
                            /* A cached nested alias predates any stronger bounds in this extension.
                             * Resolve its projections with the same receiver as a qualified name. */
                            if (ctx->opts.image && !is_proto && td->gen_param_count && !a->type->closed &&
                                a->decl->kind == DECL_TYPEALIAS) {
                                const TcNameRef ref = {.tid = TC_NO_INDEX, .alias = a->type, .decl = a->decl};
                                bool missing;
                                return tc_named_type(ctx, &ref, owner, NULL, 0, &missing);
                            }
                            return a->type;
                        }
                        /* `where Self: Q`: what Q has is as near as what the protocol has. */
                        if (!is_gen) {
                            TcType *wide = td->kind == TC_NOM_PROTOCOL ? tc_wide_self(ctx) : NULL;
                            TcType *member = wide ? tc_project_type(ctx, wide, name) : NULL;
                            if (member && tc_resolve(ctx, member)->kind != TC_TY_ERROR) return member;
                        }
                    }
                }
                if (is_gen) {
                    return tc_mk_gen(ctx, name, gid);
                }
                if (sv_eq_cstr(name, "Self") && ctx->cur_self_type) {
                    if (!ctx->typed_decl) tc_check_dynamic_self(ctx, at->loc);
                    TcType *self = ctx->cur_self_type;
                    if (self->kind == TC_TY_METATYPE) self = tc_resolve(ctx, self->as.inner);
                    if (self->kind == TC_TY_NOMINAL && self->as.nominal.type_def_idx < ctx->typedef_count &&
                        ctx->typedefs[self->as.nominal.type_def_idx].kind == TC_NOM_PROTOCOL)
                        return tc_mk_nominal(ctx, sv_empty(), sv_from_cstr("Self"), NULL, 0,
                                             self->as.nominal.type_def_idx);
                    return self;
                }
                if (sv_eq_cstr(name, "Any")) return tc_mk_any(ctx);
                if (sv_eq_cstr(name, "AnyObject")) return tc_mk_any_object(ctx);
                TcPrimKind pk;
                if (tc_lookup_prim_kind(name, &pk) && !tc_source_declares_type(ctx, name)) {
                    return tc_mk_prim(ctx, pk);
                }
            }
            /* Wave-21D: qualified Unicode.Scalar / Swift.Int8 etc. */
            if (nga == 0 && mod_hint.len > 0) {
                if (sv_eq_cstr(mod_hint, "Swift")) {
                    TcPrimKind pk;
                    if (tc_lookup_prim_kind(name, &pk)) return tc_mk_prim(ctx, pk);
                }
                if (!ctx->opts.image && sv_eq_cstr(mod_hint, "Unicode") && sv_eq_cstr(name, "Scalar")) {
                    uint32_t uid = tc_find_typedef_idx(ctx, sv_from_cstr("UnicodeScalar"));
                    if (uid == TC_NO_INDEX) {
                        uid = tc_add_typedef(ctx, sv_from_cstr("Swift"), sv_from_cstr("UnicodeScalar"), TC_NOM_STRUCT);
                        ctx->typedefs[uid].is_builtin = true;
                    }
                    return tc_mk_nominal(ctx, sv_from_cstr("Swift"), sv_from_cstr("Unicode.Scalar"), NULL, 0, uid);
                }
            }

            TcType **gargs = resolved_gargs ? resolved_gargs : resolve_generic_args(ctx, at);

            TcNameRef found;
            TcType *owner = NULL;
            if (tc_lookup_written_type(ctx, at, &found, &owner)) {
                bool missing = false;
                if (nga && found.tid < ctx->typedef_count && ctx->typedefs[found.tid].generics_unknown)
                    return tc_mk_unknown(ctx);
                TcType *named = tc_named_type(ctx, &found, owner, gargs, nga, &missing);
                if (missing) {
                    const TcTypeDef *td = &ctx->typedefs[found.tid];
                    tc_diag_emit(ctx, TC_DIAG_ERROR, at->loc,
                                 "generic type '%.*s' specialized with %u argument(s), expected %u",
                                 (int)name.len, name.ptr, nga, td->gen_param_count - td->outer_gens);
                    return tc_mk_error(ctx);
                }
                if (nga && named->kind == TC_TY_SET)
                    tc_record_deferred_hashable(ctx, named->as.inner, at->loc, "set element");
                if (nga && named->kind == TC_TY_DICT)
                    tc_record_deferred_hashable(ctx, named->as.dict.key, at->loc, "dictionary key");
                return named;
            }

            if (tc_name_may_be_imported(ctx, name)) return tc_mk_unknown(ctx);
            /* A header can put a type into one of its own, as with NS_SWIFT_NAME(Font.Design). */
            if (at->as.named.base) {
                TcType *around = tc_unwrap_alias(ctx, tc_resolve(ctx, tc_resolve_ast_type(ctx, at->as.named.base)));
                uint32_t outer = around->kind == TC_TY_NOMINAL ? around->as.nominal.type_def_idx : TC_NO_INDEX;
                if (outer < ctx->typedef_count && (ctx->typedefs[outer].sdk_v2_objc_idx != TC_NO_INDEX ||
                    ctx->typedefs[outer].sdk_v2_is_c_struct || ctx->typedefs[outer].only_extended)) return tc_mk_unknown(ctx);
            }
            TcType *witness = nga || at->as.named.base ? NULL : own_witness(ctx, name);
            if (witness) return witness;
            /* Unknown type name */
            tc_diag_emit(ctx, TC_DIAG_ERROR, at->loc,
                         "cannot find type '%.*s' in scope", (int)name.len, name.ptr);
            return tc_mk_error(ctx);
        }
        case TYPE_SUPPRESSED:
            return ctx->opts.image ? tc_resolve_composition(ctx, at) : tc_mk_any(ctx);
        case TYPE_INLINE_ARRAY: {
            TcType *args[2] = {inline_array_count(ctx, at->as.inline_array.count_expr),
                               tc_resolve_ast_type(ctx, at->as.inline_array.elem_type)};
            return tc_image_swift_type(ctx, "InlineArray", args, 2);
        }
        case TYPE_PACK_EXPANSION: {
            TcType *pattern = ctx->opts.image ? tc_resolve_ast_type(ctx, at->as.unary.inner) : tc_mk_unknown(ctx);
            return pattern->kind == TC_TY_ERROR ? pattern : tc_mk_repeat(ctx, pattern);
        }
        case TYPE_PACK_ELEMENT:
            return ctx->opts.image ? tc_resolve_ast_type(ctx, at->as.unary.inner) : tc_mk_unknown(ctx);
        default:
            return tc_mk_unknown(ctx);
    }
}
