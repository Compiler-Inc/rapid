#define _POSIX_C_SOURCE 200809L

#include "typecheck_internal.h"

/* Members and types from .rapidmod files. */

static StrView rmod_short_name(StrView name) {
    for (uint32_t i = name.len; i > 0; --i)
        if (name.ptr[i - 1] == '.') return sv_make(name.ptr + i, name.len - i);
    return name;
}

static void rmod_parse_conformances(TcContext *ctx, TcTypeDef *td, const char *csv) {
    if (!csv || !csv[0]) return;
    StrView tmp[32];
    uint32_t count = td->inherit_count;
    for (uint32_t i = 0; i < count && i < 32u; i++) tmp[i] = td->inherits[i];
    const char *p = csv;
    while (*p && count < 32u) {
        while (*p == ' ' || *p == '\t' || *p == ',') p++;
        if (!*p) break;
        const char *s = p;
        while (*p && *p != ',') p++;
        StrView item = rmod_short_name(tc_sv_trim(sv_make(s, (uint32_t)(p - s))));
        if (item.len == 0) continue;
        bool dup = false;
        for (uint32_t k = 0; k < count; k++) {
            if (sv_eq(tmp[k], item)) { dup = true; break; }
        }
        if (!dup) tmp[count++] = arena_copy_sv(&ctx->arena, item);
    }
    if (count > td->inherit_count) {
        td->inherits = ARENA_ALLOC_N(&ctx->arena, StrView, count);
        memcpy(td->inherits, tmp, sizeof(StrView) * count);
        td->inherit_count = count;
        ctx->type_epoch++;
    }
}

static void rmod_split_member_name(const char *full, StrView *out_owner_mod,
                                   StrView *out_owner_name, StrView *out_member_name) {
    *out_owner_mod = sv_empty();
    *out_owner_name = sv_empty();
    *out_member_name = sv_from_cstr(full);
    if (!full) return;
    const char *last_dot = strrchr(full, '.');
    if (!last_dot || last_dot == full || last_dot[1] == '\0') return;
    StrView owner_path = sv_make(full, (uint32_t)(last_dot - full));
    *out_member_name = sv_from_cstr(last_dot + 1);
    const char *prev_dot = NULL;
    for (uint32_t i = 0; i < owner_path.len; i++) {
        if (owner_path.ptr[i] == '.') prev_dot = owner_path.ptr + i;
    }
    if (prev_dot && prev_dot > owner_path.ptr && (uint32_t)(prev_dot - owner_path.ptr + 1) < owner_path.len) {
        *out_owner_mod = sv_make(owner_path.ptr, (uint32_t)(prev_dot - owner_path.ptr));
        *out_owner_name = sv_make(prev_dot + 1, (uint32_t)((owner_path.ptr + owner_path.len) - (prev_dot + 1)));
    } else {
        *out_owner_name = owner_path;
    }
}

void tc_rmod_synthesize_case_iterable(TcContext *ctx, uint32_t tid) {
    TcTypeDef *td = &ctx->typedefs[tid];
    if (td->kind != TC_NOM_ENUM || td->is_builtin || td->is_from_sdk) return;
    if (!tc_td_declares_protocol(td, sv_from_cstr("CaseIterable"))) return;
    if (tc_td_has_member_named(td, "allCases", true, TC_MEM_VAR) ||
        tc_td_has_member_named(td, "allCases", true, TC_MEM_LET)) return;
    if (tc_td_enum_has_payload_case(td)) return;
    TcType *self_ty = tc_mk_nominal(ctx, td->module, td->name, NULL, 0, tid);
    TcMemberDef ac = tc_make_builtin_prop(ctx, "allCases", tc_mk_array(ctx, self_ty), false);
    ac.is_static = true;
    ac.is_from_rmod = td->is_from_rmod;
    tc_typedef_add_member(ctx, td, ac);
}

/* Resolve explicit qualifiers exactly. An unqualified member prefers the
 * module that declares it and may extend a type from a dependency. */
static uint32_t rmod_owner(TcContext *ctx, StrView home, StrView module, StrView name) {
    uint32_t tid = tc_find_typedef_idx_in_mod(ctx, module.len ? module : home, name);
    if (module.len) return tid != TC_NO_INDEX && sv_eq(ctx->typedefs[tid].module, module)
                             ? tid : TC_NO_INDEX;
    return tid != TC_NO_INDEX ? tid : tc_find_typedef_idx(ctx, name);
}

static bool rmod_slice(uint32_t first, uint32_t count, uint32_t total) {
    return first <= total && count <= total - first;
}

/* Parse imported constraints with the normal grammar. Reject oversized
 * or malformed clauses instead of exposing a constrained member to all. */
static const AstWhereClause *rmod_where(TcContext *ctx, const char *a, const char *b) {
    static const AstWhereClause empty = {0};
    if (!*a && !*b) return &empty;
    if (!strncmp(a, "where ", 6)) a += 6;
    if (!strncmp(b, "where ", 6)) b += 6;
    if (strlen(a) > 4096u || strlen(b) > 4096u || strpbrk(a, "{};") || strpbrk(b, "{};"))
        return NULL;
    char *src = tc_arena_printf(&ctx->arena, "extension Imported where %s%s%s {}", a, *a && *b ? "," : "", b);
    ParseResult parsed = {0};
    SourceFile *f = parse_source_file(&ctx->arena, src, (uint32_t)strlen(src), &parsed);
    if (!parsed.ok || !f || f->decl_count != 1 || f->decls[0]->kind != DECL_EXTENSION ||
        !f->decls[0]->as.type_decl.where_clause.req_count) return NULL;
    return &f->decls[0]->as.type_decl.where_clause;
}

static TcGenParamInfo *rmod_generics(TcContext *ctx, const RMod *m, uint32_t first, uint32_t count) {
    if (!count || !m->generic_params || count > TC_MAX_GEN_PARAMS ||
        !rmod_slice(first, count, m->v2_hdr->ngeneric_params)) return NULL;
    TcGenParamInfo *gps = ARENA_ALLOC_N(&ctx->arena, TcGenParamInfo, count);
    for (uint32_t i = 0; i < count; ++i) {
        const RMod2GenericParam *p = &m->generic_params[first + i];
        gps[i].name = sv_from_cstr(rmod_str(m, p->name_off));
        gps[i].id = ctx->next_gen_id++;
        const char *bounds = rmod_str(m, p->constraints_off);
        if (!*bounds) continue;
        if (strlen(bounds) > 4096u) return NULL;
        char *clause = tc_arena_printf(&ctx->arena, "T: %s", bounds);
        for (char *s = clause; *s; ++s)
            if (*s == ',') *s = '&';
        const AstWhereClause *wc = rmod_where(ctx, clause, "");
        if (!wc || wc->req_count != 1) return NULL;
        gps[i].constraint = wc->reqs[0].rhs;
    }
    return gps;
}

static void rmod_owner_generics(TcContext *ctx, const RMod *m, uint32_t tid,
                                uint32_t first, uint32_t count) {
    TcGenParamInfo *gps = rmod_generics(ctx, m, first, count);
    if (!gps) return;
    ctx->typedefs[tid].gen_params = gps;
    ctx->typedefs[tid].gen_param_count = count;
}

static TcFuncParamInfo *rmod_parameters(TcContext *ctx, const RMod *m, const RModParam *params,
                                        uint32_t count, TcGenParamInfo *gps, uint32_t ng) {
    TcFuncParamInfo *ps = tc_alloc_params(ctx, count);
    for (uint32_t j = 0; j < count; ++j) {
        const RModParam *rp = &params[j];
        StrView label = sv_from_cstr(rmod_str(m, rp->label_off));
        StrView name = sv_from_cstr(rmod_str(m, rp->name_off));
        ps[j].label = label.len ? label : (name.len ? name : sv_from_cstr("_"));
        ps[j].internal_name = name;
        ps[j].type = tc_parse_sdk_type_sv(ctx, sv_from_cstr(rmod_str(m, rp->type_off)), gps, ng);
        ps[j].is_inout = (rp->flags & RMOD_PARAM_INOUT) != 0;
        ps[j].has_default = (rp->flags & RMOD_PARAM_HAS_DEFAULT) != 0;
        ps[j].is_variadic = (rp->flags & RMOD_PARAM_VARIADIC) != 0;
        ps[j].facts = tc_param_facts_text(ctx, sv_from_cstr(rmod_str(m, rp->type_off)), ps[j].type, ps[j].is_variadic);
    }
    return ps;
}

/* Give imported associated types the same unique parameter identity as a
 * source requirement so substitutions can project through Self. */
static void rmod_associated(TcContext *ctx, uint32_t tid, StrView name, TcType *alias) {
    if (!name.len || tc_lookup_associated(&ctx->typedefs[tid], name)) return;
    AstDecl *d = ARENA_ALLOC(&ctx->arena, AstDecl);
    d->kind = alias ? DECL_TYPEALIAS : DECL_ASSOCIATEDTYPE;
    d->as.alias_decl.name.name = name;
    TcAssociated *a = ARENA_ALLOC(&ctx->arena, TcAssociated);
    a->decl = d;
    a->owner = tid;
    a->type = alias ? alias : tc_mk_gen(ctx, name, ctx->next_gen_id++);
    if (!alias) tc_place_member(ctx, a->type->as.gen_param.id, NULL, a);
    ctx->type_epoch++;
    a->next = ctx->typedefs[tid].associated;
    ctx->typedefs[tid].associated = a;
}

/* A module file says Void for a property whose type its writer did not work out. */
static TcType *stored_type(TcContext *ctx, TcType *type) {
    TcType *t = tc_resolve(ctx, type);
    bool empty = (t->kind == TC_TY_PRIM && t->as.prim == TC_PRIM_VOID) || (t->kind == TC_TY_TUPLE && !t->as.tuple.count);
    return empty ? tc_mk_error(ctx) : type;
}

static void rmod_member(TcContext *ctx, const RMod *m, uint32_t tid, const RMod2Member *r,
                        const char *outer_where, bool extension) {
    if (r->kind > RMOD2_MEMBER_TYPEALIAS || r->param_count > TC_MAX_ARGS ||
        (r->param_count && (!m->ext_params || !rmod_slice(r->param_start, r->param_count,
                                                           m->v2_hdr->next_params)))) return;
    TcMemberDef md = {0};
    md.name = sv_from_cstr(rmod_str(m, r->name_off));
    md.extension_where = rmod_where(ctx, outer_where, rmod_str(m, r->where_clause_off));
    if (!md.extension_where) return;
    md.gen_params = rmod_generics(ctx, m, r->generic_start, r->generic_count);
    if (r->generic_count && !md.gen_params) return;
    md.gen_param_count = r->generic_count;
    const TcTypeDef *td = &ctx->typedefs[tid];
    md.is_protocol_default = extension && td->kind == TC_NOM_PROTOCOL;
    uint32_t saved = tc_push_gen_params(ctx, td->gen_params, td->gen_param_count);
    for (TcAssociated *a = td->associated; a; a = a->next) {
        if (a->decl->kind != DECL_ASSOCIATEDTYPE) continue;
        TcGenParamInfo gp = {.name = a->decl->as.alias_decl.name.name, .id = a->type->as.gen_param.id};
        tc_push_gen_params(ctx, &gp, 1);
    }
    md.param_count = r->param_count;
    md.params = rmod_parameters(ctx, m, r->param_count ? &m->ext_params[r->param_start] : NULL,
                                r->param_count, md.gen_params, md.gen_param_count);
    md.ret_type = tc_parse_sdk_type_sv(ctx, sv_from_cstr(rmod_str(m, r->type_or_ret_off)),
                                       md.gen_params, md.gen_param_count);
    tc_pop_gen_params(ctx, saved);
    md.is_from_rmod = true;
    md.origin = TC_ORIGIN_MODULE;
    md.is_static = (r->flags & RMOD2_FLAG_STATIC) != 0;
    md.is_mutating = (r->flags & RMOD2_FLAG_MUTATING) != 0;
    md.is_async = (r->flags & RMOD2_FLAG_ASYNC) != 0;
    md.is_throws = (r->flags & (RMOD2_FLAG_THROWS | RMOD2_FLAG_RETHROWS)) != 0;
    md.is_rethrows = (r->flags & RMOD2_FLAG_RETHROWS) != 0;
    switch (r->kind) {
        case RMOD2_MEMBER_TYPEALIAS:
            rmod_associated(ctx, tid, md.name, md.ret_type);
            return;
        case RMOD2_MEMBER_INIT:
            md.name = sv_from_cstr("init");
            md.kind = TC_MEM_INIT;
            md.is_static = false;
            md.is_failable_init = (r->flags & RMOD2_FLAG_INIT_FAILABLE) ||
                                  md.ret_type->kind == TC_TY_OPTIONAL;
            if (!extension) ctx->typedefs[tid].has_explicit_init = true;
            break;
        case RMOD2_MEMBER_SUBSCRIPT:
            md.kind = TC_MEM_SUBSCRIPT;
            md.name = sv_from_cstr("subscript");
            md.is_mutable = (r->flags & RMOD2_FLAG_HAS_SETTER) != 0;
            break;
        case RMOD2_MEMBER_VAR: case RMOD2_MEMBER_LET:
            md.kind = r->kind == RMOD2_MEMBER_VAR ? TC_MEM_VAR : TC_MEM_LET;
            md.type = md.ret_type = stored_type(ctx, md.ret_type);
            md.is_computed = extension || (r->flags & (RMOD2_FLAG_COMPUTED | RMOD2_FLAG_HAS_GETTER));
            md.is_mutable = md.kind == TC_MEM_VAR &&
                            (!md.is_computed || (r->flags & RMOD2_FLAG_HAS_SETTER));
            /* A module that does not even list the getter says nothing about a setter. */
            if (md.kind == TC_MEM_VAR && !md.is_mutable && !(r->flags & RMOD2_FLAG_HAS_GETTER))
                md.is_mutable = md.setter_unknown = true;
            break;
        default: md.kind = TC_MEM_FUNC; break;
    }
    tc_typedef_add_member(ctx, &ctx->typedefs[tid], md);
}

static void rmod_members(TcContext *ctx, const RMod *m, uint32_t tid, uint32_t first,
                         uint32_t count, uint32_t where, bool extension) {
    if (!m->members || !rmod_slice(first, count, m->v2_hdr->nmembers)) return;
    for (uint32_t i = 0; i < count; ++i)
        rmod_member(ctx, m, tid, &m->members[first + i], rmod_str(m, where), extension);
}

/* Computed properties are listed among the functions; only the symbol of the
 * getter tells them apart. */
static bool rmod_is_getter(const char *symbol) {
    size_t n = strlen(symbol);
    if (n && symbol[n - 1u] == 'Z') --n;
    return n > 2u && !memcmp(symbol + n - 2u, "vg", 2);
}

static void rmod_install_func(TcContext *ctx, StrView mod_name, const RMod *m,
                              const RModFunc *rf, bool allow_defer) {
    StrView owner_mod, owner_name, mem_name;
    rmod_split_member_name(rmod_str(m, rf->name_off), &owner_mod, &owner_name, &mem_name);
    uint32_t tid = owner_name.len ? rmod_owner(ctx, mod_name, owner_mod, owner_name) : TC_NO_INDEX;
    if (owner_name.len && tid == TC_NO_INDEX) {
        if (allow_defer) {
            tc_grow((void **)&ctx->pending_rmod_funcs, &ctx->pending_rmod_func_cap,
                    sizeof(TcPendingRModFunc), ctx->pending_rmod_func_count + 1u);
            ctx->pending_rmod_funcs[ctx->pending_rmod_func_count++] =
                (TcPendingRModFunc){ mod_name, owner_mod, owner_name, mem_name, m, rf };
        }
        return;
    }
    if (rf->param_count && (!m->params || !rmod_slice(rf->param_start, rf->param_count,
                                                      m->hdr->nparams))) return;
    const RMod2FuncMeta *fm = rmod_func_meta(m, (uint32_t)(rf - m->funcs));
    uint32_t ng = fm ? fm->generic_count : 0;
    TcGenParamInfo *gps = ng ? rmod_generics(ctx, m, fm->generic_start, ng) : NULL;
    if (ng && !gps) return;
    uint32_t saved = ctx->active_gen_count;
    if (tid != TC_NO_INDEX)
        tc_push_gen_params(ctx, ctx->typedefs[tid].gen_params, ctx->typedefs[tid].gen_param_count);
    ctx->rmod_type_module = mod_name;
    TcFuncParamInfo *ps = rmod_parameters(ctx, m, rf->param_count ? &m->params[rf->param_start] : NULL,
                                          rf->param_count, gps, ng);
    TcType *rt = tc_parse_sdk_type_sv(ctx, sv_from_cstr(rmod_str(m, rf->return_type_off)), gps, ng);
    tc_pop_gen_params(ctx, saved);
    uint32_t flags = rf->flags | (fm ? fm->swift_flags : 0);
    if (tid != TC_NO_INDEX) {
        TcMemberDef md = {0};
        md.name = mem_name;
        md.params = ps;
        md.param_count = rf->param_count;
        md.ret_type = rt;
        md.gen_params = gps;
        md.gen_param_count = ng;
        md.is_static = (flags & RMOD_FUNC_STATIC) != 0;
        md.is_throws = (flags & RMOD_FUNC_THROWING) != 0;
        md.is_async = (flags & RMOD_FUNC_ASYNC) != 0;
        md.is_mutating = (flags & RMOD_FUNC_MUTATING) != 0;
        md.is_from_rmod = true;
        md.origin = TC_ORIGIN_MODULE;
        md.is_protocol_default = ctx->typedefs[tid].kind == TC_NOM_PROTOCOL;
        if (fm) {
            md.extension_where = rmod_where(ctx, rmod_str(m, fm->where_clause_off), "");
            if (!md.extension_where) return;
        }
        if (sv_eq_cstr(mem_name, "init")) {
            md.kind = TC_MEM_INIT;
            md.is_static = false;
            ctx->typedefs[tid].has_explicit_init = true;
            md.is_failable_init = (flags & RMOD2_FLAG_INIT_FAILABLE) || rt->kind == TC_TY_OPTIONAL;
        } else {
            const char *symbol = rmod_str(m, rf->mangled_sym_off);
            md.kind = TC_MEM_FUNC;
            /* A member of a generic type has no symbol, so without parameters
             * it can be a method or a property. */
            md.may_be_property = !*symbol && !rf->param_count;
            if (rmod_is_getter(symbol)) {
                md.kind = TC_MEM_VAR;
                md.type = rt;
                md.is_computed = md.is_mutable = true;
            }
        }
        tc_typedef_add_member(ctx, &ctx->typedefs[tid], md);
        return;
    }
    TcSymbol *sym = tc_scope_add_func(ctx, &ctx->global_scope, mem_name, ps, rf->param_count, rt, gps, ng,
                                      (flags & RMOD_FUNC_THROWING) != 0, (flags & RMOD_FUNC_ASYNC) != 0,
                                      false, false, false);
    sym->is_from_rmod = true;
    sym->origin = TC_ORIGIN_MODULE;
}

static void rmod_install_const(TcContext *ctx, StrView mod_name, const RMod *m,
                               const RModConst *rc, bool allow_defer) {
    ctx->rmod_type_module = mod_name;
    const char *full = rmod_str(m, rc->name_off);
    StrView owner_mod, owner_name, mem_name;
    rmod_split_member_name(full, &owner_mod, &owner_name, &mem_name);

    if (owner_name.len > 0) {
        uint32_t tid = rmod_owner(ctx, mod_name, owner_mod, owner_name);
        if (tid == TC_NO_INDEX) {
            if (allow_defer) {
                tc_grow((void **)&ctx->pending_rmod_consts, &ctx->pending_rmod_const_cap,
                        sizeof(TcPendingRModConst), ctx->pending_rmod_const_count + 1u);
                ctx->pending_rmod_consts[ctx->pending_rmod_const_count++] =
                    (TcPendingRModConst){ mod_name, owner_mod, owner_name, mem_name, m, rc };
            }
            return;
        }
        TcType *ct = stored_type(ctx, tc_parse_sdk_type_sv(ctx, sv_from_cstr(rmod_str(m, rc->type_off)), NULL, 0));
        TcMemberDef md = tc_make_builtin_prop(ctx, tc_sv_to_cstr(&ctx->arena, mem_name), ct, false);
        md.is_static = true;
        md.is_from_rmod = true;
        md.origin = TC_ORIGIN_MODULE;
        tc_typedef_add_member(ctx, &ctx->typedefs[tid], md);
        if (rc->flags & (RMOD_CONST_FLAG_STATIC | RMOD_CONST_FLAG_TYPEALIAS)) return;
        /* Without the flag the record can also stand for an instance property. */
        md.is_static = false;
        md.kind = TC_MEM_VAR;
        md.is_mutable = true;
        if (!tc_td_has_member_named(&ctx->typedefs[tid], tc_sv_to_cstr(&ctx->arena, mem_name), false, TC_MEM_VAR))
            tc_typedef_add_member(ctx, &ctx->typedefs[tid], md);
        return;
    }

    TcType *ct = stored_type(ctx, tc_parse_sdk_type_sv(ctx, sv_from_cstr(rmod_str(m, rc->type_off)), NULL, 0));
    TcSymbol *sym = tc_scope_add_var(ctx, mem_name, ct, false);
    sym->is_from_rmod = true;
    sym->origin = TC_ORIGIN_MODULE;
}

static void rebind_type_nominals(TcContext *ctx, TcType *ty, uint32_t depth) {
    if (!ty || depth > 32u) return;
    switch (ty->kind) {
        case TC_TY_OPTIONAL:
        case TC_TY_ARRAY:
        case TC_TY_SET:
        case TC_TY_METATYPE:
            rebind_type_nominals(ctx, ty->as.inner, depth + 1u);
            break;
        case TC_TY_DICT:
            rebind_type_nominals(ctx, ty->as.dict.key, depth + 1u);
            rebind_type_nominals(ctx, ty->as.dict.val, depth + 1u);
            break;
        case TC_TY_TUPLE:
            for (uint32_t i = 0; i < ty->as.tuple.count; i++) {
                rebind_type_nominals(ctx, ty->as.tuple.elems[i].type, depth + 1u);
            }
            break;
        case TC_TY_FUNC:
            for (uint32_t i = 0; i < ty->as.func.param_count; i++) {
                rebind_type_nominals(ctx, ty->as.func.params[i].type, depth + 1u);
            }
            rebind_type_nominals(ctx, ty->as.func.ret, depth + 1u);
            break;
        case TC_TY_NOMINAL:
            if (ty->as.nominal.type_def_idx == TC_NO_INDEX) {
                uint32_t resolved = tc_find_typedef_idx_in_mod(ctx, ty->as.nominal.module, ty->as.nominal.name);
                if (resolved != TC_NO_INDEX) tc_bind_nominal(ctx, ty, resolved);
            }
            for (uint32_t i = 0; i < ty->as.nominal.type_arg_count; i++) {
                rebind_type_nominals(ctx, ty->as.nominal.type_args[i], depth + 1u);
            }
            break;
        default:
            break;
    }
}

static uint32_t find_rmod_typedef_exact(const TcContext *ctx, StrView mod_name, StrView name) {
    for (uint32_t i = tc_first_type_named(ctx, name); i != TC_NO_INDEX; i = tc_next_type_named(ctx, name, i))
        if (ctx->typedefs[i].is_from_rmod && sv_eq(ctx->typedefs[i].module, mod_name)) return i;
    return TC_NO_INDEX;
}

/* A module file lists a nested type by its last name. Its symbol tells: in
 * `..AV1BVMn` a type stands between the module and B. Such a name is not
 * visible by itself, and must not hide a library type. */
static bool nested_symbol(const RMod *m, uint32_t sym_off, StrView name) {
    const char *sym = rmod_str(m, sym_off), *mod = rmod_str(m, m->hdr->mod_name_off);
    char tail[160], top[160];
    size_t len = strlen(sym);
    int t = snprintf(tail, sizeof(tail), "%u%.*s", name.len, (int)name.len, name.ptr);
    int p = snprintf(top, sizeof(top), "_$s%zu%s", strlen(mod), mod);
    if (t <= 0 || p <= 0 || (size_t)t >= sizeof(tail) || (size_t)p >= sizeof(top)) return false;
    if (len <= (size_t)t + (size_t)p + 3u || strcmp(sym + len - 2u, "Mn")) return false;
    const char *at = sym + len - 3u - (size_t)t;
    return !strncmp(at, tail, (size_t)t) && !strncmp(sym, top, (size_t)p) && strchr("VOC", at[-1]);
}

static void rmod2_shells(TcContext *ctx, const RMod *m, StrView mod) {
    if (!rmod_has_v2(m)) return;
    const RMod2ExtHeader *h = m->v2_hdr;
    for (uint32_t i = 0; m->protocols && i < h->nprotocols; ++i) {
        const RMod2Protocol *p = &m->protocols[i];
        uint32_t tid = tc_add_typedef(ctx, mod, sv_from_cstr(rmod_str(m, p->name_off)), TC_NOM_PROTOCOL);
        ctx->typedefs[tid].is_from_rmod = true;
        rmod_parse_conformances(ctx, &ctx->typedefs[tid], rmod_str(m, p->inherited_off));
        const char *s = rmod_str(m, p->associated_types_off);
        while (*s) {
            size_t n = strcspn(s, ",");
            rmod_associated(ctx, tid, tc_sv_trim(sv_make(s, (uint32_t)n)), NULL);
            s += n + (s[n] == ',');
        }
        if (!m->proto_reqs || !rmod_slice(p->req_start, p->req_count, h->nproto_reqs)) continue;
        for (uint32_t j = 0; j < p->req_count; ++j) {
            const RMod2ProtoReq *r = &m->proto_reqs[p->req_start + j];
            if (r->kind == RMOD2_MEMBER_ASSOC_TYPE)
                rmod_associated(ctx, tid, sv_from_cstr(rmod_str(m, r->name_off)), NULL);
        }
    }
    for (uint32_t i = 0; m->classes && i < h->nclasses; ++i) {
        const RMod2Class *c = &m->classes[i];
        TcNomKind kind = (c->flags & RMOD2_FLAG_ACTOR) ? TC_NOM_ACTOR : TC_NOM_CLASS;
        uint32_t tid = tc_add_typedef(ctx, mod, sv_from_cstr(rmod_str(m, c->name_off)), kind);
        ctx->typedefs[tid].is_from_rmod = true;
        rmod_owner_generics(ctx, m, tid, c->generic_start, c->generic_count);
        ctx->typedefs[tid].generics_unknown = !c->generic_count;
        rmod_parse_conformances(ctx, &ctx->typedefs[tid], rmod_str(m, c->superclass_off));
        rmod_parse_conformances(ctx, &ctx->typedefs[tid], rmod_str(m, c->conformances_off));
    }
}

static void rmod2_members(TcContext *ctx, const RMod *m, StrView mod) {
    if (!rmod_has_v2(m)) return;
    const RMod2ExtHeader *h = m->v2_hdr;
    for (uint32_t i = 0; m->protocols && i < h->nprotocols; ++i) {
        const RMod2Protocol *p = &m->protocols[i];
        uint32_t tid = find_rmod_typedef_exact(ctx, mod, sv_from_cstr(rmod_str(m, p->name_off)));
        if (tid == TC_NO_INDEX || !m->proto_reqs ||
            !rmod_slice(p->req_start, p->req_count, h->nproto_reqs)) continue;
        for (uint32_t j = 0; j < p->req_count; ++j) {
            const RMod2ProtoReq *r = &m->proto_reqs[p->req_start + j];
            RMod2Member member = {
                .kind = r->kind, .name_off = r->name_off, .type_or_ret_off = r->return_type_off,
                .flags = r->flags, .generic_start = r->generic_start, .generic_count = r->generic_count,
                .param_start = r->param_start, .param_count = r->param_count, .where_clause_off = r->where_clause_off
            };
            rmod_member(ctx, m, tid, &member, "", false);
        }
    }
    for (uint32_t i = 0; m->classes && i < h->nclasses; ++i) {
        const RMod2Class *c = &m->classes[i];
        uint32_t tid = find_rmod_typedef_exact(ctx, mod, sv_from_cstr(rmod_str(m, c->name_off)));
        if (tid == TC_NO_INDEX) continue;
        if (m->class_fields && rmod_slice(c->field_start, c->field_count, h->nclass_fields)) {
            for (uint32_t j = 0; j < c->field_count; ++j) {
                const RModField *f = &m->class_fields[c->field_start + j];
                RMod2Member field = {.kind = f->is_let ? RMOD2_MEMBER_LET : RMOD2_MEMBER_VAR,
                                     .name_off = f->name_off, .type_or_ret_off = f->type_off};
                rmod_member(ctx, m, tid, &field, "", false);
            }
        }
        if (!m->vtable_entries || !rmod_slice(c->vtable_start, c->vtable_count, h->nvtable_entries)) continue;
        for (uint32_t j = 0; j < c->vtable_count; ++j) {
            const RMod2VTableEntry *v = &m->vtable_entries[c->vtable_start + j];
            RMod2Member member = {
                .kind = v->kind, .name_off = v->name_off, .type_or_ret_off = v->return_type_off,
                .flags = v->flags, .generic_start = v->generic_start, .generic_count = v->generic_count,
                .param_start = v->param_start, .param_count = v->param_count
            };
            rmod_member(ctx, m, tid, &member, rmod_str(m, c->where_clause_off), false);
        }
    }
    /* Keep unresolved extensions until their owning module or source file
     * has been hoisted. Remove each installed record exactly once. */
    for (uint32_t i = 0; m->witness_tables && i < h->nwitness_tables; ++i) {
        const RMod2WitnessTable *wt = &m->witness_tables[i];
        if ((wt->flags & RMOD2_WT_CONDITIONAL) && !*rmod_str(m, wt->where_clause_off)) continue;
        RMod2Extension *ext = ARENA_ALLOC(&ctx->arena, RMod2Extension);
        ext->extended_type_off = wt->conforming_type_off;
        ext->conformances_off = wt->protocol_name_off;
        ext->where_clause_off = wt->where_clause_off;
        TcPendingExtension *pending = ARENA_ALLOC(&ctx->arena, TcPendingExtension);
        *pending = (TcPendingExtension){m, ext, ctx->pending_extensions};
        ctx->pending_extensions = pending;
    }
    for (uint32_t i = 0; m->extensions && i < h->nextensions; ++i) {
        TcPendingExtension *pending = ARENA_ALLOC(&ctx->arena, TcPendingExtension);
        *pending = (TcPendingExtension){m, &m->extensions[i], ctx->pending_extensions};
        ctx->pending_extensions = pending;
    }
}

void tc_add_conditional_conformance(TcContext *ctx, TcTypeDef *td, StrView protocol,
                                         const AstWhereClause *where) {
    if (!where || !where->req_count || !protocol.len) return;
    /* An extension and its witness table can describe the same conformance. */
    for (TcConditionalConformance *c = td->conditional; c; c = c->next)
        if (sv_eq(c->protocol, protocol)) return;
    TcConditionalConformance *c = ARENA_ALLOC(&ctx->arena, TcConditionalConformance);
    *c = (TcConditionalConformance){arena_copy_sv(&ctx->arena, protocol), where, td->conditional};
    td->conditional = c;
}

static void rmod_install_extensions(TcContext *ctx) {
    TcPendingExtension **link = &ctx->pending_extensions;
    while (*link) {
        const RMod *m = (*link)->module;
        const RMod2Extension *ext = (*link)->ext;
        StrView home = sv_from_cstr(rmod_str(m, m->hdr->mod_name_off));
        StrView path = sv_from_cstr(rmod_str(m, ext->extended_type_off));
        int lt = tc_find_top_level_char(path, '<');
        if (lt > 0 && path.ptr[path.len-1] == '>') path = tc_sv_trim(sv_make(path.ptr, (uint32_t)lt));
        StrView name = rmod_short_name(path);
        StrView mod = path.len == name.len ? sv_empty() : sv_make(path.ptr, path.len - name.len - 1);
        uint32_t tid = rmod_owner(ctx, home, mod, name);
        if (tid == TC_NO_INDEX) {
            link = &(*link)->next;
            continue;
        }
        ctx->rmod_type_module = home;
        const char *clause = rmod_str(m, ext->where_clause_off);
        const char *protocols = rmod_str(m, ext->conformances_off);
        if (*protocols && *clause) {
            const AstWhereClause *where = rmod_where(ctx, clause, "");
            TcTypeDef names = {0};
            rmod_parse_conformances(ctx, &names, protocols);
            for (uint32_t i = 0; i < names.inherit_count; ++i)
                tc_add_conditional_conformance(ctx, &ctx->typedefs[tid], names.inherits[i], where);
        } else if (!(ext->flags & RMOD2_FLAG_CONDITIONAL)) {
            rmod_parse_conformances(ctx, &ctx->typedefs[tid], protocols);
        }
        if (*clause || !(ext->flags & RMOD2_FLAG_CONDITIONAL))
            rmod_members(ctx, m, tid, ext->member_start, ext->member_count, ext->where_clause_off, true);
        tc_rmod_synthesize_case_iterable(ctx, tid);
        *link = (*link)->next;
    }
    ctx->rmod_type_module = sv_empty();
}

void tc_sync_rmods_into_ctx(TcContext *ctx) {
    if (!ctx || ctx->rmod_count == 0) return;

    /* Pass R1: Register imports (including transitive imports) & all struct/enum shells first */
    for (uint32_t ri = 0; ri < ctx->rmod_count; ri++) {
        if (ctx->rmod_shells_done[ri]) continue;
        ctx->rmod_shells_done[ri] = true;
        const RMod *m = ctx->rmods[ri];
        if (!m || !m->hdr) continue;
        StrView mod_name = sv_from_cstr(rmod_str(m, m->hdr->mod_name_off));
        if (mod_name.len > 0) tc_add_import(ctx, mod_name);
        for (uint32_t i = 0; i < m->hdr->nimports; i++) {
            StrView imp = sv_from_cstr(rmod_str(m, m->imports[i]));
            if (imp.len > 0) tc_add_import(ctx, imp);
        }
        for (uint32_t i = 0; i < m->hdr->nstructs; i++) {
            const RModStruct *rs = &m->structs[i];
            StrView sn = sv_from_cstr(rmod_str(m, rs->name_off));
            uint32_t tid = find_rmod_typedef_exact(ctx, mod_name, sn);
            if (tid == TC_NO_INDEX) {
                tid = tc_add_typedef(ctx, mod_name, sn, TC_NOM_STRUCT);
                ctx->typedefs[tid].is_from_rmod = true;
            }
            ctx->typedefs[tid].bare_name = nested_symbol(m, rs->nominal_sym_off, sn);
            ctx->type_epoch++;
            rmod_parse_conformances(ctx, &ctx->typedefs[tid], rmod_str(m, rs->conformances_off));
            const RMod2StructMeta *meta = rmod_struct_meta(m, i);
            if (meta) rmod_owner_generics(ctx, m, tid, meta->generic_start, meta->generic_count);
            else ctx->typedefs[tid].generics_unknown = true;
        }
        for (uint32_t i = 0; i < m->hdr->nenums; i++) {
            const RModEnum *re = &m->enums[i];
            StrView en = sv_from_cstr(rmod_str(m, re->name_off));
            uint32_t tid = find_rmod_typedef_exact(ctx, mod_name, en);
            if (tid == TC_NO_INDEX) {
                tid = tc_add_typedef(ctx, mod_name, en, TC_NOM_ENUM);
                ctx->typedefs[tid].is_from_rmod = true;
            }
            ctx->typedefs[tid].bare_name = nested_symbol(m, re->nominal_sym_off, en);
            ctx->type_epoch++;
            rmod_parse_conformances(ctx, &ctx->typedefs[tid], rmod_str(m, re->conformances_off));
            const RMod2EnumMeta *meta = rmod_enum_meta(m, i);
            if (meta) rmod_owner_generics(ctx, m, tid, meta->generic_start, meta->generic_count);
            else ctx->typedefs[tid].generics_unknown = true;
        }
        rmod2_shells(ctx, m, mod_name);
    }

    /* Pass R2: Populate fields, enum cases, raw types, methods, extension funcs, and constants */
    for (uint32_t ri = 0; ri < ctx->rmod_count; ri++) {
        if (ctx->rmod_loaded[ri]) continue;
        ctx->rmod_loaded[ri] = true;
        const RMod *m = ctx->rmods[ri];
        if (!m || !m->hdr) continue;
        StrView mod_name = sv_from_cstr(rmod_str(m, m->hdr->mod_name_off));

        ctx->rmod_type_module = mod_name;
        rmod2_members(ctx, m, mod_name);
        /* Struct fields + memberwise init */
        for (uint32_t i = 0; i < m->hdr->nstructs; i++) {
            const RModStruct *rs = &m->structs[i];
            StrView sn = sv_from_cstr(rmod_str(m, rs->name_off));
            uint32_t tid = find_rmod_typedef_exact(ctx, mod_name, sn);
            if (tid == TC_NO_INDEX) continue;
            if (rs->field_count && (!m->fields || !rmod_slice(rs->field_start, rs->field_count,
                                                               m->hdr->nfields))) continue;
            TcFuncParamInfo *init_ps = tc_alloc_params(ctx, rs->field_count);
            TcGenParamInfo *gps = ctx->typedefs[tid].gen_params;
            uint32_t ng = ctx->typedefs[tid].gen_param_count;
            for (uint32_t j = 0; j < rs->field_count; j++) {
                const RModField *rf = &m->fields[rs->field_start + j];
                TcType *ft = tc_parse_sdk_type_sv(ctx, sv_from_cstr(rmod_str(m, rf->type_off)), gps, ng);
                const char *fname = rmod_str(m, rf->name_off);
                TcMemberDef prop = tc_make_builtin_prop(ctx, fname, ft, rf->is_let == 0);
                prop.is_from_rmod = true;
                prop.origin = TC_ORIGIN_MODULE;
                tc_typedef_add_member(ctx, &ctx->typedefs[tid], prop);
                init_ps[j] = tc_mk_p(ctx, fname, ft, false);
            }
            const RMod2StructMeta *meta = rmod_struct_meta(m, i);
            if (meta) rmod_members(ctx, m, tid, meta->member_start, meta->member_count,
                                   meta->where_clause_off, false);
            if (ctx->typedefs[tid].has_explicit_init) continue;
            TcType *self_ty = tc_build_owner_self_type(ctx, &ctx->typedefs[tid], tid);
            TcMemberDef im = tc_make_builtin_fn(ctx, "init", init_ps, rs->field_count, self_ty, NULL, 0, false, false, false);
            im.kind = TC_MEM_INIT;
            im.is_from_rmod = true;
            im.origin = TC_ORIGIN_MODULE;
            tc_typedef_add_member(ctx, &ctx->typedefs[tid], im);
        }

        /* Enum raw types + cases + CaseIterable */
        for (uint32_t i = 0; i < m->hdr->nenums; i++) {
            const RModEnum *re = &m->enums[i];
            StrView en = sv_from_cstr(rmod_str(m, re->name_off));
            uint32_t tid = find_rmod_typedef_exact(ctx, mod_name, en);
            if (tid == TC_NO_INDEX) continue;
            if (re->case_count && (!m->enum_cases || !rmod_slice(re->case_start, re->case_count,
                                                                  m->hdr->nenum_cases))) continue;
            TcType *self_ty = tc_build_owner_self_type(ctx, &ctx->typedefs[tid], tid);
            const RMod2EnumMeta *meta = rmod_enum_meta(m, i);
            if (meta) rmod_members(ctx, m, tid, meta->member_start, meta->member_count,
                                   meta->where_clause_off, false);
            const char *raw_s = rmod_str(m, re->raw_type_off);
            if (raw_s && raw_s[0]) {
                TcType *rt = tc_parse_sdk_type_sv(ctx, sv_from_cstr(raw_s), NULL, 0);
                ctx->typedefs[tid].raw_type = rt;
                TcMemberDef rv = tc_make_builtin_prop(ctx, "rawValue", rt, false);
                rv.is_from_rmod = true;
                rv.origin = TC_ORIGIN_MODULE;
                tc_typedef_add_member(ctx, &ctx->typedefs[tid], rv);
                TcFuncParamInfo *rps = tc_alloc_params(ctx, 1);
                rps[0] = tc_mk_p(ctx, "rawValue", rt, false);
                TcMemberDef rim = tc_make_builtin_fn(ctx, "init", rps, 1, tc_mk_opt(ctx, self_ty), NULL, 0, false, false, false);
                rim.kind = TC_MEM_INIT;
                rim.is_failable_init = true;
                rim.is_from_rmod = true;
                rim.origin = TC_ORIGIN_MODULE;
                tc_typedef_add_member(ctx, &ctx->typedefs[tid], rim);
            }
            for (uint32_t j = 0; j < re->case_count; j++) {
                const RModEnumCase *rc = &m->enum_cases[re->case_start + j];
                TcMemberDef md;
                memset(&md, 0, sizeof(md));
                md.name = sv_from_cstr(rmod_str(m, rc->name_off));
                md.kind = TC_MEM_CASE;
                md.is_static = true;
                md.is_from_rmod = true;
                md.origin = TC_ORIGIN_MODULE;
                md.ret_type = self_ty;
                if (rc->has_payload) {
                    md.param_count = 1;
                    md.params = tc_alloc_params(ctx, 1);
                    TcType *pt = tc_parse_sdk_type_sv(ctx, sv_from_cstr(rmod_str(m, rc->payload_type_off)),
                                                      ctx->typedefs[tid].gen_params, ctx->typedefs[tid].gen_param_count);
                    md.params[0] = tc_mk_p(ctx, "_", pt, false);
                } else {
                    md.type = self_ty;
                }
                tc_typedef_add_member(ctx, &ctx->typedefs[tid], md);
            }
            tc_rmod_synthesize_case_iterable(ctx, tid);
        }

        /* Functions & Owner.method / extension methods */
        for (uint32_t i = 0; i < m->hdr->nfuncs; i++) {
            rmod_install_func(ctx, mod_name, m, &m->funcs[i], true);
        }
        /* Global & Owner.staticConst constants */
        for (uint32_t i = 0; i < m->hdr->nconsts; i++) {
            rmod_install_const(ctx, mod_name, m, &m->consts[i], true);
        }
    }

    /* Retry any deferred cross-module extension methods/consts whose owner arrived later */
    if (ctx->pending_rmod_func_count > 0) {
        uint32_t keep = 0;
        for (uint32_t i = 0; i < ctx->pending_rmod_func_count; i++) {
            TcPendingRModFunc pf = ctx->pending_rmod_funcs[i];
            if (rmod_owner(ctx, pf.mod_name, pf.owner_mod, pf.owner_name) != TC_NO_INDEX) {
                rmod_install_func(ctx, pf.mod_name, pf.rmod, pf.func, false);
            } else {
                ctx->pending_rmod_funcs[keep++] = pf;
            }
        }
        ctx->pending_rmod_func_count = keep;
    }
    if (ctx->pending_rmod_const_count > 0) {
        uint32_t keep = 0;
        for (uint32_t i = 0; i < ctx->pending_rmod_const_count; i++) {
            TcPendingRModConst pc = ctx->pending_rmod_consts[i];
            if (rmod_owner(ctx, pc.mod_name, pc.owner_mod, pc.owner_name) != TC_NO_INDEX) {
                rmod_install_const(ctx, pc.mod_name, pc.rmod, pc.cnst, false);
            } else {
                ctx->pending_rmod_consts[keep++] = pc;
            }
        }
        ctx->pending_rmod_const_count = keep;
    }

    rmod_install_extensions(ctx);
    /* Pass R3: Rebind any nominal type_def_idx links across all RMOD typedefs & symbols */
    for (uint32_t i = 0; i < ctx->typedef_count; i++) {
        TcTypeDef *td = &ctx->typedefs[i];
        if (td->is_from_rmod) rebind_type_nominals(ctx, td->raw_type, 0);
        for (uint32_t m = 0; m < td->member_count; m++) {
            TcMemberDef *md = &td->members[m];
            if (!md->is_from_rmod) continue;
            rebind_type_nominals(ctx, md->type, 0);
            rebind_type_nominals(ctx, md->ret_type, 0);
            for (uint32_t p = 0; p < md->param_count; p++) {
                rebind_type_nominals(ctx, md->params[p].type, 0);
            }
        }
    }
    for (TcSymbol *s = ctx->global_scope.syms; s; s = s->next) {
        if (!s->is_from_rmod) continue;
        rebind_type_nominals(ctx, s->type, 0);
        rebind_type_nominals(ctx, s->ret_type, 0);
        for (uint32_t p = 0; p < s->param_count; p++) {
            rebind_type_nominals(ctx, s->params[p].type, 0);
        }
    }
}
