#define _POSIX_C_SOURCE 200809L

#include "typecheck_image.h"

/* Overload resolution and call checking. */

/* A trial and the committed replay must agree on which parameters
 * consume arguments, including default gaps and trailing closures. */
static bool fail_candidate(TcSpecCand *cand, const char *why, const char *message) {
    cand->fail_reason = why;
    cand->fail_detail = message;
    return false;
}

/* Most overloads fail in a trial that nobody hears about, and the text costs more than the trial. */
#define FAIL_CANDIDATE(cand, why, ...) \
    fail_candidate(cand, why, ctx->explain ? tc_arena_printf(&ctx->arena, __VA_ARGS__) : NULL)

static uint32_t list_literals(const AstCallArg *args, uint32_t n) {
    uint32_t count = 0;
    for (uint32_t i = 0; i < n; ++i) {
        const AstExpr *arg = tc_unwrap_parens(args[i].value);
        count += arg && (arg->kind == EXPR_ARRAY || arg->kind == EXPR_DICT);
    }
    return count;
}

static bool states_disfavored(const AstDecl *d) {
    for (uint32_t i = 0; d && i < d->attrs.count; ++i)
        if (sv_eq_cstr(d->attrs.items[i].name, "@_disfavoredOverload")) return true;
    return false;
}

/* Whether a parameter was left out matters only between overloads that
 * convert their arguments equally well. The table has no defaults, so a
 * guess about one stays a cost. */
static void omit_parameter(TcSpecCand *cand, const TcFuncParamInfo *p) {
    if (p->has_default || p->is_variadic || tc_is_repeat(p->type)) ++cand->omitted;
    else {
        cand->cost += p->is_sdk_optional_default ? 2 : 1;
        cand->guessed = true;
        cand->needs_default |= !p->is_sdk_optional_default;
    }
}

static bool takes_many(const TcFuncParamInfo *p) {
    return p->is_variadic || tc_is_repeat(p->type);
}

/* `taken`: the parameter that the only trailing closure has already, or TC_NO_INDEX.
 * A shape probe needs the parameter map but no score or diagnostics. */
static bool map_forward(TcContext *ctx, TcSpecCand *cand, uint32_t *map,
                        const AstCallArg *args, uint32_t n,
                        const AstTrailingClosure *trailing, uint32_t nt, uint32_t taken, bool probe) {
    uint32_t pos = 0;
    if (taken != TC_NO_INDEX) map[n] = taken, nt = 0;
    for (uint32_t i = 0; i < n + nt; ++i) {
        StrView label = i < n ? args[i].label : trailing[i-n].label;
        bool found = false;
        for (; pos < cand->param_count; ++pos) {
            if (pos == taken) continue;
            TcFuncParamInfo *p = &cand->params[pos];
            bool repeated = i && map[i-1] == pos && takes_many(p);
            bool unlabeled = !p->label.len || sv_eq_cstr(p->label, "_");
            bool match = repeated ? !label.len : label.len ? sv_eq(p->label, label) : unlabeled;
            /* The table writes subscript(index: Int) and subscript(index i: Int)
             * alike, and only the second one has a label. */
            if (!match && !repeated && !label.len && i < n && cand->is_from_sdk && !cand->declaration &&
                cand->ref.kind == TC_REF_SUBSCRIPT && cand->ref.origin == TC_ORIGIN_SDK &&
                !sv_eq_cstr(p->label, "dynamicMember")) {
                match = true;
                if (!probe) cand->guessed = true;
            }
            if (!match && i < n && tc_projected_label(label, unlabeled ? sv_empty() : p->label))
                match = tc_param_wrapping(ctx, cand->declaration, pos, p->type) != NULL;
            if (i == n && !label.len) {
                TcType *t = tc_resolve(ctx, p->type);
                if (p->facts.autoclosure && t->kind == TC_TY_FUNC) t = tc_resolve(ctx, t->as.func.ret);
                /* The table shows no defaults; a closure that may be nil is as good as one. */
                bool may_be_nil = t->kind == TC_TY_OPTIONAL && cand->is_from_sdk && !cand->declaration;
                while (t->kind == TC_TY_OPTIONAL) t = tc_resolve(ctx, t->as.inner);
                match = t->kind == TC_TY_FUNC || t->kind == TC_TY_GEN_PARAM ||
                        t->kind == TC_TY_VAR;
                /* Reserve enough trailing closures for required parameters. */
                if (match && (p->has_default || p->is_sdk_optional_default || takes_many(p) || may_be_nil)) {
                    StrView after = nt > 1 ? trailing[1].label : sv_empty();
                    for (uint32_t j = pos + 1; j < cand->param_count && match; ++j) {
                        TcFuncParamInfo *next = &cand->params[j];
                        if (after.len && sv_eq(next->label, after)) break;
                        match = next->has_default || next->is_sdk_optional_default || takes_many(next);
                    }
                }
            }
            if (match) {
                map[i] = pos;
                if (!takes_many(p)) ++pos;
                else if (!probe && !repeated) ++cand->omitted;
                found = true;
                break;
            }
            if (!p->has_default && !p->is_sdk_optional_default && !takes_many(p) &&
                !cand->is_from_sdk) {
                if (probe) return false;
                if (!label.len)
                    return FAIL_CANDIDATE(cand, "label", "missing argument label '%.*s:' in call",
                                          (int)p->label.len, p->label.ptr);
                if (unlabeled)
                    return FAIL_CANDIDATE(cand, "label", "extraneous argument label '%.*s:' in call",
                                          (int)label.len, label.ptr);
                return FAIL_CANDIDATE(cand, "label",
                    "incorrect argument label in call (have '%.*s:', expected '%.*s:')",
                    (int)label.len, label.ptr, (int)p->label.len, p->label.ptr);
            }
            if (!probe && !repeated) omit_parameter(cand, p);
        }
        if (!found) {
            if (probe) return false;
            return FAIL_CANDIDATE(cand, "arity",
                "extra argument in call (expected %u, got %u)", cand->param_count, n + nt);
        }
    }
    for (; pos < cand->param_count; ++pos) {
        if (pos == taken) continue;
        TcFuncParamInfo *p = &cand->params[pos];
        if (takes_many(p)) {
            if (!probe) ++cand->omitted;
            continue;
        }
        if (!p->has_default && !p->is_sdk_optional_default && cand->is_from_sdk) {
            /* The table does not say which parameters have defaults. */
            if (probe) continue;
            cand->cost += 3;
            cand->guessed = cand->needs_default = true;
            continue;
        }
        if (!p->has_default && !p->is_sdk_optional_default) {
            if (probe) return false;
            return FAIL_CANDIDATE(cand, "arity",
                "missing argument for parameter '%.*s' in call", (int)p->label.len, p->label.ptr);
        }
        if (!probe) omit_parameter(cand, p);
    }
    return true;
}

/* The parameter of the only trailing closure, looked for from behind: the last one if it takes a closure or anything,
 * and the one in front of it if the last one has a default and that one is a function. */
static uint32_t last_closure_parameter(TcContext *ctx, const TcSpecCand *cand) {
    if (!cand->param_count) return TC_NO_INDEX;
    uint32_t last = cand->param_count - 1u;
    const TcFuncParamInfo *p = &cand->params[last];
    TcType *t = tc_unwrap_alias(ctx, tc_resolve(ctx, p->type));
    while (t->kind == TC_TY_OPTIONAL) t = tc_unwrap_alias(ctx, tc_resolve(ctx, t->as.inner));
    if (t->kind == TC_TY_FUNC || t->kind == TC_TY_GEN_PARAM || t->kind == TC_TY_VAR ||
        (t->kind == TC_TY_ANY && tc_type_same(ctx, t, tc_mk_any(ctx)))) return last;
    if (!last || !(p->has_default || p->is_sdk_optional_default)) return TC_NO_INDEX;
    t = tc_unwrap_alias(ctx, tc_resolve(ctx, cand->params[last - 1u].type));
    return t->kind == TC_TY_FUNC ? last - 1u : TC_NO_INDEX;
}

static bool map_arguments(TcContext *ctx, TcSpecCand *cand, uint32_t *map,
                          const AstCallArg *args, uint32_t n,
                          const AstTrailingClosure *trailing, uint32_t nt, bool probe) {
    uint32_t last = cand->scan == TC_SCAN_BACKWARD ? last_closure_parameter(ctx, cand) : TC_NO_INDEX;
    return map_forward(ctx, cand, map, args, n, trailing, nt, last, probe);
}

/* Without the feature ForwardTrailingClosures, which language mode 6 has, a call with one trailing closure is matched
 * from the front and from behind. Where the two differ and both type check, the one from behind is meant. */
static void choose_scan(TcContext *ctx, TcSpecCand *cand, const AstCallArg *args, uint32_t n,
                        const AstTrailingClosure *trailing, uint32_t nt, TcType *expected, bool shape_only) {
    if (cand->scan || nt != 1u || ctx->opts.trailing_closures == TC_TRAILING_FORWARD) return;
    uint32_t last = last_closure_parameter(ctx, cand);
    cand->scan = TC_SCAN_FORWARD;
    if (last == TC_NO_INDEX) return;
    uint32_t *map = TC_SCRATCH_N(ctx, uint32_t, n + 1u);
    if (!map_forward(ctx, cand, map, args, n, trailing, nt, last, true)) return;
    if (!map_forward(ctx, cand, map, args, n, trailing, nt, TC_NO_INDEX, true)) cand->scan = TC_SCAN_BACKWARD;
    else if (map[n] == last) return;
    else if (shape_only) cand->scan = TC_SCAN_OPEN;
    else {
        cand->scan = TC_SCAN_BACKWARD;
        cand->not_known |= ctx->opts.trailing_closures == TC_TRAILING_NOT_KNOWN;
        if (tc_match_and_check_candidate(ctx, cand, args, n, trailing, nt, expected)) return;
        cand->fail_reason = cand->fail_detail = NULL;
        cand->scan = TC_SCAN_FORWARD;
        cand->second_choice = true;
    }
}

bool tc_takes_arguments(TcContext *ctx, TcSpecCand *cand, const AstCallArg *args, uint32_t count,
                        const AstTrailingClosure *trailing, uint32_t trailing_count) {
    uint32_t *map = TC_SCRATCH_N(ctx, uint32_t, count + trailing_count + 1u);
    cand->mapping = map;
    const TcScan scan = cand->scan;
    choose_scan(ctx, cand, args, count, trailing, trailing_count, NULL, true);
    const bool takes = map_arguments(ctx, cand, map, args, count, trailing, trailing_count, false);
    cand->scan = scan;                                      /* that is chosen when the call is checked */
    return takes;
}

/* An argument for such a parameter is written as a value of the result. */
bool tc_written_autoclosure(const AstType *t) {
    for (; t && t->kind == TYPE_ATTRIBUTED; t = t->as.attributed.inner)
        for (uint32_t i = 0; i < t->as.attributed.attrs.count; ++i) {
            StrView name = t->as.attributed.attrs.items[i].name;
            if (sv_eq_cstr(name, "@autoclosure") || sv_eq_cstr(name, "autoclosure")) return true;
        }
    return false;
}

static TcType *argument_context(TcContext *ctx, const TcSpecCand *cand, uint32_t parameter, TcType *type) {
    const AstDecl *d = cand->declaration;
    bool lazy = cand->params[parameter].facts.autoclosure;
    if (!lazy && d && (d->kind == DECL_FUNC || d->kind == DECL_INIT || d->kind == DECL_SUBSCRIPT) &&
        parameter < d->as.func_decl.param_count)
        lazy = tc_written_autoclosure(d->as.func_decl.params[parameter].type);
    if (!lazy) return type;
    TcType *fn = tc_unwrap_alias(ctx, tc_resolve(ctx, type));
    return fn->kind == TC_TY_FUNC ? fn->as.func.ret : type;
}

bool tc_entails_bound(TcContext *ctx, const AstType *bound, StrView proto) {
    if (!bound) return false;
    if (bound->kind == TYPE_COMPOSITION) {
        for (uint32_t i = 0; i < bound->as.comp.type_count; ++i)
            if (tc_entails_bound(ctx, bound->as.comp.types[i], proto)) return true;
        return false;
    }
    const AstType *parts[16];
    uint32_t count = tc_bound_parts(ctx, bound, parts, 0, 16u);
    for (uint32_t i = 0; count > 1 && i < count; ++i)
        if (tc_entails_bound(ctx, parts[i], proto)) return true;
    if (count != 1 || parts[0]->kind != TYPE_NAMED) return false;
    StrView name = parts[0]->as.named.name.name;
    if (sv_eq(name, proto)) return true;
    if (sv_eq_cstr(proto, "Equatable") &&
        (sv_eq_cstr(name, "Comparable") || sv_eq_cstr(name, "Hashable"))) return true;
    if ((sv_eq_cstr(proto, "Encodable") || sv_eq_cstr(proto, "Decodable")) &&
        sv_eq_cstr(name, "Codable")) return true;
    if (sv_eq_cstr(proto, "Sequence") && sv_eq_cstr(name, "Collection")) return true;
    uint32_t idx = tc_find_typedef_idx(ctx, name);
    if (idx == TC_NO_INDEX && ctx->opts.sdk_v2) idx = tc_sdk_find_and_register_type(ctx, sv_from_cstr("Swift"), name);
    return tc_nominal_is_subtype_of(ctx, idx, proto, 0) || (idx != TC_NO_INDEX && tc_table_conforms(ctx, idx, proto));
}

/* A class bound such as R: Repository<Int> or K: KeyPath<Root, Value>. */
static bool superclass_bound(TcContext *ctx, const AstType *bound) {
    if (bound->kind != TYPE_NAMED || !bound->as.named.generic_arg_count) return false;
    TcNameRef named = {.tid = TC_NO_INDEX};
    if (!ctx->opts.image) named.tid = tc_find_typedef_idx(ctx, bound->as.named.name.name);
    else if (bound->as.named.base || !tc_lookup_type(ctx, bound->as.named.name.name, &named)) return false;
    return named.tid < ctx->typedef_count && ctx->typedefs[named.tid].kind == TC_NOM_CLASS &&
           (ctx->opts.image || ctx->typedefs[named.tid].ast_decl);
}

/* The table names the parameters of a library type without their bounds. */
static bool library_parameter(const TcContext *ctx, uint32_t id) {
    if (ctx->cur_owner_idx >= ctx->typedef_count) return false;
    const TcTypeDef *td = &ctx->typedefs[ctx->cur_owner_idx];
    if (td->is_builtin || td->ast_decl || !td->is_from_sdk) return false;
    for (uint32_t i = 0; i < td->gen_param_count; ++i) if (td->gen_params[i].id == id) return true;
    return false;
}

static uint32_t resolve_bound_def(TcContext *ctx, const TcSpecCand *cand, const AstType *bound) {
    if (!ctx->opts.image || !bound || bound->kind != TYPE_NAMED) return TC_NO_INDEX;
    if (!bound->as.named.base && sv_eq_cstr(bound->as.named.name.name, "AnyObject")) return TC_NO_INDEX;
    uint32_t saved_owner = ctx->cur_owner_idx;
    if (cand && cand->declared_in && cand->declared_in - 1u < ctx->typedef_count) ctx->cur_owner_idx = cand->declared_in - 1u;
    else if (cand && cand->is_member && cand->owner_type_idx < ctx->typedef_count) ctx->cur_owner_idx = cand->owner_type_idx;
    TcNameRef ref = {.tid = TC_NO_INDEX};
    TcType *owner = NULL;
    /* An imported constraint names types visible at the declaration.
     * Restore the caller's scope before checking the argument against it. */
    const uint32_t saved_file = ctx->cur_file;
    if (cand && cand->ext_file && tc_is_imported(cand->ext_file - 1u)) ctx->cur_file = cand->ext_file - 1u;
    bool found = tc_lookup_written_type(ctx, bound, &ref, &owner);
    ctx->cur_file = saved_file;
    ctx->cur_owner_idx = saved_owner;
    if (!found) return TC_NO_INDEX;
    /* A nested alias can supply its resolved type directly, without an entry
     * for the alias in the type table. Keep the declaration behind the name. */
    if (ref.alias) {
        const TcType *target = tc_unwrap_alias(ctx, tc_resolve(ctx, ref.alias));
        if (target->kind != TC_TY_NOMINAL) return TC_NO_INDEX;
        ref.tid = target->as.nominal.type_def_idx;
    }
    if (ref.tid >= ctx->typedef_count) return TC_NO_INDEX;
    /* A built-in placeholder can stand for an alias of several protocols.
     * Resolve it on the first call too, before checking its conformances. */
    const TcTypeDef *def = &ctx->typedefs[ref.tid];
    if (def->is_builtin && def->kind == TC_NOM_PROTOCOL && tc_image_id(ctx, ref.tid) == SDK_NONE) {
        const uint32_t idx = tc_image_type_in(ctx, def->module, def->name);
        if (idx != TC_NO_INDEX) ref.tid = idx;
    }
    const TcNomKind kind = ctx->typedefs[ref.tid].kind;
    if (kind != TC_NOM_PROTOCOL && kind != TC_NOM_CLASS) return TC_NO_INDEX;
    return ref.tid;
}

static bool excuses(TcContext *ctx, StrView protocol) {
    if (!ctx->opts.image || !tc_excuses(ctx, tc_image_named_def(ctx, protocol))) return false;
    ++ctx->missing_sendable;
    return true;
}

/* A requirement can force an integer literal to use a floating type.
 * Rank that choice like an explicit nondefault literal binding, while
 * leaving the variable open for other arguments to settle its type. */
static void float_literal_for_bound(TcContext *ctx, TcSpecCand *cand, uint32_t id) {
    tc_trail_push(ctx, id);
    ctx->tvars[id].lit_kind = TC_LIT_FLOAT;
    cand->cost += tc_literal_cost(ctx, false, 1);
}

static bool satisfies_bound(TcContext *ctx, TcSpecCand *cand, TcType *t, const AstType *bound, bool opened) {
    if (!bound) return true;
    if (bound->kind == TYPE_COMPOSITION) {
        for (uint32_t i = 0; i < bound->as.comp.type_count; ++i)
            if (!satisfies_bound(ctx, cand, t, bound->as.comp.types[i], opened)) return false;
        return true;
    }
    /* ~Copyable takes a default requirement away and adds none, and `some Any` asks for nothing. */
    if (bound->kind == TYPE_SUPPRESSED || bound->kind == TYPE_ANY) return true;
    const AstType *parts[16];
    uint32_t count = tc_bound_parts(ctx, bound, parts, 0, 16u);
    for (uint32_t i = 0; count > 1 && i < count; ++i)
        if (!satisfies_bound(ctx, cand, t, parts[i], opened)) return false;
    if (count > 1) return true;
    if (count) bound = parts[0];
    if (bound->kind != TYPE_NAMED)
        return fail_candidate(cand, "type_mismatch", "invalid generic conformance requirement");
    StrView proto = bound->as.named.name.name;
    t = tc_resolve(ctx, t);
    /* What a @preconcurrency declaration says about Sendable only gives warnings. */
    if (sv_eq_cstr(proto, "Sendable") || sv_eq_cstr(proto, "SendableMetatype")) {
        const AstDecl *d = cand->declaration;
        for (uint32_t i = 0; d && i < d->attrs.count; ++i)
            if (sv_eq_cstr(d->attrs.items[i].name, "@preconcurrency")) return true;
    }
    if (t->kind == TC_TY_VAR) {
        uint32_t var_id = t->as.var.id;
        switch (ctx->tvars[var_id].lit_kind) {
            case TC_LIT_INT:
                t = sv_eq_cstr(proto, "FloatingPoint") ? tc_mk_double(ctx) : tc_mk_int(ctx);
                if (ctx->opts.image && t->kind == TC_TY_PRIM && t->as.prim != TC_PRIM_DOUBLE &&
                    !tc_check_type_conforms(ctx, t, proto, 0) &&
                    tc_check_type_conforms(ctx, tc_mk_double(ctx), proto, 0))
                    t = tc_mk_double(ctx);
                if (t->kind == TC_TY_PRIM && t->as.prim == TC_PRIM_DOUBLE)
                    float_literal_for_bound(ctx, cand, var_id);
                break;
            case TC_LIT_FLOAT: t = tc_mk_double(ctx); break;
            case TC_LIT_STRING: t = tc_mk_string(ctx); break;
            default: break;
        }
    }
    /* Where Item == String the text of an Item is that of a String. */
    if (t->kind == TC_TY_GEN_PARAM && !ctx->opts.image) t = tc_apply_body_eqs(ctx, t);
    uint32_t bound_def = resolve_bound_def(ctx, cand, bound);
    if (t->kind == TC_TY_GEN_PARAM && !sv_eq_cstr(proto, "Copyable")) {
        if (ctx->opts.image && !(bound_def != TC_NO_INDEX ? tc_image_conforms_to_def(ctx, t, bound_def)
                                                           : tc_image_conforms_to(ctx, t, proto)))
            return excuses(ctx, proto) || fail_candidate(cand, "type_mismatch", tc_arena_printf(&ctx->arena,
                "generic parameter '%s' must conform to '%.*s'", tc_ty_str(ctx, t), (int)proto.len, proto.ptr));
        for (uint32_t i = 0; i < ctx->active_gen_count && !ctx->opts.image; ++i) {
            TcGenParamInfo gp = ctx->active_gens[i];
            if (gp.id == t->as.gen_param.id && !tc_entails_bound(ctx, gp.constraint, proto) &&
                !library_parameter(ctx, gp.id))
                return FAIL_CANDIDATE(cand, "type_mismatch",
                    "generic parameter '%s' must conform to '%.*s'", tc_ty_str(ctx, t),
                    (int)proto.len, proto.ptr);
        }
    }
    /* A member accessed through a protocol value or its metatype opens the receiver.
     * Test a requirement on that Self against the protocols of the dynamic type. */
    if (ctx->opts.image && cand->is_member && t == cand->self_type && t->kind == TC_TY_NOMINAL &&
        t->as.nominal.type_def_idx < ctx->typedef_count &&
        ctx->typedefs[t->as.nominal.type_def_idx].kind == TC_NOM_PROTOCOL) opened = true;
    if (opened && sv_eq_cstr(proto, "AnyObject")) {
        if (tc_image_holds_object(ctx, t)) return true;
    } else if (opened && t->kind == TC_TY_NOMINAL &&
               (bound_def != TC_NO_INDEX ? tc_image_is_kind_of_def(ctx, t->as.nominal.type_def_idx, bound_def)
                                         : tc_image_is_kind_of(ctx, t->as.nominal.type_def_idx, proto))) return true;
    if (bound_def != TC_NO_INDEX
            ? tc_image_conforms_to_def(ctx, t, bound_def) &&
              (ctx->typedefs[bound_def].kind == TC_NOM_CLASS || tc_satisfy_associated_types(ctx, t, proto))
            : tc_check_type_conforms(ctx, t, proto, 0) && tc_satisfy_associated_types(ctx, t, proto)) return true;
    for (uint32_t e = 0; e < ctx->body_eq_count; ++e) {
        if (!tc_type_same(ctx, tc_resolve(ctx, ctx->body_eqs[e].replacement), t)) continue;
        TcType *g = tc_mk_gen(ctx, sv_empty(), ctx->body_eqs[e].gen_id);
        if (bound_def != TC_NO_INDEX
                ? tc_image_conforms_to_def(ctx, g, bound_def)
                : tc_check_type_conforms(ctx, g, proto, 0)) return true;
    }
    if (excuses(ctx, proto)) return true;
    /* The table lists no conformance with a condition, so for a generic
     * library type a missing one says nothing. */
    if (!ctx->opts.image && ctx->opts.sdk_v2 && t->kind == TC_TY_NOMINAL && t->as.nominal.type_arg_count &&
        t->as.nominal.type_def_idx < ctx->typedef_count && !sv_eq_cstr(proto, "Sendable")) {
        const TcTypeDef *td = &ctx->typedefs[t->as.nominal.type_def_idx];
        uint32_t p = tc_find_typedef_idx(ctx, proto);
        if (!td->is_builtin && !td->ast_decl && td->kind != TC_NOM_PROTOCOL &&
            (p == TC_NO_INDEX || !ctx->typedefs[p].ast_decl)) {
            cand->saw_unknown = true;
            return true;
        }
    }
    return FAIL_CANDIDATE(cand, "type_mismatch",
        "type '%s' does not conform to required protocol '%.*s'", tc_ty_str(ctx, t),
        (int)proto.len, proto.ptr);
}

/* A requirement of `each T` is one of every element. */
static void add_round(TcContext *ctx, const TcSpecCand *cand, TcRequirement *reqs, uint32_t *count, TcRequirement r) {
    TcSubst all, one;
    if (!tc_pack_elements(ctx, cand, r.lhs, r.equal, &all)) {
        reqs[(*count)++] = r;
        return;
    }
    for (uint32_t i = 0; tc_pack_round(ctx, r.lhs, r.equal, &all, i, &one); ++i)
        reqs[(*count)++] = (TcRequirement){.lhs = tc_subst(ctx, r.lhs, &one, 0), .bound = r.bound,
                                           .equal = r.equal ? tc_subst(ctx, r.equal, &one, 0) : NULL};
}

static void add_where(TcContext *ctx, const TcSpecCand *cand, TcRequirement *reqs, uint32_t *count,
                      const AstWhereClause *wc) {
    if (!wc) return;
    for (uint32_t i = 0; i < wc->req_count; ++i) {
        const AstGenericReq *req = &wc->reqs[i];
        TcRequirement r = {0};
        if (req->kind != REQ_SAME_TYPE) tc_find_bound(ctx, req->rhs);
        r.lhs = tc_repeated(tc_resolve_ast_type(ctx, req->lhs));
        if (req->kind == REQ_SAME_TYPE) r.equal = tc_repeated(tc_resolve_ast_type(ctx, req->rhs));
        else r.bound = req->rhs;
        add_round(ctx, cand, reqs, count, r);
    }
}

/* Notes the parameters of the declaration that one side of an equality names. */
static void note_equated(TcContext *ctx, TcSpecCand *cand, TcSubst *sub, TcType *side) {
    side = tc_resolve(ctx, side);
    if (side->kind != TC_TY_GEN_PARAM) return;
    for (uint32_t i = 0; i < sub->count; ++i)
        if (sub->pairs[i].gen_id == side->as.gen_param.id) sub->equated |= UINT64_C(1) << i;
    for (uint32_t i = 0; i < cand->gen_param_count; ++i)
        if (cand->gen_params[i].id == side->as.gen_param.id) cand->equated |= UINT64_C(1) << i;
}

/* Line(.often) for init(_: S) of struct Line<S> where S: Plan: the member is one that Plan has. The
 * bounds that a library type states in its where clause are also among the rules, which check them. */
static void open_library_bounds(TcContext *ctx, const TcSpecCand *cand, const TcSubst *sub) {
    if (!cand->rules || !cand->is_member || cand->owner_type_idx >= ctx->typedef_count) return;
    const TcTypeDef *td = &ctx->typedefs[cand->owner_type_idx];
    const AstDecl *type = !td->ast_decl && td->image_id ? sdk_ast(ctx->opts.image, td->image_id) : NULL;
    if (!type || (type->kind != DECL_STRUCT && type->kind != DECL_CLASS && type->kind != DECL_ENUM && type->kind != DECL_ACTOR)) return;
    const AstWhereClause *where = &type->as.type_decl.where_clause;
    for (uint32_t k = 0; k < where->req_count; ++k) {
        const AstGenericReq *r = &where->reqs[k];
        if (r->kind != REQ_CONFORM || !r->lhs || r->lhs->kind != TYPE_NAMED || r->lhs->as.named.base) continue;
        for (uint32_t i = 0; i < cand->owner_gen_param_count; ++i) {
            if (!sv_eq(cand->owner_gen_params[i].name, r->lhs->as.named.name.name)) continue;
            TcType *open = tc_subst_lookup(sub, cand->owner_gen_params[i].id);
            open = open ? tc_resolve(ctx, open) : NULL;
            if (!open || open->kind != TC_TY_VAR || ctx->tvars[open->as.var.id].constraint) continue;
            tc_trail_push(ctx, open->as.var.id);
            ctx->tvars[open->as.var.id].constraint = r->rhs;
        }
    }
}

/* What a Box<Self> in the signature of a generic member asks of Self, or a Box<T> of a parameter of the type around it. The
 * parameters of the member itself have it among their bounds (tc_imply_bounds). `reqs` NULL: only counts. */
static uint32_t signature_bounds(TcContext *ctx, const TcSpecCand *cand, TcType *type, TcRequirement *reqs, uint32_t n, unsigned depth) {
    type = type && depth < 8u ? tc_resolve(ctx, type) : NULL;
    if (!type) return n;
    switch (type->kind) {
        case TC_TY_ARRAY: case TC_TY_OPTIONAL: case TC_TY_SET: case TC_TY_METATYPE:
            return signature_bounds(ctx, cand, type->as.inner, reqs, n, depth + 1u);
        case TC_TY_DICT:
            n = signature_bounds(ctx, cand, type->as.dict.key, reqs, n, depth + 1u);
            return signature_bounds(ctx, cand, type->as.dict.val, reqs, n, depth + 1u);
        case TC_TY_TUPLE:
            for (uint32_t i = 0; i < type->as.tuple.count; ++i)
                n = signature_bounds(ctx, cand, type->as.tuple.elems[i].type, reqs, n, depth + 1u);
            return n;
        case TC_TY_FUNC:
            for (uint32_t i = 0; i < type->as.func.param_count; ++i)
                n = signature_bounds(ctx, cand, type->as.func.params[i].type, reqs, n, depth + 1u);
            return signature_bounds(ctx, cand, type->as.func.ret, reqs, n, depth + 1u);
        case TC_TY_NOMINAL: break;
        default: return n;
    }
    const uint32_t tid = type->as.nominal.type_def_idx;
    for (uint32_t i = 0; tid < ctx->typedef_count && i < type->as.nominal.type_arg_count; ++i) {
        TcType *arg = tc_resolve(ctx, type->as.nominal.type_args[i]);
        n = signature_bounds(ctx, cand, arg, reqs, n, depth + 1u);
        const TcTypeDef *td = &ctx->typedefs[tid];
        const AstType *bound = td->ast_decl && td->kind != TC_NOM_TYPEALIAS && i < td->gen_param_count ? td->gen_params[i].constraint : NULL;
        bool outer = arg->kind == TC_TY_NOMINAL && sv_eq_cstr(arg->as.nominal.name, "Self") && !arg->as.nominal.module.len;
        for (uint32_t k = 0; arg->kind == TC_TY_GEN_PARAM && k < cand->owner_gen_param_count; ++k)
            outer |= cand->owner_gen_params[k].id == arg->as.gen_param.id;
        if (!bound || !outer) continue;
        if (reqs) reqs[n] = (TcRequirement){.lhs = arg, .bound = bound};
        ++n;
    }
    return n;
}

static uint32_t implied_bounds(TcContext *ctx, const TcSpecCand *cand, TcRequirement *reqs, uint32_t n) {
    for (uint32_t i = 0; i < cand->param_count; ++i) n = signature_bounds(ctx, cand, cand->params[i].type, reqs, n, 0);
    return signature_bounds(ctx, cand, cand->ret_type, reqs, n, 0);
}

static bool tuple_label_eq(StrView a, StrView b) {
    bool ae = !a.len || sv_eq_cstr(a, "_"), be = !b.len || sv_eq_cstr(b, "_");
    return ae && be ? true : (!ae && !be && sv_eq(a, b));
}

static bool has_tuple_type(TcContext *ctx, TcType *t, unsigned depth) {
    if (!t || depth > 16u) return false;
    t = tc_unwrap_alias(ctx, tc_resolve(ctx, t));
    switch (t->kind) {
        case TC_TY_TUPLE: return true;
        case TC_TY_OPTIONAL: case TC_TY_ARRAY: case TC_TY_SET: case TC_TY_METATYPE:
            return has_tuple_type(ctx, t->as.inner, depth + 1u);
        case TC_TY_DICT:
            return has_tuple_type(ctx, t->as.dict.key, depth + 1u) ||
                   has_tuple_type(ctx, t->as.dict.val, depth + 1u);
        case TC_TY_FUNC:
            for (uint32_t i = 0; i < t->as.func.param_count; ++i)
                if (has_tuple_type(ctx, t->as.func.params[i].type, depth + 1u)) return true;
            return has_tuple_type(ctx, t->as.func.ret, depth + 1u);
        case TC_TY_NOMINAL:
            for (uint32_t i = 0; i < t->as.nominal.type_arg_count; ++i)
                if (has_tuple_type(ctx, t->as.nominal.type_args[i], depth + 1u)) return true;
            return false;
        default: return false;
    }
}

static bool same_tuple_labels(TcContext *ctx, TcType *a, TcType *b, unsigned depth) {
    if (!a || !b || depth > 24u) return true;
    a = tc_unwrap_alias(ctx, tc_resolve(ctx, a));
    b = tc_unwrap_alias(ctx, tc_resolve(ctx, b));
    if (ctx->opts.image) {
        if (a->kind == TC_TY_GEN_PARAM) a = tc_unwrap_alias(ctx, tc_body_type(ctx, a));
        if (b->kind == TC_TY_GEN_PARAM) b = tc_unwrap_alias(ctx, tc_body_type(ctx, b));
    }
    if (a == b || a->kind != b->kind) return true;
    switch (a->kind) {
        case TC_TY_TUPLE:
            if (a->as.tuple.count != b->as.tuple.count) return false;
            for (uint32_t i = 0; i < a->as.tuple.count; ++i) {
                if (!tuple_label_eq(a->as.tuple.elems[i].label, b->as.tuple.elems[i].label)) return false;
                if (!same_tuple_labels(ctx, a->as.tuple.elems[i].type, b->as.tuple.elems[i].type, depth + 1u)) return false;
            }
            return true;
        case TC_TY_OPTIONAL: case TC_TY_ARRAY: case TC_TY_SET: case TC_TY_METATYPE:
            return same_tuple_labels(ctx, a->as.inner, b->as.inner, depth + 1u);
        case TC_TY_DICT:
            return same_tuple_labels(ctx, a->as.dict.key, b->as.dict.key, depth + 1u) &&
                   same_tuple_labels(ctx, a->as.dict.val, b->as.dict.val, depth + 1u);
        case TC_TY_FUNC:
            if (a->as.func.param_count != b->as.func.param_count) return true;
            for (uint32_t i = 0; i < a->as.func.param_count; ++i)
                if (!same_tuple_labels(ctx, a->as.func.params[i].type, b->as.func.params[i].type, depth + 1u)) return false;
            return same_tuple_labels(ctx, a->as.func.ret, b->as.func.ret, depth + 1u);
        case TC_TY_NOMINAL:
            if (a->as.nominal.type_def_idx != b->as.nominal.type_def_idx ||
                a->as.nominal.type_arg_count != b->as.nominal.type_arg_count) return true;
            for (uint32_t i = 0; i < a->as.nominal.type_arg_count; ++i)
                if (!same_tuple_labels(ctx, a->as.nominal.type_args[i], b->as.nominal.type_args[i], depth + 1u)) return false;
            return true;
        default: return true;
    }
}

static TcType *project_raw(TcContext *ctx, const TcSubst *sub, TcType *ty, bool *from_array, unsigned depth) {
    if (!ty || depth > 16u) return NULL;
    ty = tc_unwrap_alias(ctx, tc_resolve(ctx, ty));
    if (ty->kind != TC_TY_GEN_PARAM) return tc_subst(ctx, ty, sub, 0);
    uint32_t id = ty->as.gen_param.id;
    const TcGenSlot *slot = id < ctx->gen_slot_cap ? &ctx->gen_slots[id] : NULL;
    if (slot && slot->projection) {
        TcType *base = project_raw(ctx, sub, slot->projection->base, from_array, depth + 1u);
        if (!base) return NULL;
        base = tc_unwrap_alias(ctx, tc_resolve(ctx, base));
        if (base->kind == TC_TY_ARRAY ||
            (base->kind == TC_TY_NOMINAL && sv_eq_cstr(base->as.nominal.name, "Array"))) {
            *from_array = true;
            if (!sv_eq_cstr(slot->projection->member, "Element")) return NULL;
            return base->kind == TC_TY_ARRAY ? base->as.inner
                 : base->as.nominal.type_arg_count == 1u ? base->as.nominal.type_args[0] : NULL;
        }
        if (base->kind == TC_TY_VAR || base->kind == TC_TY_ERROR || tc_type_has_unknown(ctx, base, 0))
            return NULL;
        return tc_project_type(ctx, base, slot->projection->member);
    }
    TcType *bound = tc_subst_lookup(sub, id);
    return bound ? tc_resolve(ctx, bound) : ty;
}

typedef struct RawEq { TcType *lhs; TcType *rhs; } RawEq;

static bool constrain_signature(TcContext *ctx, TcSpecCand *cand, TcSubst *sub,
                                TcRequirement **requirements, uint32_t *count,
                                RawEq **raw_eqs, uint32_t *raw_eq_count) {
    const AstDecl *d = cand->declaration;
    const AstWhereClause *fn = d && (d->kind == DECL_FUNC || d->kind == DECL_INIT ||
        d->kind == DECL_SUBSCRIPT) ? &d->as.func_decl.where_clause : NULL;
    const AstWhereClause *ext = cand->extension_where;
    const AstWhereClause *conformance = cand->conformance_where;
    const AstWhereClause *owner = NULL;
    if (cand->is_member && cand->owner_type_idx < ctx->typedef_count) {
        const AstDecl *type = ctx->typedefs[cand->owner_type_idx].ast_decl;
        if (!type && cand->is_init && ctx->opts.image) type = sdk_ast(ctx->opts.image, tc_image_id(ctx, cand->owner_type_idx));
        if (type && type->kind != DECL_TYPEALIAS) owner = &type->as.type_decl.where_clause;
    }
    uint32_t capacity = (fn ? fn->req_count : 0) + (ext ? ext->req_count : 0) +
                        (owner ? owner->req_count : 0) + (conformance ? conformance->req_count : 0) + sub->count;
    if (cand->packs) capacity *= tc_longest_pack(cand) + 1u;
    const bool implies = ctx->opts.image && cand->is_member && !cand->image_id && d && (cand->gen_param_count || (fn && fn->req_count));
    if (implies) capacity += implied_bounds(ctx, cand, NULL, 0);
    const AstWhereClause *ret_where = NULL;
    uint32_t ret_tid = TC_NO_INDEX;
    TcType *ret_nom = NULL;
    if (cand->ret_type && cand->gen_param_count) {
        TcType *rt = tc_resolve(ctx, cand->ret_type);
        if (rt && rt->kind == TC_TY_NOMINAL && rt->as.nominal.type_arg_count &&
            rt->as.nominal.type_def_idx < ctx->typedef_count) {
            const TcTypeDef *rtd = &ctx->typedefs[rt->as.nominal.type_def_idx];
            const AstDecl *rd = rtd->ast_decl ? rtd->ast_decl
                : (ctx->opts.image && rtd->image_id ? sdk_ast(ctx->opts.image, rtd->image_id) : NULL);
            if (rd && rd->kind != DECL_TYPEALIAS && rtd->kind != TC_NOM_PROTOCOL &&
                rd->as.type_decl.where_clause.req_count) {
                ret_nom = rt;
                ret_tid = rt->as.nominal.type_def_idx;
                ret_where = &rd->as.type_decl.where_clause;
                capacity += ret_where->req_count;
            }
        }
    }
    TcRequirement *reqs = capacity ? TC_SCRATCH_N(ctx, TcRequirement, capacity) : NULL;
    *requirements = reqs;
    uint32_t n = 0;
    for (unsigned group = 0; group < 2; ++group) {
        TcGenParamInfo *gps = group ? cand->gen_params : cand->owner_gen_params;
        uint32_t size = group ? cand->gen_param_count : cand->owner_gen_param_count;
        for (uint32_t i = 0; i < size; ++i) {
            if (!gps[i].constraint) continue;
            if (tc_subst_lookup(sub, gps[i].id))
                reqs[n++] = (TcRequirement){.lhs = tc_mk_gen(ctx, gps[i].name, gps[i].id), .bound = gps[i].constraint};
        }
    }
    if (implies) n = implied_bounds(ctx, cand, reqs, n);
    if (capacity > sub->count) {
        TcGenParamInfo caller_gens[64];
        uint32_t caller_gen_count = 0;
        const bool hide_caller_gens = cand->is_member && cand->owner_type_idx < ctx->typedef_count &&
                                      !ctx->typedefs[cand->owner_type_idx].is_local;
        if (hide_caller_gens) {
            caller_gen_count = ctx->active_gen_count;
            if (caller_gen_count) memcpy(caller_gens, ctx->active_gens, caller_gen_count * sizeof(caller_gens[0]));
            ctx->active_gen_count = 0;
        }
        uint32_t saved = tc_push_gen_params(ctx, cand->owner_gen_params, cand->owner_gen_param_count);
        TcType *self = ctx->cur_self_type;
        uint32_t lexical = ctx->cur_owner_idx;
        const TcImageRules *around = ctx->body_rules;
        if (cand->rules) ctx->body_rules = cand->rules;
        /* What `extension Box where Element == Int` or a caller's `some Sequence<T>` says of Element holds in its bodies,
         * but a callee (member or free function) has an Element of its own. */
        TcSubstPair equal[sizeof(ctx->body_eqs) / sizeof(ctx->body_eqs[0])];
        const uint32_t equal_count = ctx->body_eq_count;
        if (equal_count) memcpy(equal, ctx->body_eqs, equal_count * sizeof(equal[0]));
        if (equal_count) ctx->body_eq_count = 0;
        /* Resolve a generic member's aliases in its declaration context.
         * For Box<T>.Item = T, using Box<P.Item?> here would substitute
         * the caller's P.Item a second time when applying the signature. */
        TcType *decl_self = cand->self_type;
        if (owner && cand->owner_gen_param_count && ctx->typedefs[cand->owner_type_idx].kind != TC_NOM_PROTOCOL)
            decl_self = tc_build_owner_self_type(ctx, &ctx->typedefs[cand->owner_type_idx], cand->owner_type_idx);
        ctx->cur_self_type = decl_self;
        /* `protocol P: Q where Item: R` names its own associated type. */
        if (owner && ctx->typedefs[cand->owner_type_idx].kind == TC_NOM_PROTOCOL)
            ctx->cur_self_type = tc_build_owner_self_type(ctx, &ctx->typedefs[cand->owner_type_idx], cand->owner_type_idx);
        bool in_extension = ctx->in_extension;
        ctx->cur_owner_idx = cand->is_member ? cand->owner_type_idx : lexical;
        if (cand->is_member) ctx->in_extension = false;
        /* The superclass can name types imported only by its declaring file. */
        uint32_t saved_file = ctx->cur_file;
        if (owner && ctx->typedefs[cand->owner_type_idx].ast_decl)
            ctx->cur_file = ctx->typedefs[cand->owner_type_idx].file;
        if (owner) tc_note_bounds(ctx, owner);
        add_where(ctx, cand, reqs, &n, owner);
        ctx->cur_file = saved_file;
        if (cand->is_member) ctx->in_extension = ext != NULL;
        ctx->cur_self_type = decl_self;
        if (conformance) tc_note_bounds(ctx, conformance);
        add_where(ctx, cand, reqs, &n, conformance);
        /* Resolve nested aliases against the declaring parameters. The substitution below
         * specializes them once, even when a receiver argument mentions a caller's
         * associated type with the same name as an alias on the receiver. */
        if (ctx->opts.image && cand->owner_gen_param_count && cand->owner_type_idx < ctx->typedef_count &&
            cand->self_type && cand->self_type->kind == TC_TY_NOMINAL &&
            cand->self_type->as.nominal.type_def_idx == cand->owner_type_idx && !cand->default_protocol)
            ctx->cur_self_type = tc_build_owner_self_type(ctx, &ctx->typedefs[cand->owner_type_idx], cand->owner_type_idx);
        /* Resolve the default's associated names in its declaring protocol
         * before substituting the receiver's concrete witnesses. */
        TcGenParamInfo saved_gens[64];
        uint32_t saved_gen_count = 0;
        if (cand->default_protocol) {
            uint32_t proto = cand->default_protocol - 1u;
            /* Caller generic parameters must not shadow the protocol's own
             * associated types in its extension/method where clauses. */
            saved_gen_count = ctx->active_gen_count;
            if (saved_gen_count) memcpy(saved_gens, ctx->active_gens, saved_gen_count * sizeof(saved_gens[0]));
            ctx->active_gen_count = 0;
            ctx->cur_self_type = tc_build_owner_self_type(ctx, &ctx->typedefs[proto], proto);
            /* Failure in `extension Publisher where Failure == Never` is that of the
             * protocol, also beside a type of this module that is called Failure. */
            if (!ctx->typedefs[proto].ast_decl)
                tc_push_gen_params(ctx, ctx->typedefs[proto].gen_params, ctx->typedefs[proto].gen_param_count);
        }
        const AstWhereClause *saved_self_where = ctx->self_where;
        if (cand->ext_file) ctx->cur_file = cand->ext_file - 1u;
        if (ext) { ctx->self_where = ext; tc_note_bounds(ctx, ext); }
        add_where(ctx, cand, reqs, &n, ext);
        tc_push_gen_params(ctx, cand->gen_params, cand->gen_param_count);
        tc_push_packs(ctx, cand);
        if (fn) {
            uint32_t saved_eqs = ctx->body_eq_count, saved_homes = ctx->bound_home_count, saved_assumed = ctx->assumed_count;
            uint32_t saved_ag = ctx->active_gen_count;
            const AstType *saved_b[64];
            for (uint32_t bi = 0; bi < saved_ag && bi < 64u; ++bi) saved_b[bi] = ctx->active_gens[bi].constraint;
            bool was_silent = ctx->silent, was_err = ctx->spec_had_error;
            ctx->silent = true;
            tc_assume_signature(ctx, cand->params, cand->param_count, cand->ret_type, true);
            ctx->silent = was_silent;
            ctx->spec_had_error = was_err;
            tc_note_bounds(ctx, fn);
            uint32_t assume_eqs = ctx->body_eq_count;
            ctx->body_eq_count = saved_eqs;
            add_where(ctx, cand, reqs, &n, fn);
            ctx->body_eq_count = assume_eqs;
            ctx->active_gen_count = saved_ag;
            for (uint32_t bi = 0; bi < saved_ag && bi < 64u; ++bi) ctx->active_gens[bi].constraint = saved_b[bi];
            ctx->body_eq_count = saved_eqs;
            ctx->bound_home_count = saved_homes;
            ctx->assumed_count = saved_assumed;
        }
        if (ret_where) {
            const TcTypeDef *rtd = &ctx->typedefs[ret_tid];
            TcSubst rsub = {.self_type = ret_nom};
            for (uint32_t i = 0; i < ret_nom->as.nominal.type_arg_count && i < rtd->gen_param_count; ++i)
                tc_subst_add(&rsub, rtd->gen_params[i].id, ret_nom->as.nominal.type_args[i]);
            TcTypeScope rscope;
            bool was_silent = ctx->silent, was_err = ctx->spec_had_error;
            uint32_t saved_rfile = ctx->cur_file;
            ctx->silent = true;
            if (rtd->ast_decl) ctx->cur_file = rtd->file;
            tc_enter_type(ctx, ret_tid, &rscope);
            for (uint32_t i = 0; i < ret_where->req_count; ++i) {
                const AstGenericReq *req = &ret_where->reqs[i];
                if (req->kind != REQ_SAME_TYPE || !req->lhs || !req->rhs ||
                    req->lhs->kind == TYPE_SELF || req->rhs->kind == TYPE_SELF) continue;
                ctx->spec_had_error = false;
                TcType *lhs = tc_subst(ctx, tc_repeated(tc_resolve_ast_type(ctx, req->lhs)), &rsub, 0);
                TcType *rhs = tc_subst(ctx, tc_repeated(tc_resolve_ast_type(ctx, req->rhs)), &rsub, 0);
                if (ctx->spec_had_error || !lhs || !rhs || lhs->kind == TC_TY_ERROR || rhs->kind == TC_TY_ERROR) continue;
                reqs[n++] = (TcRequirement){.lhs = lhs, .equal = rhs, .implied = true};
            }
            tc_leave_type(ctx, &rscope);
            ctx->cur_file = saved_rfile;
            ctx->silent = was_silent;
            ctx->spec_had_error = was_err;
        }
        ctx->self_where = saved_self_where;
        ctx->cur_file = saved_file;
        if (cand->default_protocol) {
            ctx->active_gen_count = saved_gen_count;
            if (saved_gen_count) memcpy(ctx->active_gens, saved_gens, saved_gen_count * sizeof(saved_gens[0]));
        }
        tc_pop_gen_params(ctx, saved);
        if (hide_caller_gens) {
            ctx->active_gen_count = caller_gen_count;
            if (caller_gen_count) memcpy(ctx->active_gens, caller_gens, caller_gen_count * sizeof(caller_gens[0]));
        }
        ctx->cur_self_type = self;
        ctx->cur_owner_idx = lexical;
        ctx->body_rules = around;
        if (equal_count) memcpy(ctx->body_eqs, equal, equal_count * sizeof(equal[0]));
        if (equal_count) ctx->body_eq_count = equal_count;
        ctx->in_extension = in_extension;
    }
    uint32_t extra = 0;
    const AstType *parts[16];
    StrView names[TC_MAX_PRIMARY];
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t split = tc_bound_parts(ctx, reqs[i].bound, parts, 0, 16u);
        for (uint32_t k = 0; k < split; ++k)
            extra += superclass_bound(ctx, parts[k]) ? 1u : tc_primary_names(ctx, parts[k], names);
    }
    if (extra) {
        TcRequirement *expanded = TC_SCRATCH_N(ctx, TcRequirement, (size_t)n + extra);
        memcpy(expanded, reqs, n * sizeof(*reqs));
        uint32_t saved = tc_push_gen_params(ctx, cand->owner_gen_params, cand->owner_gen_param_count);
        tc_push_gen_params(ctx, cand->gen_params, cand->gen_param_count);
        tc_push_packs(ctx, cand);
        /* Caller body equalities must not resolve a callee parameter's own projection (e.g. self-recursive calls). */
        TcSubstPair equal[sizeof(ctx->body_eqs) / sizeof(ctx->body_eqs[0])];
        const uint32_t equal_count = ctx->body_eq_count;
        if (equal_count) memcpy(equal, ctx->body_eqs, equal_count * sizeof(equal[0]));
        if (equal_count) ctx->body_eq_count = 0;
        uint32_t direct = n;
        for (uint32_t i = 0; i < direct; ++i) {
            uint32_t split = tc_bound_parts(ctx, reqs[i].bound, parts, 0, 16u);
            for (uint32_t k = 0; k < split; ++k) {
                if (superclass_bound(ctx, parts[k])) {
                    expanded[n++] = (TcRequirement){.lhs = reqs[i].lhs, .super = tc_resolve_ast_type(ctx, parts[k])};
                    continue;
                }
                uint32_t primary = tc_primary_names(ctx, parts[k], names);
                for (uint32_t p = 0; p < primary; ++p) {
                    TcType *member = tc_project_type(ctx, reqs[i].lhs, names[p]);
                    if (!member) {
                        if (equal_count) memcpy(ctx->body_eqs, equal, equal_count * sizeof(equal[0]));
                        if (equal_count) ctx->body_eq_count = equal_count;
                        tc_pop_gen_params(ctx, saved);
                        return fail_candidate(cand, "type_mismatch", "missing associated type");
                    }
                    TcType *saved_self = ctx->cur_self_type;
                    uint32_t saved_owner = ctx->cur_owner_idx;
                    uint32_t saved_file = ctx->cur_file;
                    if (cand->is_member && cand->owner_type_idx < ctx->typedef_count) {
                        ctx->cur_owner_idx = cand->owner_type_idx;
                        ctx->cur_self_type = cand->self_type ? cand->self_type
                            : tc_build_owner_self_type(ctx, &ctx->typedefs[cand->owner_type_idx], cand->owner_type_idx);
                    }
                    if (cand->ext_file) ctx->cur_file = cand->ext_file - 1u;
                    TcType *fixed = tc_resolve_bound_type(ctx, parts[k], parts[k]->as.named.generic_args[p]);
                    ctx->cur_self_type = saved_self;
                    ctx->cur_owner_idx = saved_owner;
                    ctx->cur_file = saved_file;
                    TcSubst elements;
                    if (tc_pack_elements(ctx, cand, fixed, NULL, &elements)) {
                        cand->saw_unknown = true;     /* `each T: Sequence<each U>` */
                        continue;
                    }
                    expanded[n++] = (TcRequirement){.lhs = member, .equal = fixed};
                }
            }
        }
        if (equal_count) memcpy(ctx->body_eqs, equal, equal_count * sizeof(equal[0]));
        if (equal_count) ctx->body_eq_count = equal_count;
        tc_pop_gen_params(ctx, saved);
        *requirements = reqs = expanded;
    }
    *count = n;
    cand->constrained = n != 0;
    cand->demands = reqs;
    cand->demand_count = n;
    if (raw_eqs) *raw_eqs = NULL;
    if (raw_eq_count) *raw_eq_count = 0;
    if (!tc_bind_projections(ctx, sub, false)) return false;
    RawEq *saved_eqs = NULL;
    uint32_t saved_eq_n = 0;
    for (uint32_t i = 0; i < n; ++i) {
        TcRequirement *r = &reqs[i];
        if (r->equal) {
            note_equated(ctx, cand, sub, r->lhs);
            note_equated(ctx, cand, sub, r->equal);
        }
        /* The rules from the image state each equality in types; the clause only has names. */
        if (cand->rules && r->equal && !r->implied) continue;
        TcType *orig_lhs = r->lhs, *orig_rhs = r->equal;
        r->lhs = tc_subst(ctx, r->lhs, sub, 0);
        if (r->equal) {
            if (raw_eqs && (has_tuple_type(ctx, orig_lhs, 0) || has_tuple_type(ctx, orig_rhs, 0))) {
                if (!saved_eqs) saved_eqs = TC_SCRATCH_N(ctx, RawEq, n);
                saved_eqs[saved_eq_n++] = (RawEq){orig_lhs, orig_rhs};
            }
            r->equal = tc_subst(ctx, r->equal, sub, 0);
            /* A same-type requirement can choose a nondefault literal type in the receiver. */
            if (!tc_unify(ctx, r->lhs, r->equal, ctx->opts.image ? &cand->cost : NULL))
                return fail_candidate(cand, "type_mismatch", "unsatisfied same-type requirement");
        } else if (r->super) {
            r->super = tc_subst(ctx, r->super, sub, 0);
        } else {
            TcType *subject = tc_resolve(ctx, r->lhs);
            if (subject->kind == TC_TY_VAR) {
                uint32_t id = subject->as.var.id;
                tc_trail_push(ctx, id);
                ctx->tvars[id].constraint = r->bound;
            }
        }
    }
    if (raw_eqs) *raw_eqs = saved_eqs;
    if (raw_eq_count) *raw_eq_count = saved_eq_n;
    open_library_bounds(ctx, cand, sub);
    return true;
}

/* A call that can mean several overloads has no declaration, but it is known what they share. */
static void keep_family(TcContext *ctx, const TcSpecCand *cands, uint32_t count, uint32_t best) {
    TcExprMapSlot *slot = tc_ensure_expr_slot(ctx, ctx->current_expr);
    slot->call = NULL;
    slot->family = slot->decl;
    slot->decl = NULL;
    const TcDeclRef *a = &cands[best].ref;
    for (uint32_t i = 0; i < count; ++i) {
        const TcDeclRef *b = &cands[i].ref;
        if (cands[i].fits && (a->kind != b->kind || !sv_eq(a->name, b->name) || !sv_eq(a->owner_name, b->owner_name) ||
                              !sv_eq(a->owner_module, b->owner_module))) slot->family = NULL;
    }
}

static bool is_opened(const TcSubst *sub, uint32_t id) {
    for (uint32_t i = 0; sub->opened && i < sub->count; ++i)
        if (sub->pairs[i].gen_id == id) return sub->opened >> i & 1u;
    return false;
}

/* `Box` in `Box.make(1)` does not say which Box it is. The member that was found there does. */
void tc_name_receiver(TcContext *ctx, const AstExpr *base, TcType *receiver) {
    const TcExprMapSlot *slot = ctx->silent || !receiver ? NULL : tc_expr_slot(ctx, base);
    if (slot && slot->decl && slot->decl->kind == TC_REF_TYPE) tc_set_expr_type(ctx, base, tc_mk_meta(ctx, receiver));
}

/* What a call or a static property names its receiver with. NULL if the callee is a value or a type of its own. */
static const AstExpr *named_receiver(const AstExpr *e, const TcSpecCand *cand) {
    if (!cand->is_member) return NULL;
    if (e->kind == EXPR_SUBSCRIPT) return e->as.call.callee;
    if (e->kind == EXPR_CALL) e = tc_unwrap_parens(e->as.call.callee);
    if (e->kind == EXPR_CALL && e->as.call.arg_count && !e->as.call.args[0].value)
        e = tc_unwrap_parens(e->as.call.callee);
    if (e->kind == EXPR_SPECIALIZE) e = e->as.specialize.base;
    return e->kind == EXPR_MEMBER && sv_eq(e->as.member.member.name, cand->ref.name) ? e->as.member.base : NULL;
}

static void save_resolution(TcContext *ctx, TcSpecCand *cand, const TcSubst *sub,
                            const uint32_t *mapping, uint32_t count) {
    const AstExpr *expr = ctx->current_expr;
    if (ctx->silent || !expr) return;
    TcCallResolution *call = ARENA_ALLOC(&ctx->arena, TcCallResolution);
    call->declaration = cand->declaration;
    call->result_type = cand->inst_ret;
    call->parameter_count = cand->param_count;
    call->by_place = cand->place_of && cand->early_result;
    call->by_price = call->by_place && cand->by_price;
    call->joined = cand->joined != NULL;
    if (cand->param_count) {
        TcType **params = ARENA_ALLOC_N(&ctx->arena, TcType *, cand->param_count);
        bool has_auto = false;
        for (uint32_t i = 0; i < cand->param_count; ++i) {
            params[i] = tc_subst(ctx, cand->params[i].type, sub, 0);
            has_auto |= cand->params[i].facts.autoclosure;
        }
        call->parameter_types = params;
        if (has_auto) {
            bool *autos = ARENA_ALLOC_N(&ctx->arena, bool, cand->param_count);
            for (uint32_t i = 0; i < cand->param_count; ++i)
                autos[i] = cand->params[i].facts.autoclosure;
            call->parameter_autoclosure = autos;
        }
    }
    if (count) call->argument_to_parameter = memcpy(ARENA_ALLOC_N(&ctx->arena, uint32_t, count), mapping, count * sizeof(*mapping));
    call->argument_count = count;
    TcType *const *each = call->parameter_types;
    tc_record_packs(ctx, cand, sub, mapping, call);
    uint32_t own_count;
    const TcGenParamInfo *own = tc_declared_gens(cand, &own_count);
    uint32_t capacity = cand->owner_gen_param_count + own_count;
    TcGenericBinding *bindings = capacity ? ARENA_ALLOC_N(&ctx->arena, TcGenericBinding, capacity) : NULL;
    for (unsigned group = 0; group < 2; ++group) {
        const TcGenParamInfo *gps = group ? own : cand->owner_gen_params;
        uint32_t size = group ? own_count : cand->owner_gen_param_count;
        for (uint32_t i = 0; i < size; ++i) {
            TcType *t = tc_subst_lookup(sub, gps[i].id);
            if (t) bindings[call->substitution_count++] = (TcGenericBinding){gps[i].name, t, is_opened(sub, gps[i].id)};
        }
        if (!group) call->receiver_substitution_count = call->substitution_count;
    }
    call->substitutions = bindings;
    tc_set_expr_type(ctx, expr, cand->inst_ret);
    const AstExpr *receiver = named_receiver(expr, cand);
    if (receiver) tc_name_receiver(ctx, receiver, cand->self_type);
    tc_expr_slot(ctx, expr)->call = call;
    tc_record_call_decl(ctx, expr, cand, each);
}

/* `type(of:)` as the library declares it: `func type<T, Metatype>(of value: T) -> Metatype`. */
void tc_record_type_of(TcContext *ctx, const AstExpr *expr, const TcSymbol *fn, TcType *value, TcType *result) {
    TcSpecCand cand = tc_sym_to_cand(fn, "type");
    if (cand.gen_param_count != 2u || cand.param_count != 1u) return;
    TcSubst sub = {0};
    tc_subst_add(&sub, cand.gen_params[0].id, value);
    tc_subst_add(&sub, cand.gen_params[1].id, result);
    cand.inst_ret = result;
    const uint32_t first = 0;
    const AstExpr *around = ctx->current_expr;
    ctx->current_expr = expr;
    save_resolution(ctx, &cand, &sub, &first, 1u);
    ctx->current_expr = around;
}

/* SortDescriptor(\.name) and [.init(\.name)] say nothing of the type whose name it is. */
static bool asks_for_root(const AstExpr *e, unsigned depth) {
    if (!e || depth > 24u) return false;
    if (e->kind == EXPR_ARRAY) {
        for (uint32_t i = 0; i < e->as.array.elem_count; ++i)
            if (asks_for_root(e->as.array.elems[i], depth + 1u)) return true;
        return false;
    }
    if (e->kind != EXPR_CALL || (e->as.call.callee->kind != EXPR_IDENT && !tc_expr_starts_with_implicit_member(e))) return false;
    for (uint32_t i = 0; i < e->as.call.arg_count; ++i) {
        const AstExpr *arg = e->as.call.args[i].value;
        if ((arg && arg->kind == EXPR_KEYPATH && !arg->as.keypath.root_type) || asks_for_root(arg, depth + 1u)) return true;
    }
    return false;
}

static bool is_init_ref_expr(const AstExpr *arg) {
    arg = tc_unwrap_parens(arg);
    if (arg && arg->kind == EXPR_CALL && arg->as.call.arg_count && !arg->as.call.args[0].value)
        arg = tc_unwrap_parens(arg->as.call.callee);
    return arg && arg->kind == EXPR_MEMBER && sv_eq_cstr(arg->as.member.member.name, "init");
}

static bool is_overloaded_method_ref(TcContext *ctx, const AstExpr *arg, bool *fixed_base) {
    arg = tc_unwrap_parens(arg);
    if (!arg || arg->kind != EXPR_MEMBER || !arg->as.member.base) return false;
    const AstExpr *base = tc_unwrap_parens(arg->as.member.base);
    if (!base || (base->kind != EXPR_IDENT && base->kind != EXPR_MEMBER) || !tc_names_type(ctx, base)) return false;
    bool silent = ctx->silent, failed = ctx->spec_had_error;
    int32_t cost = ctx->spec_cost;
    uint32_t mark = tc_trail_mark(ctx);
    ctx->silent = true;
    TcType *meta = tc_unwrap_alias(ctx, tc_resolve(ctx, tc_metatype_instance(ctx, base)));
    tc_trail_rollback(ctx, mark);
    ctx->silent = silent;
    ctx->spec_had_error = failed;
    ctx->spec_cost = cost;
    uint32_t tid = meta ? tc_get_type_def_for_type(ctx, meta) : TC_NO_INDEX;
    if (tid == TC_NO_INDEX) return false;
    /* A plain type name with a settled receiver has the same overload set
     * throughout this call. Keep the actual lookup even for names like self. */
    if (fixed_base && base->kind == EXPR_IDENT && meta->shape && !meta->opaque &&
        meta->kind == TC_TY_NOMINAL && meta->as.nominal.type_def_idx == tid)
        *fixed_base = true;
    uint32_t ns = 0, ni = 0, fns = 0;
    const TcMemberDef *sm = tc_all_members(ctx, tid, arg->as.member.member.name, true, false, &ns);
    for (uint32_t i = 0; i < ns; ++i)
        if (sm[i].kind == TC_MEM_FUNC || sm[i].kind == TC_MEM_INIT || (sm[i].kind == TC_MEM_CASE && sm[i].param_count)) ++fns;
    if (fns > 1) return true;
    if (ns > 0) return false;
    const TcMemberDef *im = tc_all_members(ctx, tid, arg->as.member.member.name, false, true, &ni);
    for (uint32_t i = 0; i < ni; ++i)
        if (im[i].kind == TC_MEM_FUNC) ++fns;
    return fns > 1;
}

static unsigned argument_priority(TcContext *ctx, const AstExpr *arg, bool *fixed_base) {
    arg = tc_unwrap_parens(arg);
    if (arg && arg->kind == EXPR_KEYPATH && !arg->as.keypath.root_type) return 2;
    if (arg && arg->kind == EXPR_CLOSURE) {
        const AstStmt *single = arg->as.closure.body_count == 1 ? arg->as.closure.body[0] : NULL;
        if (single && (single->kind == STMT_EXPR || single->kind == STMT_RETURN) &&
            tc_expr_starts_with_implicit_member(single->as.expr)) return 4;
        return 3;
    }
    if (ctx->opts.image && asks_for_root(arg, 0)) return 3;
    if (tc_expr_starts_with_implicit_member(arg) || tc_is_literal_arithmetic(arg) || is_init_ref_expr(arg) ||
        is_overloaded_method_ref(ctx, arg, fixed_base)) return 2;
    if (arg && ((arg->kind == EXPR_IDENT && lexer_is_operator_name(arg->as.ident.name)) ||
                (arg->kind == EXPR_PREFIX && !arg->as.op_expr.rhs))) return 2;
    if (ctx->opts.image && arg && arg->kind != EXPR_STRING_INTERP && tc_awaits_context(arg, 0)) return 2;
    if (arg && (arg->kind == EXPR_TRY || arg->kind == EXPR_AWAIT || arg->kind == EXPR_FORCE_UNWRAP)) {
        const AstExpr *inner = arg;
        while (inner && (inner->kind == EXPR_TRY || inner->kind == EXPR_AWAIT || inner->kind == EXPR_FORCE_UNWRAP))
            inner = tc_unwrap_parens(inner->kind == EXPR_TRY ? inner->as.try_expr.expr : inner->as.unary.inner);
        if (inner && inner->kind == EXPR_CALL) return 2;
    }
    return arg && arg->kind == EXPR_CALL ? 1 : 0;
}

static bool is_literal_arg(const AstExpr *e) {
    e = tc_unwrap_parens(e);
    if (!e) return false;
    if (e->kind == EXPR_PREFIX && (sv_eq_cstr(e->as.op_expr.op, "-") || sv_eq_cstr(e->as.op_expr.op, "+"))) {
        const AstExpr *rhs = tc_unwrap_parens(e->as.op_expr.rhs);
        return rhs && (rhs->kind == EXPR_INT || rhs->kind == EXPR_FLOAT);
    }
    return e->kind == EXPR_INT || e->kind == EXPR_FLOAT || e->kind == EXPR_STRING || e->kind == EXPR_BOOL ||
           e->kind == EXPR_STRING_INTERP || e->kind == EXPR_NIL || e->kind == EXPR_ARRAY || e->kind == EXPR_DICT;
}

/* In put(Pair(1, x), 2) for put<A>(_: Pair<A, B>, _: A) or assertEq(opt(), "hi") for
 * assertEq<T>(_: @autoclosure () throws -> T, _: @autoclosure () throws -> T), the sibling
 * value says what A/T is, and the literal takes that type, including optional or Set/UInt8 forms. */
static bool literal_waits(TcContext *ctx, const TcSpecCand *cand, const AstCallArg *args, const uint32_t *map,
                          uint32_t n, const AstTrailingClosure *trailing, uint32_t nt, uint32_t i,
                          bool *after_values, bool *after_closures) {
    const AstExpr *e = i < n ? args[i].value : NULL;
    if (!is_literal_arg(e)) return false;
    TcType *raw_own = tc_resolve(ctx, cand->params[map[i]].type);
    TcType *own = tc_resolve(ctx, argument_context(ctx, cand, map[i], cand->params[map[i]].type));
    if (own->kind != TC_TY_GEN_PARAM) return false;
    const bool own_is_direct_or_lazy = raw_own->kind == TC_TY_GEN_PARAM || cand->params[map[i]].facts.autoclosure;
    if (!own_is_direct_or_lazy) return false;
    for (uint32_t k = 0; k < n + nt; ++k) {
        if (k == i) continue;
        const AstExpr *raw_k = k < n ? args[k].value : trailing[k - n].closure;
        if (!raw_k) continue;
        const AstExpr *with = tc_unwrap_parens(raw_k);
        if (with && with->kind == EXPR_CLOSURE && !cand->params[map[k]].facts.autoclosure) {
            TcType *other = tc_resolve(ctx, cand->params[map[k]].type);
            if (other->kind == TC_TY_OPTIONAL) other = tc_resolve(ctx, other->as.inner);
            if (other->kind == TC_TY_FUNC) {
                bool typed_ret = with->as.closure.ret_type &&
                                 tc_mentions_param(ctx, other->as.func.ret, own->as.gen_param.id, 0);
                bool typed_param = false;
                for (uint32_t p = 0; !typed_ret && !typed_param && p < with->as.closure.param_count && p < other->as.func.param_count; ++p)
                    typed_param = with->as.closure.params[p].type &&
                                  tc_mentions_param(ctx, other->as.func.params[p].type, own->as.gen_param.id, 0);
                if (typed_ret || typed_param) {
                    if (after_closures && k > i) *after_closures = true;
                    return true;
                }
            }
            continue;
        }
        if (k >= n) continue;
        while (with && (with->kind == EXPR_TRY || with->kind == EXPR_AWAIT))
            with = tc_unwrap_parens(with->kind == EXPR_TRY ? with->as.try_expr.expr : with->as.unary.inner);
        if (!with || (with->kind != EXPR_CALL && with->kind != EXPR_IDENT && with->kind != EXPR_MEMBER &&
                      with->kind != EXPR_SUBSCRIPT && with->kind != EXPR_CAST)) continue;
        TcType *other = tc_resolve(ctx, argument_context(ctx, cand, map[k], cand->params[map[k]].type));
        bool same_param = other->kind == TC_TY_GEN_PARAM && other->as.gen_param.id == own->as.gen_param.id &&
                          (cand->params[map[k]].facts.autoclosure || tc_resolve(ctx, cand->params[map[k]].type)->kind == TC_TY_GEN_PARAM);
        if (!same_param) {
            if (other->kind == TC_TY_GEN_PARAM || other->kind == TC_TY_OPTIONAL || other->kind == TC_TY_FUNC) continue;
            if (!tc_witness_argument(ctx, other, other, own->as.gen_param.id, 0)) continue;
        }
        /* Do not defer behind an ambiguous call, return-type overload, or uninferred generic call. */
        bool bare = with->kind == EXPR_CALL && !with->as.call.arg_count && !with->as.call.trailer_count;
        if (same_param && with->kind == EXPR_CALL) {
            TcType *made = tc_try_context(ctx, with, NULL);
            if (!made || made->kind == TC_TY_ERROR || tc_resolve(ctx, made)->kind == TC_TY_VAR) continue;
            /* A call with a trailing closure may itself wait for the third pass.
             * Give it a chance to bind the shared parameter before the literal. */
            if (after_values && k > i && argument_priority(ctx, args[k].value, NULL) == 2) *after_values = true;
            return true;
        }
        TcType *made = bare ? tc_try_context(ctx, with, NULL) : NULL;
        if (!bare || (made && !tc_type_has_variable(ctx, made, 0))) return true;
    }
    return false;
}

/* `\.size` for a KeyPath<Settings, V> says what V is, and the value beside it
 * is converted to that. */
static bool names_its_root(TcContext *ctx, const AstExpr *arg, TcType *param, const TcSubst *sub) {
    if (!arg || arg->kind != EXPR_KEYPATH || arg->as.keypath.root_type) return false;
    param = tc_unwrap_alias(ctx, tc_resolve(ctx, param));
    if (tc_keypath_rank(ctx, param) < 2) return false;
    TcType *root = tc_resolve(ctx, param->as.nominal.type_args[0]);
    /* A generic receiver can already supply the root. Leave inference
     * variables alone so a later argument cannot change this pass order. */
    if (root->kind == TC_TY_GEN_PARAM) {
        TcType *bound = tc_subst_lookup(sub, root->as.gen_param.id);
        if (bound) root = bound;
    }
    return root->kind == TC_TY_NOMINAL && !root->as.nominal.type_arg_count;
}

/* The type of an operand that no overload can change. */
static TcType *settled_type(TcContext *ctx, const AstExpr *arg) {
    const TcSettled *s = ctx->settled;
    for (uint32_t i = 0; s && i < 2; ++i)
        if (s->expr[i] == arg) return s->type[i];
    const TcTriedArgs *t = ctx->silent ? ctx->tried : NULL;
    for (uint32_t i = 0; t && i < t->count; ++i) {
        if (t->expr[i] != arg) continue;
        if (!t->type[i]) ctx->spec_had_error = true;
        return t->type[i] ? t->type[i] : tc_mk_error(ctx);
    }
    return NULL;
}

/* `Double(...)` is a Double whatever it is passed to. Checking it for each
 * overload would multiply the work at every level of nested conversions. */
static bool ignores_context(TcContext *ctx, const AstExpr *arg) {
    if (!arg || arg->kind != EXPR_CALL || arg->as.call.callee->kind != EXPR_IDENT) return false;
    TcPrimKind prim;
    StrView name = arg->as.call.callee->as.ident.name;
    if (!tc_lookup_prim_kind(name, &prim)) return false;
    uint32_t tid = tc_find_typedef_idx(ctx, name);
    return tid == TC_NO_INDEX || !ctx->typedefs[tid].ast_decl;
}

static void try_arguments(TcContext *ctx, TcTriedArgs *tried, const AstCallArg *args, uint32_t n) {
    tried->args = args;
    tried->arg_count = n;
    tried->passes = n ? TC_SCRATCH_N(ctx, uint8_t, n) : NULL;
    for (uint32_t i = 0; i < n; ++i) {
        /* Literals and key paths can wait for a sibling. A method reference
         * can name different overloads once its base has a type. */
        const AstExpr *arg = tc_unwrap_parens(args[i].value);
        tried->passes[i] = !arg || arg->kind == EXPR_KEYPATH || arg->kind == EXPR_MEMBER || is_literal_arg(arg)
                         ? 0 : (uint8_t)(argument_priority(ctx, arg, NULL) + 1u);
        if (!ignores_context(ctx, args[i].value)) continue;
        if (!tried->expr) {
            tried->expr = TC_SCRATCH_N(ctx, const AstExpr *, n);
            tried->type = TC_SCRATCH_N(ctx, TcType *, n);
        }
        uint32_t mark = tc_trail_mark(ctx), dots = ctx->dot_resolutions, overloads = ctx->overload_resolutions;
        bool silent = ctx->silent, failed = ctx->spec_had_error;
        int32_t cost = ctx->spec_cost;
        ctx->silent = true;
        ctx->spec_had_error = false;
        TcType *t = tc_check_expr(ctx, args[i].value, NULL, false);
        tried->expr[tried->count] = args[i].value;
        tried->type[tried->count++] = ctx->spec_had_error ? NULL
                                    : ctx->opts.image ? tc_image_written_out(ctx, tc_resolve(ctx, t)) : tc_resolve(ctx, t);
        ctx->silent = silent;
        ctx->spec_had_error = failed;
        ctx->spec_cost = cost;
        ctx->dot_resolutions = dots;
        ctx->overload_resolutions = overloads;
        tc_trail_rollback(ctx, mark);
    }
}

/* The pointee of a library pointer, and whether it can be written or has no type. */
static bool pointer_kind(TcContext *ctx, TcType *ty, bool *writes, bool *raw, TcType **pointee) {
    if (ty->kind != TC_TY_NOMINAL || ty->as.nominal.type_def_idx >= ctx->typedef_count ||
        ctx->typedefs[ty->as.nominal.type_def_idx].ast_decl) return false;
    StrView name = ty->as.nominal.name;
    *raw = sv_eq_cstr(name, "UnsafeRawPointer") || sv_eq_cstr(name, "UnsafeMutableRawPointer");
    *writes = sv_eq_cstr(name, "UnsafeMutablePointer") || sv_eq_cstr(name, "UnsafeMutableRawPointer");
    if (!*raw && !*writes && !sv_eq_cstr(name, "UnsafePointer")) return false;
    if (!*raw && ty->as.nominal.type_arg_count != 1u) return false;
    *pointee = *raw ? NULL : ty->as.nominal.type_args[0];
    return true;
}

/* The language itself passes a pointer that can write for one that only reads, a typed pointer for
 * a raw one, and the text of a string or the elements of an array for a pointer that only reads.
 * It does so for arguments, nowhere else. */
static bool passes_pointer(TcContext *ctx, TcType *from, TcType *to, int32_t *cost) {
    from = tc_unwrap_alias(ctx, tc_resolve(ctx, from));
    to = tc_unwrap_alias(ctx, tc_resolve(ctx, to));
    if (to->kind == TC_TY_OPTIONAL) {
        to = tc_unwrap_alias(ctx, tc_resolve(ctx, to->as.inner));
        if (from->kind == TC_TY_OPTIONAL) from = tc_unwrap_alias(ctx, tc_resolve(ctx, from->as.inner));
    }
    bool from_writes, from_raw, to_writes, to_raw;
    TcType *have, *want;
    if (!pointer_kind(ctx, to, &to_writes, &to_raw, &want)) return false;
    bool text = from->kind == TC_TY_VAR ? ctx->tvars[from->as.var.id].lit_kind == TC_LIT_STRING
              : from->kind == TC_TY_PRIM && from->as.prim == TC_PRIM_STRING;
    if (text || from->kind == TC_TY_ARRAY) {
        TcType *unit = to_raw ? NULL : tc_unwrap_alias(ctx, tc_resolve(ctx, want));
        if (to_writes || (unit && !text && !tc_unify(ctx, from->as.inner, unit, cost)) ||
            (unit && text && (unit->kind != TC_TY_PRIM ||
                              (unit->as.prim != TC_PRIM_INT8 && unit->as.prim != TC_PRIM_UINT8)))) return false;
        if (cost) *cost += 2;
        return true;
    }
    if (!pointer_kind(ctx, from, &from_writes, &from_raw, &have)) return false;
    if ((to_writes && !from_writes) || (from_raw && !to_raw)) return false;
    if (!to_raw && !tc_unify(ctx, have, want, cost)) return false;
    if (to_raw && !from_raw && have) {
        TcType *pt = tc_resolve(ctx, have);
        if (pt->kind == TC_TY_VAR && pt->as.var.id < ctx->tvar_count && !ctx->tvars[pt->as.var.id].pointer_to_raw) {
            tc_trail_push(ctx, pt->as.var.id);
            ctx->tvars[pt->as.var.id].pointer_to_raw = true;
        }
    }
    if (cost) *cost += 2;
    return true;
}

/* An argument that changes the caller's variable is marked with '&'.
 * Operators take theirs without it. */
static bool lacks_inout_mark(const TcContext *ctx, const TcSpecCand *cand, uint32_t parameter, const AstExpr *arg) {
    const AstDecl *d = cand->declaration;
    if (!cand->params[parameter].is_inout || !arg || arg->kind == EXPR_INOUT) return false;
    if (!d) return cand->is_value;
    if (d->kind != DECL_FUNC) return ctx->opts.image && d->kind == DECL_INIT;
    StrView name = d->as.func_decl.name.name;
    if (!name.len || !(isalpha((unsigned char)name.ptr[0]) || name.ptr[0] == '_')) return false;
    return ctx->opts.image || arg->kind == EXPR_IDENT || arg->kind == EXPR_MEMBER || arg->kind == EXPR_INT || arg->kind == EXPR_STRING;
}

/* A variable or property whose own type is still open. */
static bool names_open_value(TcContext *ctx, const AstExpr *arg, TcType *type) {
    type = tc_resolve(ctx, type);
    return arg && (arg->kind == EXPR_IDENT || arg->kind == EXPR_MEMBER) && type->kind == TC_TY_VAR &&
           ctx->tvars[type->as.var.id].lit_kind == TC_LIT_NONE;
}

/* A generic result does not become an existential because its value is
 * stored in one: in `let x: Any = same(1)` the parameter is still Int. */
static bool boxes_result(TcContext *ctx, TcType *ret, TcType *expected) {
    ret = tc_resolve(ctx, ret);
    if (ret->kind != TC_TY_VAR || ctx->tvars[ret->as.var.id].lit_kind != TC_LIT_NONE) return false;
    TcType *box = tc_underlying_type(ctx, expected);
    while (box->kind == TC_TY_OPTIONAL) box = tc_unwrap_alias(ctx, tc_resolve(ctx, box->as.inner));
    /* Self inside a protocol is one type that conforms to it. */
    if (box->kind != TC_TY_NOMINAL || sv_eq_cstr(box->as.nominal.name, "Self")) return box->kind == TC_TY_ANY;
    uint32_t tid = tc_get_type_def_for_type(ctx, box);
    return tid != TC_NO_INDEX && ctx->typedefs[tid].kind == TC_NOM_PROTOCOL;
}

/* A `Pair<A, B>` for an `any Source<Int>`: what its Element is can depend on arguments that are not looked at yet. */
static bool seed_boxed_result(TcContext *ctx, TcType *ret, TcType *expected) {
    ret = tc_resolve(ctx, ret);
    if (!ctx->opts.image || ret->kind != TC_TY_NOMINAL || !tc_type_has_variable(ctx, ret, 0)) return false;
    TcType *box = tc_underlying_type(ctx, expected);
    while (box->kind == TC_TY_OPTIONAL) box = tc_unwrap_alias(ctx, tc_resolve(ctx, box->as.inner));
    if (box->kind != TC_TY_NOMINAL || !box->as.nominal.type_arg_count) return false;
    const uint32_t tid = tc_get_type_def_for_type(ctx, box), own = tc_get_type_def_for_type(ctx, ret);
    if (tid == TC_NO_INDEX || ctx->typedefs[tid].kind != TC_NOM_PROTOCOL || own == tid) return false;
    /* Check conformance after the arguments. A fixed primary associated type
     * can already give a closure its context if its witness is a variable. */
    StrView names[TC_MAX_PRIMARY];
    uint32_t n = tc_protocol_primary(ctx, tid, box->as.nominal.type_arg_count, names);
    for (uint32_t i = 0; i < n; ++i) {
        TcType *want = box->as.nominal.type_args[i];
        if (tc_type_has_variable(ctx, want, 0) || tc_type_has_unknown(ctx, want, 0)) continue;
        TcType *have = tc_project_type(ctx, ret, names[i]);
        if (have && tc_resolve(ctx, have)->kind == TC_TY_VAR) (void)tc_unify(ctx, have, want, NULL);
    }
    return true;
}

/* A collection made of any sequence, as by Array(1...3), has its elements.
 * The table leaves that condition of the initializer out. */
static bool takes_elements(TcContext *ctx, const TcSpecCand *cand, TcType *given) {
    TcType *param = cand->param_count == 1 ? tc_resolve(ctx, cand->params[0].type) : NULL;
    if (!param || param->kind != TC_TY_GEN_PARAM || cand->gen_param_count != 1 || !cand->owner_type_arg_count ||
        param->as.gen_param.id != cand->gen_params[0].id || cand->params[0].facts.autoclosure ||
        (cand->params[0].label.len && !sv_eq_cstr(cand->params[0].label, "_"))) return true;
    TcType *own = tc_resolve(ctx, cand->owner_type_args[0]);
    if (own->kind != TC_TY_VAR || !tc_check_type_conforms(ctx, cand->self_type, sv_from_cstr("Sequence"), 0)) return true;
    TcType *element = tc_iteration_element(ctx, cand->self_type), *from = tc_iteration_element(ctx, given);
    int32_t cost = 0;
    return !element || !from || tc_resolve(ctx, element) != own || tc_unify(ctx, from, own, &cost);
}

/* In print(power(3, 6)) the parameter becomes Int before the result is boxed. */
static void settle_literal(TcContext *ctx, TcType *ty) {
    ty = tc_resolve(ctx, ty);
    if (ty->kind != TC_TY_VAR) return;
    switch (ctx->tvars[ty->as.var.id].lit_kind) {
        case TC_LIT_INT: (void)tc_unify(ctx, ty, tc_mk_int(ctx), NULL); break;
        case TC_LIT_FLOAT: (void)tc_unify(ctx, ty, tc_mk_double(ctx), NULL); break;
        case TC_LIT_STRING: (void)tc_unify(ctx, ty, tc_mk_string(ctx), NULL); break;
        default: break;
    }
}

/* The builder of a closure parameter. Its arguments can name generic
 * parameters of the callee, as in `@ListOf<Item> _ make: () -> [Item]`. */
static TcType *param_builder(TcContext *ctx, const TcSpecCand *cand, const TcFuncParamInfo *p,
                             TcSubst *sub) {
    if (!cand->image_id) return p->builder ? tc_subst(ctx, p->builder, sub, 0) : NULL;
    uint32_t saved = tc_push_gen_params(ctx, cand->owner_gen_params, cand->owner_gen_param_count);
    tc_push_gen_params(ctx, cand->gen_params, cand->gen_param_count);
    TcType *builder = tc_image_param_builder(ctx, cand->image_id, (uint32_t)(p - cand->params), cand->param_count, p->attrs);
    tc_pop_gen_params(ctx, saved);
    return builder ? tc_subst(ctx, builder, sub, 0) : NULL;
}

/* Whether this argument fixes the generic parameter: for a parameter T itself or T.Type, or as a name, which has its type
 * wherever it stands, for a Box<T>. */
static bool fixes_param(TcContext *ctx, TcType *ty, uint32_t id, const AstExpr *arg) {
    ty = tc_resolve(ctx, ty);
    if (ty->kind == TC_TY_METATYPE) ty = tc_resolve(ctx, ty->as.inner);
    if (ty->kind == TC_TY_GEN_PARAM) return ty->as.gen_param.id == id;
    if (ty->kind != TC_TY_NOMINAL || ty->exist || (arg->kind != EXPR_IDENT && arg->kind != EXPR_MEMBER)) return false;
    for (uint32_t i = 0; i < ty->as.nominal.type_arg_count; ++i) {
        const TcType *part = tc_resolve(ctx, ty->as.nominal.type_args[i]);
        if (part->kind == TC_TY_GEN_PARAM && part->as.gen_param.id == id) return true;
    }
    return false;
}

static bool has_own_type(const AstExpr *value, bool lifted);

/* Measured: Box(1) and wrap(1) take the type of the place, Box(count) and wrap(count) do not. */
static bool call_has_own_type(const AstExpr *call, bool lifted) {
    if (!lifted || !call->as.call.arg_count || call->as.call.trailer_count ||
        call->as.call.callee->kind == EXPR_SPECIALIZE) return true;
    for (uint32_t i = 0; i < call->as.call.arg_count; ++i)
        if (call->as.call.args[i].value && has_own_type(call->as.call.args[i].value, lifted)) return true;
    return false;
}

/* Whether an expression has a type wherever it stands, or for an Optional place one that is no Optional because of it. */
static bool has_own_type(const AstExpr *value, bool lifted) {
    for (;;) {
        if (value && value->kind == EXPR_TRY) value = value->as.try_expr.expr;
        else if (value && value->kind == EXPR_AWAIT) value = value->as.unary.inner;
        else if (value && value->kind == EXPR_TUPLE && value->as.tuple.elem_count == 1u && !value->as.tuple.elems[0].label.len)
            value = value->as.tuple.elems[0].value;
        else break;
    }
    if (!value || tc_expr_starts_with_implicit_member(value)) return false;
    switch (value->kind) {
        case EXPR_BINARY: case EXPR_IDENT: case EXPR_MEMBER: case EXPR_SUBSCRIPT: case EXPR_CAST:
        case EXPR_SELF: case EXPR_FORCE_UNWRAP: case EXPR_TUPLE: return true;
        case EXPR_CALL: return call_has_own_type(value, lifted);
        case EXPR_PREFIX: return has_own_type(value->as.op_expr.rhs, lifted);
        case EXPR_TERNARY:
            return !lifted || (has_own_type(value->as.ternary.then_expr, lifted) || has_own_type(value->as.ternary.else_expr, lifted));
        default: return false;
    }
}

/* In `let x: CGFloat? = max(a, b)` the arguments fix the parameter and the result becomes optional afterwards. Measured: with
 * nothing but literals the parameter is the Optional, as in `let x: Int? = same(1)`, unless that breaks a rule, as in max(1, 2). */
static bool lifts_result(TcContext *ctx, TcSpecCand *cand, TcType *ret, TcType *expected,
                         const AstCallArg *args, const uint32_t *map, uint32_t n) {
    ret = tc_resolve(ctx, ret);
    if (ret->kind != TC_TY_VAR || ctx->tvars[ret->as.var.id].lit_kind != TC_LIT_NONE || !cand->ret_type ||
        tc_unwrap_alias(ctx, tc_resolve(ctx, expected))->kind != TC_TY_OPTIONAL) return false;
    TcType *own = tc_resolve(ctx, cand->ret_type);
    if (own->kind != TC_TY_GEN_PARAM) return false;
    for (uint32_t i = 0; i < n; ++i) {
        if (fixes_param(ctx, cand->params[map[i]].type, own->as.gen_param.id, args[i].value) &&
            args[i].value->kind != EXPR_CLOSURE && args[i].value->kind != EXPR_NIL &&
            !tc_expr_starts_with_implicit_member(args[i].value)) {
            if (!ctx->opts.image || args[i].value->kind == EXPR_CALL || has_own_type(args[i].value, true)) return true;
            cand->result_clashes = true;
        }
    }
    return false;
}

/* Any value of a type below it, or of what is in it, becomes one. */
static bool is_class_or_optional(TcContext *ctx, TcType *expected) {
    TcType *want = tc_unwrap_alias(ctx, tc_resolve(ctx, expected));
    if (want->kind == TC_TY_OPTIONAL) return ctx->opts.image;
    return ctx->opts.image && want->kind == TC_TY_NOMINAL && !want->exist && want->as.nominal.type_def_idx < ctx->typedef_count &&
           ctx->typedefs[want->as.nominal.type_def_idx].kind == TC_NOM_CLASS;
}

/* The one value that a closure gives, if that has a type wherever it stands. Measured: with more statements, with a literal, and with
 * `c ? 1 : 2` for an Optional, the closure gives what the place around the call wants. */
static bool gives_own_type(const AstExpr *arg, bool lifted) {
    if (arg->as.closure.body_count != 1) return false;
    const AstStmt *s = arg->as.closure.body[0];
    return (s->kind == STMT_EXPR || s->kind == STMT_RETURN) && has_own_type(s->as.expr, lifted);
}

/* Whether `ty` contains the parameter and the argument says which type it is. Measured for T, T?, T.Type, [T], Set<T>, [K: T], Box<T>
 * and T...: a list written in place does if one of its values does. */
static bool settles_param(TcContext *ctx, TcType *ty, uint32_t id, const AstExpr *arg, bool lifted) {
    while (arg && arg->kind == EXPR_TUPLE && arg->as.tuple.elem_count == 1u && !arg->as.tuple.elems[0].label.len)
        arg = arg->as.tuple.elems[0].value;
    ty = tc_resolve(ctx, ty);
    if (!arg) return false;
    switch (ty->kind) {
        case TC_TY_GEN_PARAM: return ty->as.gen_param.id == id && has_own_type(arg, lifted);
        case TC_TY_OPTIONAL: case TC_TY_METATYPE: return settles_param(ctx, ty->as.inner, id, arg, lifted);
        case TC_TY_ARRAY: case TC_TY_SET:
            if (arg->kind != EXPR_ARRAY) return settles_param(ctx, ty->as.inner, id, arg, lifted);
            for (uint32_t i = 0; i < arg->as.array.elem_count; ++i)
                if (settles_param(ctx, ty->as.inner, id, arg->as.array.elems[i], lifted)) return true;
            return false;
        case TC_TY_DICT:
            if (arg->kind != EXPR_DICT)
                return settles_param(ctx, ty->as.dict.key, id, arg, lifted) || settles_param(ctx, ty->as.dict.val, id, arg, lifted);
            for (uint32_t i = 0; i < arg->as.dict.elem_count; ++i)
                if (settles_param(ctx, ty->as.dict.key, id, arg->as.dict.elems[i].key, lifted) ||
                    settles_param(ctx, ty->as.dict.val, id, arg->as.dict.elems[i].value, lifted)) return true;
            return false;
        case TC_TY_NOMINAL:
            for (uint32_t i = 0; i < ty->as.nominal.type_arg_count; ++i) {
                const TcType *part = tc_resolve(ctx, ty->as.nominal.type_args[i]);
                if (part->kind == TC_TY_GEN_PARAM && part->as.gen_param.id == id) return has_own_type(arg, lifted);
            }
            return false;
        default: return false;
    }
}

/* Measured: in `let b: [Base] = all(Sub.self)` with a result [T] or T? the T is Sub: nothing converts a metatype argument. */
static bool names_param(TcContext *ctx, const TcSpecCand *cand, TcType *ret, const AstCallArg *args, const uint32_t *map, uint32_t n) {
    TcType *part = NULL;
    ret = tc_resolve(ctx, ret);
    if (ret->kind == TC_TY_ARRAY || ret->kind == TC_TY_SET || ret->kind == TC_TY_OPTIONAL) part = tc_resolve(ctx, ret->as.inner);
    TcType *own = tc_resolve(ctx, cand->ret_type);
    if (!part || part->kind != TC_TY_VAR || own->kind != ret->kind) return false;
    own = tc_resolve(ctx, own->as.inner);
    for (uint32_t i = 0; own->kind == TC_TY_GEN_PARAM && i < n; ++i) {
        const TcType *param = tc_resolve(ctx, cand->params[map[i]].type);
        const TcType *inner = param->kind == TC_TY_METATYPE ? tc_resolve(ctx, param->as.inner) : NULL;
        if (inner && inner->kind == TC_TY_GEN_PARAM && inner->as.gen_param.id == own->as.gen_param.id &&
            has_own_type(args[i].value, false)) return true;
    }
    return false;
}

/* Measured: in `let b: Base = same(Sub())`, `= make { Sub() }` and also `let b: Sub? = make { Sub() }` the result T is Sub.
 * If the arguments have no such type in common, as in pick(Sub(), Other()), it is what the place wants. */
static bool converts_result(TcContext *ctx, const TcSpecCand *cand, TcType *ret, TcType *expected,
                              const AstCallArg *args, const uint32_t *map, uint32_t n,
                              const AstTrailingClosure *trailing, uint32_t nt) {
    if (ctx->opts.image && cand->ret_type && names_param(ctx, cand, ret, args, map, n)) return true;
    ret = tc_resolve(ctx, ret);
    if (ret->kind != TC_TY_VAR || ctx->tvars[ret->as.var.id].lit_kind != TC_LIT_NONE || !cand->ret_type ||
        !is_class_or_optional(ctx, expected)) return false;
    const TcType *own = tc_resolve(ctx, cand->ret_type);
    if (own->kind != TC_TY_GEN_PARAM) return false;
    const bool lifted = tc_unwrap_alias(ctx, tc_resolve(ctx, expected))->kind == TC_TY_OPTIONAL;   /* lifts_result has seen its arguments */
    for (uint32_t i = 0; i < n + nt; ++i) {
        const AstExpr *arg = i < n ? args[i].value : trailing[i - n].closure;
        TcType *param = tc_resolve(ctx, cand->params[map[i]].type);
        if (arg && param->kind == TC_TY_FUNC && arg->kind == EXPR_CLOSURE) {
            const TcType *made = tc_resolve(ctx, param->as.func.ret);
            if (made->kind == TC_TY_GEN_PARAM && made->as.gen_param.id == own->as.gen_param.id && gives_own_type(arg, lifted)) return true;
        } else if (!lifted && arg && param->kind == TC_TY_GEN_PARAM && param->as.gen_param.id == own->as.gen_param.id &&
                   arg->kind != EXPR_CLOSURE && arg->kind != EXPR_NIL && !tc_expr_starts_with_implicit_member(arg)) {
            return true;
        } else if (settles_param(ctx, param, own->as.gen_param.id, arg, lifted)) {
            return true;
        }
    }
    return false;
}

/* How many places of a type nothing has filled yet. */
static uint32_t open_places(TcContext *ctx, TcType *ty, unsigned depth) {
    uint32_t count = 0;
    if (!ty || depth > 24u) return 0;
    ty = tc_resolve(ctx, ty);
    switch (ty->kind) {
        case TC_TY_VAR: return 1;
        case TC_TY_OPTIONAL: case TC_TY_ARRAY: case TC_TY_SET: case TC_TY_METATYPE:
            return open_places(ctx, ty->as.inner, depth + 1u);
        case TC_TY_DICT:
            return open_places(ctx, ty->as.dict.key, depth + 1u) + open_places(ctx, ty->as.dict.val, depth + 1u);
        case TC_TY_TUPLE:
            for (uint32_t i = 0; i < ty->as.tuple.count; ++i) count += open_places(ctx, ty->as.tuple.elems[i].type, depth + 1u);
            return count;
        case TC_TY_NOMINAL:
            for (uint32_t i = 0; i < ty->as.nominal.type_arg_count; ++i)
                count += open_places(ctx, ty->as.nominal.type_args[i], depth + 1u);
            return count;
        default: return 0;
    }
}

/* Whether the type has a member of a literal's type, as Element.Element for the list ["ab", "cd"]. */
static bool asks_literal(TcContext *ctx, TcType *ty, const TcSubst *sub, unsigned depth) {
    if (!ty || depth > 24u) return false;
    ty = tc_resolve(ctx, ty);
    switch (ty->kind) {
        case TC_TY_GEN_PARAM: {
            uint32_t id = ty->as.gen_param.id;
            const TcProjection *p = id < ctx->gen_slot_cap && !tc_subst_lookup(sub, id) ? ctx->gen_slots[id].projection : NULL;
            if (!p) return false;
            TcType *written = (TcType *)(uintptr_t)p->base, *base = tc_resolve(ctx, tc_subst(ctx, written, sub, 0));
            return base->kind == TC_TY_VAR ? ctx->tvars[base->as.var.id].lit_kind != TC_LIT_NONE
                                           : asks_literal(ctx, written, sub, depth + 1u);
        }
        case TC_TY_OPTIONAL: case TC_TY_ARRAY: case TC_TY_SET: case TC_TY_METATYPE:
            return asks_literal(ctx, ty->as.inner, sub, depth + 1u);
        case TC_TY_DICT:
            return asks_literal(ctx, ty->as.dict.key, sub, depth + 1u) || asks_literal(ctx, ty->as.dict.val, sub, depth + 1u);
        case TC_TY_TUPLE:
            for (uint32_t i = 0; i < ty->as.tuple.count; ++i)
                if (asks_literal(ctx, ty->as.tuple.elems[i].type, sub, depth + 1u)) return true;
            return false;
        case TC_TY_FUNC:
            for (uint32_t i = 0; i < ty->as.func.param_count; ++i)
                if (asks_literal(ctx, ty->as.func.params[i].type, sub, depth + 1u)) return true;
            return asks_literal(ctx, ty->as.func.ret, sub, depth + 1u);
        case TC_TY_NOMINAL:
            for (uint32_t i = 0; i < ty->as.nominal.type_arg_count; ++i)
                if (asks_literal(ctx, ty->as.nominal.type_args[i], sub, depth + 1u)) return true;
            return false;
        default: return false;
    }
}

/* The literals in a receiver get the types they have alone when the signature asks for a member of one. */
static void settle_receiver(TcContext *ctx, const TcSpecCand *cand, const TcSubst *sub) {
    if (!ctx->opts.image || !sub->self_type || !tc_type_has_variable(ctx, sub->self_type, 0)) return;
    bool asks = asks_literal(ctx, cand->ret_type, sub, 0);
    for (uint32_t i = 0; i < cand->param_count && !asks; ++i) asks = asks_literal(ctx, cand->params[i].type, sub, 0);
    if (asks) tc_image_settle_literals(ctx, sub->self_type);
}

static bool has_variable(TcContext *ctx, TcType *ty, bool literals, unsigned depth) {
    if (!ty || ty->shape || depth > 24u) return false;
    if (ty->kind == TC_TY_VAR) ty = tc_resolve(ctx, ty);
    for (uint32_t i = 0; ty->opaque && i < ty->opaque->arg_count; ++i)      /* those of the function that hands it out */
        if (has_variable(ctx, ty->opaque->args[i], literals, depth + 1u)) return true;
    switch (ty->kind) {
        case TC_TY_VAR: return literals || ctx->tvars[ty->as.var.id].lit_kind == TC_LIT_NONE;
        case TC_TY_OPTIONAL: case TC_TY_ARRAY: case TC_TY_SET: case TC_TY_METATYPE:
            return has_variable(ctx, ty->as.inner, literals, depth + 1u);
        case TC_TY_DICT:
            return has_variable(ctx, ty->as.dict.key, literals, depth + 1u) ||
                   has_variable(ctx, ty->as.dict.val, literals, depth + 1u);
        case TC_TY_TUPLE:
            for (uint32_t i = 0; i < ty->as.tuple.count; ++i)
                if (has_variable(ctx, ty->as.tuple.elems[i].type, literals, depth + 1u)) return true;
            return false;
        case TC_TY_FUNC:
            for (uint32_t i = 0; i < ty->as.func.param_count; ++i)
                if (has_variable(ctx, ty->as.func.params[i].type, literals, depth + 1u)) return true;
            return has_variable(ctx, ty->as.func.ret, literals, depth + 1u);
        case TC_TY_NOMINAL:
            if (ty->as.nominal.type_def_idx < ctx->typedef_count) {
                const TcTypeDef *td = &ctx->typedefs[ty->as.nominal.type_def_idx];
                for (uint32_t i = 0; i < td->part_count; ++i)
                    if (has_variable(ctx, td->parts[i], literals, depth + 1u)) return true;
            }
            for (uint32_t i = 0; i < ty->as.nominal.type_arg_count; ++i)
                if (has_variable(ctx, ty->as.nominal.type_args[i], literals, depth + 1u)) return true;
            return false;
        default: return false;
    }
}

/* The type of an argument that starts with a member such as `.percent`, while nothing says what it is. */
static TcType *open_member_parameter(TcContext *ctx, const TcSpecCand *cand, const AstExpr *arg, TcType *want) {
    if (!ctx->opts.image || !cand->rules || !arg || !tc_expr_starts_with_implicit_member(arg)) return NULL;
    TcType *param = tc_resolve(ctx, want);
    while (param->kind == TC_TY_OPTIONAL) param = tc_resolve(ctx, param->as.inner);
    return param->kind == TC_TY_VAR ? param : NULL;
}

/* `_openExistential(x, do: f)` gives a generic f the value inside of x. */
static void take_opened(TcContext *ctx, const TcSpecCand *cand, const TcSubst *sub, TcType *box) {
    const TcType *f = tc_resolve(ctx, cand->params[1].type);
    if (f->kind != TC_TY_FUNC || f->as.func.param_count != 1) return;
    TcType *inside = tc_resolve(ctx, tc_subst(ctx, f->as.func.params[0].type, sub, 0));
    if (inside->kind == TC_TY_VAR) (void)tc_unify(ctx, inside, box, NULL);
}

/* `x: T = 1` with T: ExpressibleByIntegerLiteral serves for every T, so that it says nothing about T. */
static bool serves_every_type(TcContext *ctx, const TcSpecCand *cand, uint32_t param, const AstExpr *value) {
    uint32_t owner = cand->owner_type_idx;
    const bool member = owner < ctx->typedef_count, failed = ctx->spec_had_error;
    const uint32_t outer = tc_push_gen_params(ctx, member ? ctx->typedefs[owner].gen_params : NULL,
                                              member ? ctx->typedefs[owner].gen_param_count : 0);
    TcType *self = member ? tc_build_owner_self_type(ctx, &ctx->typedefs[owner], owner) : NULL;
    TcBodyScope bounds;
    (void)tc_enter_bounds(ctx, &bounds, self, &owner, cand->extension_where, cand->gen_params, cand->gen_param_count,
                          &cand->declaration->as.func_decl.where_clause);
    const bool serves = tc_fits_as_written(ctx, value, argument_context(ctx, cand, param, cand->params[param].type));
    tc_leave_bounds(ctx, &bounds);
    tc_pop_gen_params(ctx, outer);
    ctx->spec_had_error = failed;
    return serves;
}

/* f<T: P = S()>: an argument left out binds a parameter that nothing else
 * has fixed to the type of its default value. */
static void infer_from_defaults(TcContext *ctx, TcSpecCand *cand, TcSubst *sub, const uint32_t *map, uint32_t total,
                                TcOuterCall *here) {
    const AstDecl *d = cand->declaration;
    if (!d || (d->kind != DECL_FUNC && d->kind != DECL_INIT)) return;
    TcType *saved_self = ctx->cur_self_type;
    uint32_t saved_owner = ctx->cur_owner_idx;
    uint32_t saved_file = ctx->cur_file;
    if (cand->is_member && cand->owner_type_idx < ctx->typedef_count) {
        TcType *owner = cand->self_type ? cand->self_type
            : tc_build_owner_self_type(ctx, &ctx->typedefs[cand->owner_type_idx], cand->owner_type_idx);
        ctx->cur_owner_idx = cand->owner_type_idx;
        ctx->cur_self_type = owner && tc_resolve(ctx, owner)->kind != TC_TY_METATYPE ? tc_mk_meta_of(ctx, owner) : owner;
    }
    if (cand->ext_file) ctx->cur_file = cand->ext_file - 1u;
    for (uint32_t i = 0; i < cand->param_count && i < d->as.func_decl.param_count; ++i) {
        const AstExpr *value = d->as.func_decl.params[i].default_val;
        bool given = !value;
        for (uint32_t k = 0; k < total && !given; ++k) given = map[k] == i;
        if (given) continue;
        /* In a declaration (type: T.Type = T.self), the default repeats the
         * callee's type variable. Looking up T at the call site can capture
         * an unrelated outer parameter with the same spelling. */
        const TcType *formal = tc_resolve(ctx, cand->params[i].type);
        if (formal->kind == TC_TY_METATYPE) {
            const TcType *inner = tc_resolve(ctx, formal->as.inner);
            const AstExpr *e = tc_unwrap_parens(value);
            if (inner->kind == TC_TY_GEN_PARAM && e->kind == EXPR_MEMBER && sv_eq_cstr(e->as.member.member.name, "self")) {
                const AstExpr *base = e->as.member.base;
                if (base && base->kind == EXPR_IDENT && sv_eq(base->as.ident.name, inner->as.gen_param.name)) continue;
            }
        }
        TcType *want = argument_context(ctx, cand, i, tc_subst(ctx, cand->params[i].type, sub, 0));
        if (!has_variable(ctx, want, false, 0)) continue;
        int32_t cost = 0;
        bool silent = ctx->silent, failed = ctx->spec_had_error;
        ctx->silent = true;
        ctx->spec_had_error = false;
        here->param = open_member_parameter(ctx, cand, value, want);
        here->member_of = NULL;
        ctx->outer_call = here;
        TcType *have = tc_check_expr(ctx, value, want, false);
        bool ok = !ctx->spec_had_error && tc_assignable(ctx, have, want, &cost);
        /* If the default says it, it does so alone, before the call. */
        if (ok && has_variable(ctx, want, true, 0) && !serves_every_type(ctx, cand, i, value))
            tc_default_type_literals(ctx, want, value->loc, 0);
        ctx->outer_call = here->next;
        if (!ok) cand->saw_unknown = true;
        ctx->silent = silent;
        ctx->spec_had_error = failed;
    }
    ctx->cur_self_type = saved_self;
    ctx->cur_owner_idx = saved_owner;
    ctx->cur_file = saved_file;
}

/* Whether an argument has no error with this context. Nothing stays of the attempt. */
static bool fits_context(TcContext *ctx, const AstExpr *arg, TcType *want) {
    uint32_t mark = tc_trail_mark(ctx), dots = ctx->dot_resolutions, overloads = ctx->overload_resolutions;
    bool silent = ctx->silent, failed = ctx->spec_had_error;
    int32_t cost = ctx->spec_cost;
    ctx->silent = true;
    ctx->spec_had_error = false;
    (void)tc_check_expr(ctx, arg, want, false);
    bool fits = !ctx->spec_had_error;
    tc_trail_rollback(ctx, mark);
    ctx->silent = silent;
    ctx->spec_had_error = failed;
    ctx->spec_cost = cost;
    ctx->dot_resolutions = dots;
    ctx->overload_resolutions = overloads;
    return fits;
}

/* The argument of a pointer parameter. The parameter says nothing about a place, and a value that
 * has another type of its own can still be converted. */
static TcType *pointer_operand(TcContext *ctx, const AstExpr *arg, TcType *want) {
    if (!arg || arg->kind == EXPR_INOUT) return tc_check_expr(ctx, arg, NULL, false);
    bool fits = fits_context(ctx, arg, want) || !fits_context(ctx, arg, NULL);
    return tc_check_expr(ctx, arg, fits ? want : NULL, false);
}

/* The type that a call names without its generic arguments, for a call with an argument that needs
 * them, or the array of such calls. NULL for any other expression. */
static TcType *made_type(TcContext *ctx, const AstExpr *arg) {
    if (arg && arg->kind == EXPR_ARRAY && arg->as.array.elem_count) {
        TcType *elem = made_type(ctx, arg->as.array.elems[0]);
        return elem ? tc_mk_array(ctx, elem) : NULL;
    }
    if (!arg || arg->kind != EXPR_CALL) return NULL;
    const AstExpr *callee = arg->as.call.callee;
    bool waits = arg->as.call.trailer_count != 0;
    for (uint32_t i = 0; i < arg->as.call.arg_count && !waits; ++i)
        waits = argument_priority(ctx, arg->as.call.args[i].value, NULL) >= 2u;
    if (!waits || (callee->kind != EXPR_IDENT && callee->kind != EXPR_MEMBER) || !tc_names_type(ctx, callee)) return NULL;
    TcType *type = tc_unwrap_alias(ctx, tc_resolve(ctx, tc_metatype_instance(ctx, callee)));
    uint32_t tid = type->kind == TC_TY_NOMINAL ? type->as.nominal.type_def_idx : TC_NO_INDEX;
    return tid < ctx->typedef_count && type->as.nominal.type_arg_count ? tc_open_owner(ctx, type, tid) : NULL;
}

/* Whether a rule has said what one of the arguments of the type is. */
static bool knows_argument(TcContext *ctx, TcType *type) {
    while (type->kind == TC_TY_ARRAY) type = tc_resolve(ctx, type->as.inner);
    for (uint32_t i = 0; type->kind == TC_TY_NOMINAL && i < type->as.nominal.type_arg_count; ++i)
        if (!has_variable(ctx, type->as.nominal.type_args[i], true, 0)) return true;
    return false;
}

/* In people.sorted(using: ByKey(\.age)) for sorted<C: Order>(using: C) where C.Item == Element, the
 * argument says that C is a ByKey, and the rule then says of what, which is what `\.age` needs. */
static bool open_with_rules(TcContext *ctx, const TcSpecCand *cand, TcSubst *sub, const AstExpr *arg, TcType *want) {
    want = tc_resolve(ctx, want);
    if (!ctx->opts.image || want->kind != TC_TY_VAR || ctx->tvars[want->as.var.id].lit_kind != TC_LIT_NONE) return false;
    uint32_t mark = tc_trail_mark(ctx);
    TcType *made = made_type(ctx, arg);
    if (made && tc_unify(ctx, want, made, NULL) && tc_bind_projections(ctx, sub, false) &&
        (!cand->rules || tc_image_requirements(ctx, cand->rules, sub, false) != TC_IMAGE_NO) &&
        knows_argument(ctx, made) && fits_context(ctx, arg, want)) return true;
    tc_trail_rollback(ctx, mark);
    return false;
}

/* Gives the literals among the arguments so far the types that they have alone. */
static void settle_literals(TcContext *ctx, const TcSubst *sub) {
    if (sub->self_type) tc_image_settle_literals(ctx, sub->self_type);
    for (uint32_t i = 0, count = sub->count; i < count; ++i) {
        TcType *t = tc_resolve(ctx, sub->pairs[i].replacement), *alone = tc_literal_default(ctx, t);
        if (t->kind == TC_TY_VAR && alone != t) (void)tc_unify(ctx, t, alone, NULL);
    }
}

/* In lists.joined(separator: ["-"]) the literal says that the separator is an array, and the rules
 * of the call then say of what. The same holds for a closure that returns such a value, and for a
 * call in the argument, which gives `made` for a type that is still `open`.
 * True when the rules said something; nothing is bound otherwise. */
bool tc_ask_outer_call(TcContext *ctx, TcType *open, TcType *made) {
    if (!ctx->opts.image || !ctx->outer_call) return false;
    /* In `reduce(0) { max($0, $1) }` the result is what the 0 gets: the values still decide that. */
    open = tc_resolve(ctx, open);
    if (open->kind == TC_TY_VAR && ctx->tvars[open->as.var.id].lit_kind != TC_LIT_NONE) return false;
    uint32_t mark = tc_trail_mark(ctx), places = open_places(ctx, made, 0);
    /* The strings of ["ab", "cd"] have characters only once the literals are strings. */
    for (unsigned settled = 0; places && settled < 2u; ++settled) {
        if (settled) settle_literals(ctx, ctx->outer_call->sub);
        bool holds = tc_unify(ctx, open, made, NULL);
        for (const TcOuterCall *o = ctx->outer_call; holds && o; o = o->next) {
            TcSubst sub = *o->sub;
            holds = tc_bind_projections(ctx, &sub, false) &&
                    (!o->rules || tc_image_requirements(ctx, o->rules, &sub, false) != TC_IMAGE_NO);
        }
        if (holds && open_places(ctx, made, 0) < places) return true;
        /* What is only a literal still can be what another argument is: reduce(0) { max($0, $1) }. */
        bool literal = holds && !has_variable(ctx, made, false, 0);
        tc_trail_rollback(ctx, mark);
        if (literal) return false;
    }
    return false;
}

/* `by: .infinity` for a T.Stride: the literal that gives T is what it is alone. `for: .seconds(1)` for
 * a C.Instant.Duration: when no argument is a C, the default value of `clock: C` says what C is. */
static TcType *settle_owner(TcContext *ctx, TcSpecCand *cand, TcSubst *sub, const uint32_t *map, uint32_t total,
                            const AstExpr *arg, TcType *want, TcOuterCall *here) {
    TcType *open = tc_resolve(ctx, want);
    if (!ctx->opts.image || open->kind != TC_TY_VAR || ctx->tvars[open->as.var.id].lit_kind != TC_LIT_NONE ||
        !tc_awaits_context(arg, 0)) return want;
    uint32_t mark = tc_trail_mark(ctx);
    settle_literals(ctx, sub);
    if (tc_bind_projections(ctx, sub, false) && tc_resolve(ctx, want)->kind != TC_TY_VAR && fits_context(ctx, arg, want))
        return tc_resolve(ctx, want);
    tc_trail_rollback(ctx, mark);
    bool unknown = cand->saw_unknown;
    infer_from_defaults(ctx, cand, sub, map, total, here);
    if (tc_bind_projections(ctx, sub, false) && tc_resolve(ctx, want)->kind != TC_TY_VAR) return tc_resolve(ctx, want);
    tc_trail_rollback(ctx, mark);
    cand->saw_unknown = unknown;
    return want;
}

/* Whether a library parameter without an argument is of this generic type
 * alone. No default could tell what the type is, so the argument is missing. */
static bool left_to_default(TcContext *ctx, const TcSpecCand *cand, uint32_t id, const uint32_t *map, uint32_t total) {
    if (!cand->is_from_sdk || cand->declaration) return false;
    for (uint32_t i = 0; i < cand->param_count; ++i) {
        TcType *t = tc_resolve(ctx, cand->params[i].type);
        if (t->kind != TC_TY_GEN_PARAM || t->as.gen_param.id != id) continue;
        bool given = cand->params[i].is_variadic;
        for (uint32_t k = 0; k < total && !given; ++k) given = map[k] == i;
        if (!given) return true;
    }
    return false;
}

/* The table misses overloads that a framework adds next to the type of their
 * argument. A method that refuses a value of a framework may have one. */
static bool may_have_overload(TcContext *ctx, const TcSpecCand *cand, TcType *value) {
    if (!cand->is_from_sdk || !cand->is_member || cand->ref.origin != TC_ORIGIN_SDK) return false;
    value = tc_underlying_type(ctx, value);
    if (value->kind != TC_TY_NOMINAL || value->as.nominal.type_def_idx >= ctx->typedef_count) return false;
    const TcTypeDef *td = &ctx->typedefs[value->as.nominal.type_def_idx];
    return !td->ast_decl && td->module.len && !sv_eq_cstr(td->module, "Swift");
}

/* The result as the superclass that the context wants. `Sub<S>: Base<S.Element>` says so in the
 * parameters of the callee: while S is open, only its substitution has a type for S.Element. */
static TcType *result_as_superclass(TcContext *ctx, const TcSpecCand *cand, TcSubst *sub, TcType *ret, TcType *expected) {
    TcType *want = tc_underlying_type(ctx, expected), *own = cand->ret_type;
    while (want->kind == TC_TY_OPTIONAL) want = tc_unwrap_alias(ctx, tc_resolve(ctx, want->as.inner));
    if (!ctx->opts.image || cand->is_failable_init || want->kind != TC_TY_NOMINAL || !want->as.nominal.type_arg_count ||
        want->as.nominal.type_def_idx >= ctx->typedef_count || ret->kind != TC_TY_NOMINAL ||
        ctx->typedefs[want->as.nominal.type_def_idx].kind != TC_NOM_CLASS ||
        ret->as.nominal.type_def_idx == want->as.nominal.type_def_idx || !has_variable(ctx, ret, true, 0)) return ret;
    if (cand->is_init) own = tc_build_owner_self_type(ctx, &ctx->typedefs[cand->owner_type_idx], cand->owner_type_idx);
    TcType *super = own ? tc_as_superclass(ctx, own, want->as.nominal.type_def_idx) : NULL;
    return super && tc_bind_projections(ctx, sub, false) ? tc_subst(ctx, super, sub, 0) : ret;
}

/* The type a call has by itself when it does not fit the parameter. Its own overloads were
 * refused for their result then, which says nothing about its arguments. */
static TcType *own_type(TcContext *ctx, const AstExpr *arg, TcType *actual) {
    if (!arg || arg->kind != EXPR_CALL || (!ctx->spec_had_error && tc_resolve(ctx, actual)->kind != TC_TY_ERROR)) return actual;
    TcType *own = tc_try_context(ctx, arg, NULL);
    return own ? own : actual;
}

/* An Objective-C method called without its completion handler is the async one, which returns
 * what the handler would have been given. */
static bool returns_by_handler(TcContext *ctx, const TcSpecCand *cand, const uint32_t *map, uint32_t total) {
    if (!cand->is_objc || cand->is_init || !cand->param_count || (total && map[total - 1u] == cand->param_count - 1u)) return false;
    TcType *last = tc_unwrap_alias(ctx, tc_resolve(ctx, cand->params[cand->param_count - 1u].type));
    if (last->kind == TC_TY_OPTIONAL) last = tc_unwrap_alias(ctx, tc_resolve(ctx, last->as.inner));
    return last->kind == TC_TY_FUNC || last->kind == TC_TY_ERROR;
}

/* What the literals cost that got another than their default type since this mark. */
static int32_t literal_costs(TcContext *ctx, uint32_t mark) {
    int32_t cost = 0;
    for (uint32_t i = mark; i < ctx->trail_count; ++i) {
        const TcTypeVar *before = &ctx->trail[i].previous;
        TcType *type = tc_resolve(ctx, ctx->tvars[ctx->trail[i].var_id].bound);
        if (before->bound || !type || type->kind == TC_TY_VAR || type->kind == TC_TY_ERROR) continue;
        TcType *usual = before->lit_kind == TC_LIT_INT ? tc_mk_int(ctx) : before->lit_kind == TC_LIT_FLOAT ? tc_mk_double(ctx)
                      : before->lit_kind == TC_LIT_STRING ? tc_mk_string(ctx) : type;
        if (!tc_type_same(ctx, type, usual)) cost += tc_literal_cost(ctx, false, 1);
    }
    return cost;
}

/* Whether the type that a member such as `.percent` belongs to is one that the call around it can
 * take. A member alone fixes the parameter. Of a chain that starts with one, the end does. */
static bool fits_outer_call(TcContext *ctx, TcSpecCand *cand, TcSubst *sub) {
    TcOuterCall *outer = ctx->outer_call;
    if (!outer || !outer->param || !outer->member_of || cand->self_type != outer->member_of || outer->any_base) return true;
    TcType *type = tc_resolve(ctx, cand->self_type);
    if (type->kind == TC_TY_VAR || type->kind == TC_TY_ERROR) return true;
    uint32_t mark = tc_trail_mark(ctx);
    if (!tc_unify(ctx, outer->param, type, NULL) || !tc_bind_projections(ctx, outer->sub, false) ||
        tc_image_requirements(ctx, outer->rules, outer->sub, false) == TC_IMAGE_NO ||
        (sub && cand->rules && tc_image_requirements(ctx, cand->rules, sub, false) == TC_IMAGE_NO))
        return fail_candidate(cand, "type_mismatch", "the call around it cannot take its type");
    cand->cost += literal_costs(ctx, mark);
    if (outer->chain) tc_trail_rollback(ctx, mark);
    return true;
}

/* `box.font = Face()`, found through a key path by overloads that give different keys: a key whose value is no Face
 * is not the one. */
static bool fits_path_around(TcContext *ctx, TcSpecCand *cand, TcType *ret) {
    const TcOuterCall *outer = ctx->outer_call;
    if (!ctx->opts.image || !outer || !outer->path || open_places(ctx, ret, 0)) return true;
    TcSubst sub = *outer->sub;
    uint32_t mark = tc_trail_mark(ctx);
    bool holds = tc_bind_projections(ctx, &sub, false);
    tc_trail_rollback(ctx, mark);
    return holds || fail_candidate(cand, "ret_mismatch", "the call around it cannot take its value");
}

/* `.seconds(1)`, or a choice between such members. */
static bool is_member_of_place(const AstExpr *e) {
    while (e && e->kind == EXPR_TUPLE && e->as.tuple.elem_count == 1u && !e->as.tuple.elems[0].label.len) e = e->as.tuple.elems[0].value;
    if (e && e->kind == EXPR_TERNARY) return is_member_of_place(e->as.ternary.then_expr) && is_member_of_place(e->as.ternary.else_expr);
    if (e && e->kind == EXPR_ARRAY) {
        if (!e->as.array.elem_count) return false;
        for (uint32_t i = 0; i < e->as.array.elem_count; ++i)
            if (!is_member_of_place(e->as.array.elems[i])) return false;
        return true;
    }
    return e && tc_expr_starts_with_implicit_member(e);
}

static bool is_open_op_of_place(const AstExpr *e, unsigned depth);

static bool projected_input(TcContext *ctx, const TcType *param) {
    while (param && param->kind == TC_TY_OPTIONAL) param = param->as.inner;
    if (!param || param->kind != TC_TY_GEN_PARAM) return false;
    const uint32_t id = param->as.gen_param.id;
    return id < ctx->gen_slot_cap && ctx->gen_slots[id].projection;
}

/* For a parameter of type T.Item, a shorthand operand may depend on
 * another argument that selects T. Check that argument first, even if
 * the other operand already has a type. */
static bool projected_operator(TcContext *ctx, const AstExpr *arg, const TcType *param) {
    if (!projected_input(ctx, param)) return false;
    arg = tc_unwrap_parens(arg);
    return arg && arg->kind == EXPR_BINARY && tc_awaits_context(arg, 0);
}

/* True when another argument in pass 3 is not a bare implicit member (for
 * example `(x - .step) / 2`), so it should run before a bare implicit member. */
static bool has_pass3_value(TcContext *ctx, const TcSpecCand *cand, const AstCallArg *args, uint32_t n,
                            const AstTrailingClosure *trailing, const uint32_t *map,
                            uint32_t total, uint32_t skip) {
    for (uint32_t j = 0; j < total; ++j) {
        if (j == skip) continue;
        const AstExpr *other = j < n ? args[j].value : trailing[j - n].closure;
        if (!other || is_member_of_place(other) || is_open_op_of_place(other, 0) ||
            projected_operator(ctx, other, cand->params[map[j]].type) || other->kind == EXPR_KEYPATH ||
            is_init_ref_expr(other) || tc_is_literal_arithmetic(other)) continue;
        if ((literal_waits(ctx, cand, args, map, n, NULL, 0, j, NULL, NULL) ? 3u
             : argument_priority(ctx, other, NULL) + 1u) == 3u)
            return true;
    }
    return false;
}

/* Before language mode 6 a box that itself has all that the parameter asks for is not opened. */
static bool keep_fitting_boxes(TcContext *ctx, TcSpecCand *cand, TcSubst *sub, const TcRequirement *reqs, uint32_t nreq) {
    TcSpecCand trial = *cand;
    for (uint32_t k = 0; k < sub->count; ++k) {
        uint64_t all = sub->opened, bit = UINT64_C(1) << k;
        if (!(all & bit)) continue;
        sub->opened = all & ~bit;
        bool fits = !trial.rules || tc_image_requirements(ctx, trial.rules, sub, false) != TC_IMAGE_NO;
        for (uint32_t i = 0; fits && i < nreq; ++i)
            if (reqs[i].bound && reqs[i].lhs == sub->pairs[k].replacement) fits = satisfies_bound(ctx, &trial, reqs[i].lhs, reqs[i].bound, false);
        for (uint32_t i = 0; fits && i < cand->param_count; ++i) {
            TcType *type = tc_resolve(ctx, cand->params[i].type);
            if (type->kind == TC_TY_OPTIONAL) type = tc_resolve(ctx, type->as.inner);
            if (type->kind != TC_TY_METATYPE) continue;
            type = tc_resolve(ctx, type->as.inner);
            if (type->kind == TC_TY_GEN_PARAM && type->as.gen_param.id == sub->pairs[k].gen_id)
                return FAIL_CANDIDATE(cand, "type_mismatch", "cannot convert value of type 'any %s.Type' to expected argument type '%.*s.Type'",
                                      tc_ty_str(ctx, sub->pairs[k].replacement), (int)type->as.gen_param.name.len, type->as.gen_param.name.ptr);
        }
        if (!fits) sub->opened = all;
    }
    return true;
}

static TcType *required_array_element(TcContext *ctx, const TcSpecCand *cand, uint32_t gen_id, TcType *var,
                                      const TcRequirement *reqs, uint32_t nreq) {
    TcType *found = NULL;
    if (!ctx->opts.image) return NULL;
    for (uint32_t i = 0; cand->rules && i < cand->rules->count; ++i) {
        const TcImageRule *r = &cand->rules->items[i];
        if (r->kind != SDK_REQ_CONFORMS || !r->subject || r->subject->kind != TC_TY_GEN_PARAM ||
            r->subject->as.gen_param.id != gen_id || r->def == TC_NO_INDEX) continue;
        TcType *elem = tc_image_array_element(ctx, r->def);
        if (!elem) continue;
        if (found && !tc_type_same(ctx, found, elem)) return NULL;
        found = elem;
    }
    for (uint32_t i = 0; i < nreq; ++i) {
        TcType *lhs = reqs[i].lhs ? tc_resolve(ctx, reqs[i].lhs) : NULL;
        if (!lhs || lhs != var || !reqs[i].bound) continue;
        const AstType *parts[16];
        uint32_t count = tc_bound_parts(ctx, reqs[i].bound, parts, 0, 16u);
        for (uint32_t k = 0; k < count; ++k) {
            uint32_t def = resolve_bound_def(ctx, cand, parts[k]);
            if (def == TC_NO_INDEX) continue;
            TcType *elem = tc_image_array_element(ctx, def);
            if (!elem) continue;
            if (found && !tc_type_same(ctx, found, elem)) return NULL;
            found = elem;
        }
    }
    return found;
}

static TcType *projected_element(TcContext *ctx, const TcSubst *sub, uint32_t gen_id) {
    for (TcProjection *p = ctx->projections[gen_id % 4096u]; p; p = p->next) {
        if (p->base_id != gen_id || !sv_eq_cstr(p->member, "Element")) continue;
        uint32_t pid = p->type->as.gen_param.id;
        for (uint32_t j = 0; j < sub->count; ++j) {
            if (sub->pairs[j].gen_id != pid) continue;
            TcType *elem = tc_resolve(ctx, sub->pairs[j].replacement);
            if (elem->kind != TC_TY_VAR && elem->kind != TC_TY_ERROR)
                return elem;
        }
    }
    return NULL;
}

static TcType *empty_array_element(TcContext *ctx, const TcSpecCand *cand, const TcSubst *sub, uint32_t gen_id,
                                   TcType *var, const TcRequirement *reqs, uint32_t nreq) {
    TcType *found = required_array_element(ctx, cand, gen_id, var, reqs, nreq);
    if (!found && sub) found = projected_element(ctx, sub, gen_id);
    return found ? found : tc_mk_any(ctx);
}

/* Takes back a trial binding that a protocol of the program does not allow. */
static bool keeps_rules(TcContext *ctx, TcSpecCand *cand, TcSubst *sub, const TcRequirement *reqs, uint32_t nreq, uint32_t mark) {
    const char *reason = cand->fail_reason, *detail = cand->fail_detail;
    const int32_t cost = cand->cost;
    bool can = !cand->rules || tc_image_requirements(ctx, cand->rules, sub, false) != TC_IMAGE_NO;
    for (uint32_t i = 0; can && !(cand->image_id && cand->rules && !cand->rules->unknown) && i < nreq; ++i)
        can = satisfies_bound(ctx, cand, reqs[i].lhs, reqs[i].bound, false);
    if (!can) {
        tc_trail_rollback(ctx, mark);
        cand->cost = cost;
    }
    cand->fail_reason = reason;
    cand->fail_detail = detail;
    return can;
}

/* While trying receiver overloads for f(x.g().h()!), the result of h can
 * bind f's parameter but fail its bounds. Only the call at the end of the
 * argument chain should answer to those bounds. The caller rolls back. */
bool tc_outer_accepts_member(TcContext *ctx, const AstExpr *member, TcType *result, TcType *expected) {
    const TcOuterCall *outer = ctx->outer_call;
    if (!outer || !outer->cand || !outer->arg || (!outer->rules && !outer->requirement_count)) return true;
    const AstExpr *arg = tc_unwrap_parens(outer->arg);
    while (arg && arg->kind == EXPR_FORCE_UNWRAP) arg = tc_unwrap_parens(arg->as.unary.inner);
    if (!arg || arg->kind != EXPR_CALL || tc_unwrap_parens(arg->as.call.callee) != member) return true;
    TcSpecCand trial = *outer->cand;
    TcSubst sub = *outer->sub;
    uint32_t mark = tc_trail_mark(ctx);
    return result && result->kind != TC_TY_ERROR && tc_assignable(ctx, result, expected, &(int32_t){0}) &&
           keeps_rules(ctx, &trial, &sub, outer->requirements, outer->requirement_count, mark);
}

/* For a K: KeyPath<Root, Value> a key path is read as that class. Measured: K is the class that the path has if its root
 * is written, as in `\Sleep.start`, and the class of the bound in `\.start`. */
static TcType *path_bound(TcContext *ctx, const TcSpecCand *cand, const TcSubst *sub, const TcRequirement *reqs,
                          uint32_t count, const AstExpr *arg, TcType *want) {
    TcType *open = tc_resolve(ctx, want);
    if (!arg || arg->kind != EXPR_KEYPATH || open->kind != TC_TY_VAR) return NULL;
    for (uint32_t i = 0; i < count; ++i)
        if (reqs[i].super && tc_resolve(ctx, reqs[i].lhs) == open) return reqs[i].super;
    for (uint32_t i = 0; cand->rules && i < cand->rules->count; ++i) {
        const TcImageRule *r = &cand->rules->items[i];
        if (r->kind == SDK_REQ_SUPERCLASS && r->other && tc_resolve(ctx, tc_subst(ctx, r->subject, sub, 0)) == open)
            return tc_subst(ctx, r->other, sub, 0);
    }
    return NULL;
}

bool tc_is_of_header(const TcContext *ctx, const TcSpecCand *cand) {
    SdkDecl d;
    if (cand->image_id && sdk_decl(ctx->opts.image, cand->image_id, &d) && (d.flags & SDK_DECL_FROM_CLANG))
        return true;
    if (cand->ref.origin == TC_ORIGIN_MODULE && cand->ref.kind == TC_REF_FUNC && cand->ref.binding) {
        const TcModule *m = tc_module_of_file(ctx, ((const TcSymbol *)cand->ref.binding)->file);
        return m && m->source.from_c;
    }
    if (cand->is_value) {
        const TcModule *m = cand->owner_type_idx < ctx->typedef_count
            ? tc_module_of_file(ctx, ctx->typedefs[cand->owner_type_idx].file) : NULL;
        return m && m->source.from_c;
    }
    if (cand->ref.origin == TC_ORIGIN_MODULE && cand->is_member && cand->declaration &&
        cand->declared_in && cand->declared_in - 1u < ctx->typedef_count) {
        const TcTypeDef *td = &ctx->typedefs[cand->declared_in - 1u];
        for (uint32_t i = 0; i < td->member_count; ++i) {
            if (td->members[i].ast_decl != cand->declaration) continue;
            const TcModule *m = tc_module_of_file(ctx, td->members[i].file);
            return m && m->source.from_c;
        }
    }
    return false;
}

/* Whether a member or an element is asked of the result of this call. */
static bool is_continued(const TcContext *ctx) {
    bool optional = false;
    return ctx->opts.image && ctx->member_of && ctx->current_expr && ctx->current_expr->kind == EXPR_CALL &&
           tc_used_base(ctx->member_of, &optional) == ctx->current_expr;
}

/* Whether every unresolved type variable in `ty` is already referenced by `expected`. */
static bool open_vars_in(TcContext *ctx, TcType *ty, TcType *expected, unsigned depth) {
    if (!ty || depth > 24u) return true;
    ty = tc_resolve(ctx, ty);
    switch (ty->kind) {
        case TC_TY_VAR:
            return ctx->tvars[ty->as.var.id].lit_kind != TC_LIT_NONE || tc_occurs(ctx, ty->as.var.id, expected, 0);
        case TC_TY_OPTIONAL: case TC_TY_ARRAY: case TC_TY_SET: case TC_TY_METATYPE:
            return open_vars_in(ctx, ty->as.inner, expected, depth + 1u);
        case TC_TY_DICT:
            return open_vars_in(ctx, ty->as.dict.key, expected, depth + 1u) &&
                   open_vars_in(ctx, ty->as.dict.val, expected, depth + 1u);
        case TC_TY_TUPLE:
            for (uint32_t i = 0; i < ty->as.tuple.count; ++i)
                if (!open_vars_in(ctx, ty->as.tuple.elems[i].type, expected, depth + 1u)) return false;
            return true;
        case TC_TY_FUNC:
            for (uint32_t i = 0; i < ty->as.func.param_count; ++i)
                if (!open_vars_in(ctx, ty->as.func.params[i].type, expected, depth + 1u)) return false;
            return open_vars_in(ctx, ty->as.func.ret, expected, depth + 1u) &&
                   (!ty->as.func.thrown || open_vars_in(ctx, ty->as.func.thrown, expected, depth + 1u));
        case TC_TY_NOMINAL:
            for (uint32_t i = 0; i < ty->as.nominal.type_arg_count; ++i)
                if (!open_vars_in(ctx, ty->as.nominal.type_args[i], expected, depth + 1u)) return false;
            return true;
        default: return true;
    }
}

/* `same(k, { $0 == $1() }, .one)`: what the closure does with U says what U is. */
/* Whether a protocol/type constraint on a tvar already supplies the leading static member of `arg`. */
static bool constraint_has_implicit_member(TcContext *ctx, const AstType *constraint, const AstExpr *arg) {
    const AstExpr *lead = tc_leading_implicit_member(arg);
    if (!constraint || !lead) return false;
    TcType *ct = tc_resolve_ast_type(ctx, constraint);
    if (!ct || tc_resolve(ctx, ct)->kind == TC_TY_ERROR) return true;
    uint32_t tid = tc_get_type_def_for_type(ctx, ct);
    if (tid == TC_NO_INDEX) return true;
    uint32_t nm = 0;
    (void)tc_all_members(ctx, tid, lead->as.ident.name, true, false, &nm);
    return nm > 0;
}

static bool closure_decides(TcContext *ctx, const TcSpecCand *cand, const AstCallArg *args, uint32_t n,
                            const AstTrailingClosure *trailing, uint32_t nt, const uint32_t *map, uint32_t of) {
    const TcType *own = tc_resolve(ctx, argument_context(ctx, cand, map[of], cand->params[map[of]].type));
    if (own->kind != TC_TY_GEN_PARAM) return false;
    for (uint32_t i = 0; i < n + nt; ++i) {
        const AstExpr *arg = i < n ? args[i].value : trailing[i - n].closure;
        if (i != of && arg && arg->kind == EXPR_CLOSURE && !cand->params[map[i]].facts.autoclosure &&
            tc_names_param(ctx, cand->params[map[i]].type, own->as.gen_param.id, 0)) return true;
    }
    return false;
}

/* A named function taking several arguments can satisfy (Element) -> R
 * when a sibling supplies a tuple for Element. Read that sibling first. */
static bool waits_for_tuple(TcContext *ctx, const AstExpr *arg, TcType *param, const TcSubst *sub) {
    if (!arg || (arg->kind != EXPR_IDENT && arg->kind != EXPR_MEMBER) ||
        !param || param->kind != TC_TY_FUNC || param->as.func.param_count != 1u) return false;
    TcType *input = tc_subst(ctx, param->as.func.params[0].type, sub, 0);
    if (!input || tc_resolve(ctx, input)->kind != TC_TY_VAR) return false;
    TcType *value = tc_try_context(ctx, arg, NULL);
    if (value) value = tc_unwrap_alias(ctx, tc_resolve(ctx, value));
    return value && value->kind == TC_TY_FUNC && value->as.func.param_count > 1u;
}

static bool is_literal(const AstExpr *e) {
    if (e && e->kind == EXPR_PREFIX && e->as.op_expr.rhs && sv_eq_cstr(e->as.op_expr.op, "-")) e = e->as.op_expr.rhs;
    return e && (e->kind == EXPR_INT || e->kind == EXPR_FLOAT || e->kind == EXPR_STRING || e->kind == EXPR_STRING_INTERP ||
                 e->kind == EXPR_BOOL || e->kind == EXPR_ARRAY || e->kind == EXPR_DICT);
}

/* An operator expression whose operands all await context (e.g. `.now + .microseconds(50)`). */
static bool is_open_op_of_place(const AstExpr *e, unsigned depth) {
    e = tc_unwrap_parens(e);
    if (!e || depth > 24u) return false;
    if (e->kind == EXPR_BINARY) {
        const AstExpr *l = e->as.op_expr.lhs, *r = e->as.op_expr.rhs;
        return (is_member_of_place(l) || is_literal(l) || is_open_op_of_place(l, depth + 1u)) &&
               (is_member_of_place(r) || is_literal(r) || is_open_op_of_place(r, depth + 1u));
    }
    if (e->kind == EXPR_PREFIX || e->kind == EXPR_POSTFIX) {
        const AstExpr *inner = e->as.op_expr.lhs ? e->as.op_expr.lhs : e->as.op_expr.rhs;
        return is_member_of_place(inner) || is_open_op_of_place(inner, depth + 1u);
    }
    return false;
}

/* Which parameter of a function type is a `gen_id` or a function that gives one. */
static bool find_lifted(TcContext *ctx, TcType *type, uint32_t gen_id, TcLift *out) {
    type = tc_resolve(ctx, type);
    if (type->kind == TC_TY_OPTIONAL) type = tc_resolve(ctx, type->as.inner);
    for (uint32_t i = 0; type->kind == TC_TY_FUNC && i < type->as.func.param_count; ++i) {
        const TcType *p = tc_resolve(ctx, type->as.func.params[i].type);
        out->called = p->kind == TC_TY_FUNC && !p->as.func.param_count;
        if (out->called) p = tc_resolve(ctx, p->as.func.ret);
        out->param = i;
        if (p->kind == TC_TY_GEN_PARAM && p->as.gen_param.id == gen_id) return true;
    }
    return false;
}

/* A generic parameter of the call that nothing but literals decides, and a closure that is given one. */
static void prepare_lift(TcContext *ctx, const TcSpecCand *cand, const AstCallArg *args, uint32_t n,
                         const AstTrailingClosure *trailing, uint32_t nt, const uint32_t *map, TcLift *lift) {
    for (uint32_t g = 0; g < cand->gen_param_count; ++g) {
        const uint32_t id = cand->gen_params[g].id;
        bool literal = false, other = false;
        TcLift found = {.gen_id = id};
        for (uint32_t i = 0; i < n + nt; ++i) {
            const AstExpr *arg = i < n ? args[i].value : trailing[i - n].closure;
            TcType *type = cand->params[map[i]].type;
            const TcType *value = tc_resolve(ctx, argument_context(ctx, cand, map[i], type));
            if (value->kind == TC_TY_GEN_PARAM && value->as.gen_param.id == id) {
                if (is_literal(arg)) literal = true;
                else other = true;
            } else if (tc_names_param(ctx, type, id, 0)) {
                if (!arg || arg->kind != EXPR_CLOSURE || found.closure || !find_lifted(ctx, type, id, &found)) other = true;
                else found.closure = arg;
            }
        }
        bool annotated_param = found.closure && !found.called && found.param < found.closure->as.closure.param_count &&
                               found.closure->as.closure.params[found.param].type != NULL;
        if (literal && !other && found.closure && (found.closure->as.closure.body_count == 1 || annotated_param)) {
            *lift = found;
            return;
        }
    }
}

static StrView bound_name(const AstClosureParam *p) { return p->second_name.name.len ? p->second_name.name : p->first_name.name; }

/* An operator takes `operand`, of the type `type`, as a `want`. */
void tc_note_operand(TcContext *ctx, const AstExpr *operand, const TcType *type, TcType *want) {
    TcLift *lift = ctx->lift;
    const bool deferred_dict = type && type->kind == TC_TY_VAR && want && want->kind != TC_TY_VAR;
    if (!lift || !lift->closure || lift->want || (!deferred_dict && (want->kind != TC_TY_OPTIONAL || !type || type->kind == TC_TY_OPTIONAL)) ||
        tc_type_has_variable(ctx, want, 0)) return;
    if (lift->called) {
        if (operand->kind != EXPR_CALL || operand->as.call.arg_count) return;
        operand = tc_unwrap_parens(operand->as.call.callee);
    }
    if (operand->kind != EXPR_IDENT) return;
    const StrView name = operand->as.ident.name;
    const AstExpr *c = lift->closure;
    char dollar[16];
    snprintf(dollar, sizeof dollar, "$%u", lift->param);
    if (c->as.closure.param_count ? lift->param < c->as.closure.param_count && sv_eq(name, bound_name(&c->as.closure.params[lift->param]))
                                  : sv_eq_cstr(name, dollar)) lift->want = tc_image_written_out(ctx, want);
}

/* Array covariance when a generic parameter `S` requires `S.Element == T` (e.g. `append(contentsOf:)`):
 * passing `[Sub]` where `S.Element == Base` / `any P` / `Sub?` widens `S` to `[T]`. */
static TcType *widen_array_for_element(TcContext *ctx, const TcSpecCand *cand, const TcSubst *sub,
                                       TcType *actual, TcType *want, TcType *want_before, int32_t *cost) {
    TcType *a = tc_underlying_type(ctx, actual);
    TcType *wb = want_before && want_before->kind == TC_TY_VAR ? want_before : NULL;
    TcType *w = tc_resolve(ctx, want);
    if (a->kind != TC_TY_ARRAY || (w->kind != TC_TY_VAR && !wb)) return actual;
    if (w->kind != TC_TY_VAR && (w->kind != TC_TY_ARRAY || !tc_type_same(ctx, a, w))) return actual;
    TcType *ae = tc_resolve(ctx, a->as.inner);
    if (ae->kind == TC_TY_VAR || ae->kind == TC_TY_ERROR || tc_type_has_unknown(ctx, ae, 0)) return actual;
    uint32_t gen_id = UINT32_MAX;
    for (uint32_t i = 0; i < cand->gen_param_count && gen_id == UINT32_MAX; ++i) {
        TcType *rep = tc_subst_lookup(sub, cand->gen_params[i].id);
        if (rep && (rep == wb || tc_resolve(ctx, rep) == w)) gen_id = cand->gen_params[i].id;
    }
    if (gen_id == UINT32_MAX) return actual;
    for (TcProjection *p = ctx->projections[gen_id % 4096u]; p; p = p->next) {
        if (p->base_id != gen_id || !sv_eq_cstr(p->member, "Element")) continue;
        TcType *elem = tc_subst_lookup(sub, p->type->as.gen_param.id);
        if (!elem) continue;
        elem = tc_underlying_type(ctx, elem);
        if (elem->kind == TC_TY_VAR || elem->kind == TC_TY_ERROR || tc_type_has_unknown(ctx, elem, 0)) continue;
        if (tc_type_same(ctx, ae, elem)) return actual;
        uint32_t mk = tc_trail_mark(ctx);
        int32_t c = 0;
        if (tc_assignable(ctx, ae, elem, &c)) {
            TcType *widened = tc_mk_array(ctx, elem);
            if (wb && w->kind != TC_TY_VAR) ctx->tvars[wb->as.var.id].bound = widened;
            if (cost) *cost += c + tc_conversion_cost(ctx, TC_CONV_ELEMENTS, 0);
            return widened;
        }
        tc_trail_rollback(ctx, mk);
    }
    return actual;
}

/* Optional promotion across sibling arguments of the same generic parameter:
 * e.g. `f(str, optStr)` where `p` is `T` or `@autoclosure () throws -> T` widens `T` from `String` to `String?`. */
static bool param_is_direct_gen(TcContext *ctx, const TcSpecCand *cand, uint32_t pi, uint32_t gen_id) {
    (void)ctx;
    const TcFuncParamInfo *p = &cand->params[pi];
    if (p->is_inout) return false;
    TcType *pt = p->type;
    if (!pt) return false;
    if (pt->kind == TC_TY_FUNC && p->facts.autoclosure) pt = pt->as.func.ret;
    return pt && pt->kind == TC_TY_GEN_PARAM && pt->as.gen_param.id == gen_id;
}

static bool type_mentions_gen(TcContext *ctx, const TcType *t, uint32_t gen_id, uint32_t depth) {
    if (!t || depth > 16u) return false;
    switch (t->kind) {
        case TC_TY_GEN_PARAM: return t->as.gen_param.id == gen_id;
        case TC_TY_VAR: return false;
        case TC_TY_OPTIONAL: case TC_TY_ARRAY: case TC_TY_SET: case TC_TY_METATYPE:
            return type_mentions_gen(ctx, t->as.inner, gen_id, depth + 1u);
        case TC_TY_DICT:
            return type_mentions_gen(ctx, t->as.dict.key, gen_id, depth + 1u) ||
                   type_mentions_gen(ctx, t->as.dict.val, gen_id, depth + 1u);
        case TC_TY_TUPLE:
            for (uint32_t i = 0; i < t->as.tuple.count; ++i)
                if (type_mentions_gen(ctx, t->as.tuple.elems[i].type, gen_id, depth + 1u)) return true;
            return false;
        case TC_TY_FUNC:
            for (uint32_t i = 0; i < t->as.func.param_count; ++i)
                if (type_mentions_gen(ctx, t->as.func.params[i].type, gen_id, depth + 1u)) return true;
            return type_mentions_gen(ctx, t->as.func.ret, gen_id, depth + 1u);
        case TC_TY_NOMINAL:
            for (uint32_t i = 0; i < t->as.nominal.type_arg_count; ++i)
                if (type_mentions_gen(ctx, t->as.nominal.type_args[i], gen_id, depth + 1u)) return true;
            return false;
        default: return false;
    }
}

static bool can_widen_optional_param(TcContext *ctx, const TcSpecCand *cand, const TcSubst *sub,
                                     const TcType *raw_want, TcType *want_now, TcType *actual,
                                     uint32_t *vid_out, uint32_t *extra_out) {
    if (!raw_want || raw_want->kind != TC_TY_VAR) return false;
    TcType *w = tc_underlying_type(ctx, want_now);
    TcType *a = tc_underlying_type(ctx, actual);
    if (w->kind == TC_TY_VAR || w->kind == TC_TY_ERROR || a->kind != TC_TY_OPTIONAL) return false;
    if (tc_type_has_unknown(ctx, a, 0) || tc_type_has_unknown(ctx, w, 0)) return false;
    uint32_t extra = 0;
    TcType *inner = a;
    while (inner->kind == TC_TY_OPTIONAL && !tc_type_same(ctx, tc_underlying_type(ctx, inner), w)) {
        inner = tc_unwrap_alias(ctx, tc_resolve(ctx, inner->as.inner));
        ++extra;
    }
    if (!extra || !tc_type_same(ctx, inner, w)) return false;
    uint32_t vid = raw_want->as.var.id, gen_id = UINT32_MAX;
    for (uint32_t k = 0; k < cand->gen_param_count; ++k) {
        TcType *rep = tc_subst_lookup(sub, cand->gen_params[k].id);
        if (rep && rep->kind == TC_TY_VAR && rep->as.var.id == vid) { gen_id = cand->gen_params[k].id; break; }
    }
    /* In an initializer the argument may infer a parameter of the nominal itself. */
    if (cand->is_init && gen_id == UINT32_MAX) {
        for (uint32_t k = 0; k < cand->owner_gen_param_count; ++k) {
            TcType *rep = tc_subst_lookup(sub, cand->owner_gen_params[k].id);
            if (rep && rep->kind == TC_TY_VAR && rep->as.var.id == vid) { gen_id = cand->owner_gen_params[k].id; break; }
        }
    }
    if (gen_id == UINT32_MAX) return false;
    for (uint32_t k = 0; k < cand->param_count; ++k) {
        if (type_mentions_gen(ctx, cand->params[k].type, gen_id, 0) && !param_is_direct_gen(ctx, cand, k, gen_id))
            return false;
    }
    if (vid_out) *vid_out = vid;
    if (extra_out) *extra_out = extra;
    return true;
}

static bool widen_optional_param(TcContext *ctx, TcSpecCand *cand, TcSubst *sub,
                                 const TcRequirement *reqs, uint32_t nreq,
                                 const TcType *raw_want, TcType *actual, TcType **want_io, int32_t *cost) {
    uint32_t vid = 0, extra = 0;
    if (!can_widen_optional_param(ctx, cand, sub, raw_want, *want_io, actual, &vid, &extra)) return false;
    TcType *a = tc_underlying_type(ctx, actual);
    uint32_t wmark = tc_trail_mark(ctx);
    tc_trail_push(ctx, vid);
    ctx->tvars[vid].bound = a;
    if (!keeps_rules(ctx, cand, sub, reqs, nreq, wmark)) return false;
    *want_io = a;
    if (cost) *cost += (int32_t)extra * tc_conversion_cost(ctx, TC_CONV_OPTIONAL, 0);
    return true;
}

/* Does a bound of this variable rule out the optional but admit its payload? */
static bool needs_optional_payload(TcContext *ctx, const TcSpecCand *cand, const TcSubst *sub,
                                   const TcRequirement *reqs, uint32_t nreq, uint32_t vid, TcType *a, TcType *inner) {
    bool needs_unwrap = false;
    for (uint32_t r = 0; r < nreq && !needs_unwrap; ++r) {
        TcType *lhs = tc_resolve(ctx, reqs[r].lhs);
        if (lhs->kind != TC_TY_VAR || lhs->as.var.id != vid) continue;
        if (reqs[r].bound) {
            TcSpecCand trial = *cand;
            trial.fail_reason = NULL;
            uint32_t mk = tc_trail_mark(ctx);
            bool a_ok = satisfies_bound(ctx, &trial, a, reqs[r].bound, false);
            tc_trail_rollback(ctx, mk);
            if (!a_ok) {
                trial = *cand;
                trial.fail_reason = NULL;
                mk = tc_trail_mark(ctx);
                bool i_ok = satisfies_bound(ctx, &trial, inner, reqs[r].bound, false);
                tc_trail_rollback(ctx, mk);
                if (i_ok) needs_unwrap = true;
            }
        }
        if (!needs_unwrap && reqs[r].super) {
            TcType *sup = tc_resolve(ctx, reqs[r].super);
            if (sup->kind == TC_TY_NOMINAL &&
                !tc_as_superclass(ctx, a, sup->as.nominal.type_def_idx) &&
                tc_as_superclass(ctx, inner, sup->as.nominal.type_def_idx))
                needs_unwrap = true;
        }
    }
    if (!needs_unwrap && cand->rules && !cand->rules->unknown) {
        for (uint32_t r = 0; r < cand->rules->count && !needs_unwrap; ++r) {
            const TcImageRule *item = &cand->rules->items[r];
            if (item->kind != SDK_REQ_CONFORMS && item->kind != SDK_REQ_SUPERCLASS) continue;
            TcType *lhs = tc_resolve(ctx, tc_subst(ctx, item->subject, sub, 0));
            if (lhs->kind != TC_TY_VAR || lhs->as.var.id != vid) continue;
            if (item->kind == SDK_REQ_CONFORMS && item->def != TC_NO_INDEX) {
                if (!tc_image_conforms_to_def(ctx, a, item->def) &&
                    tc_image_conforms_to_def(ctx, inner, item->def))
                    needs_unwrap = true;
            } else if (item->kind == SDK_REQ_SUPERCLASS && item->other) {
                TcType *sup = tc_resolve(ctx, tc_subst(ctx, item->other, sub, 0));
                if (sup->kind == TC_TY_NOMINAL &&
                    !tc_as_superclass(ctx, a, sup->as.nominal.type_def_idx) &&
                    tc_as_superclass(ctx, inner, sup->as.nominal.type_def_idx))
                    needs_unwrap = true;
            }
        }
    }
    return needs_unwrap;
}

static TcType *unwrap_iuo_for_generic_bounds(TcContext *ctx, const TcSpecCand *cand, const TcSubst *sub,
                                             const TcRequirement *reqs, uint32_t nreq,
                                             const TcType *want_raw, TcType *actual) {
    if (!want_raw || want_raw->kind != TC_TY_VAR || !actual) return actual;
    TcType *a = tc_underlying_type(ctx, actual);
    if (a->kind != TC_TY_OPTIONAL || !a->implicit_unwrap) return actual;
    TcType *inner = tc_unwrap_alias(ctx, tc_resolve(ctx, a->as.inner));
    if (inner->kind == TC_TY_ERROR || inner->kind == TC_TY_VAR) return actual;
    const uint32_t vid = want_raw->as.var.id;
    return needs_optional_payload(ctx, cand, sub, reqs, nreq, vid, a, inner) ? inner : actual;
}

/* A result T going into U? can bind T to U when U? does not meet its bounds.
 * Leave the conversion to the original destination to the usual cost check. */
static void seed_optional_result(TcContext *ctx, const TcSpecCand *cand, const TcSubst *sub,
                                 const TcRequirement *reqs, uint32_t nreq, TcType *result, TcType *expected) {
    if (!ctx->opts.image || !cand->gen_param_count) return;
    TcType *want = tc_underlying_type(ctx, expected);
    if (want->kind != TC_TY_OPTIONAL || tc_type_has_variable(ctx, want, 0)) return;
    result = tc_underlying_type(ctx, result);
    while (result->kind == TC_TY_OPTIONAL && want->kind == TC_TY_OPTIONAL) {
        result = tc_unwrap_alias(ctx, tc_resolve(ctx, result->as.inner));
        want = tc_unwrap_alias(ctx, tc_resolve(ctx, want->as.inner));
    }
    if (result->kind != TC_TY_VAR || ctx->tvars[result->as.var.id].lit_kind != TC_LIT_NONE) return;
    for (TcType *inner = want; inner->kind == TC_TY_OPTIONAL;) {
        inner = tc_unwrap_alias(ctx, tc_resolve(ctx, inner->as.inner));
        if (inner->kind == TC_TY_ERROR) return;
        if (needs_optional_payload(ctx, cand, sub, reqs, nreq, result->as.var.id, want, inner)) {
            (void)tc_unify(ctx, result, inner, NULL);
            return;
        }
    }
}

static bool type_wraps_gen_in_nominal(const TcType *t, uint32_t gen_id, bool in_nominal) {
    if (!t) return false;
    switch (t->kind) {
        case TC_TY_GEN_PARAM: return in_nominal && t->as.gen_param.id == gen_id;
        case TC_TY_OPTIONAL: return type_wraps_gen_in_nominal(t->as.inner, gen_id, in_nominal);
        case TC_TY_FUNC:
            /* Even a contravariant parameter can contain an invariant Box<T>. */
            for (uint32_t i = 0; i < t->as.func.param_count; ++i)
                if (type_wraps_gen_in_nominal(t->as.func.params[i].type, gen_id, in_nominal)) return true;
            return type_wraps_gen_in_nominal(t->as.func.ret, gen_id, in_nominal);
        case TC_TY_NOMINAL:
            if (sv_eq_cstr(t->as.nominal.name, "Array") || sv_eq_cstr(t->as.nominal.name, "Dictionary") ||
                sv_eq_cstr(t->as.nominal.name, "Set")) return false;
            if (sv_eq_cstr(t->as.nominal.name, "Optional"))
                return t->as.nominal.type_arg_count == 1 && type_wraps_gen_in_nominal(t->as.nominal.type_args[0], gen_id, in_nominal);
            for (uint32_t i = 0; i < t->as.nominal.type_arg_count; ++i)
                if (type_wraps_gen_in_nominal(t->as.nominal.type_args[i], gen_id, true)) return true;
            return false;
        default: return false;
    }
}

static bool bare_param_wrapped_in_sibling(TcContext *ctx, const TcSpecCand *cand, const uint32_t *map,
                                          const AstCallArg *args, uint32_t n, uint32_t total, uint32_t skip,
                                          uint32_t gen_id) {
    for (uint32_t j = 0; j < total; ++j) {
        if (j == skip || j >= n) continue;
        const AstExpr *a = tc_unwrap_parens(args[j].value);
        if (!a || !type_wraps_gen_in_nominal(cand->params[map[j]].type, gen_id, false)) continue;
        if (a->kind == EXPR_IDENT || a->kind == EXPR_SELF || a->kind == EXPR_SUBSCRIPT ||
            (a->kind == EXPR_MEMBER && a->as.member.base)) return true;
        /* A call producing Box<T?> fixes T? before a bare T can be promoted.
         * A call that itself needs context must still wait for its sibling. */
        if (a->kind == EXPR_CALL) {
            TcType *made = tc_try_context(ctx, a, NULL);
            if (made && !tc_type_has_variable(ctx, made, 0) && !tc_type_has_unknown(ctx, made, 0)) return true;
        }
    }
    return false;
}

/* Once arguments and context have had their say, a concrete superclass can
 * fix an otherwise unconstrained parameter of either a member or its owner. */
static bool infer_superclass(TcContext *ctx, TcSpecCand *cand, TcType *t, const TcRequirement *reqs, uint32_t nreq) {
    TcType *sup = NULL;
    for (uint32_t r = 0; r < nreq && !sup; ++r) {
        if (tc_resolve(ctx, reqs[r].lhs) != t) continue;
        TcType *candidate = reqs[r].super;
        if (!candidate && reqs[r].bound) {
            uint32_t saved_file = ctx->cur_file;
            if (cand->ext_file) ctx->cur_file = cand->ext_file - 1u;
            candidate = tc_resolve_ast_type(ctx, reqs[r].bound);
            ctx->cur_file = saved_file;
        }
        if (!candidate) continue;
        TcType *w = tc_unwrap_alias(ctx, tc_resolve(ctx, candidate));
        if (w->kind == TC_TY_NOMINAL && w->as.nominal.type_def_idx < ctx->typedef_count &&
            ctx->typedefs[w->as.nominal.type_def_idx].kind == TC_NOM_CLASS &&
            !tc_type_has_variable(ctx, w, 0) && !tc_type_has_unknown(ctx, w, 0))
            sup = tc_resolve(ctx, candidate);
    }
    return sup && tc_unify(ctx, t, sup, NULL);
}

enum { TC_CLOS_SLOTS = 16384 };

struct TcClosureMemo {
    const AstExpr *expr;
    uint64_t want_shape, builder_shape, env_hash;
    uint32_t flags;
    TcType *type;
    int32_t cost;
    uint32_t omitted, overloads, dots, missing_sendable;
    bool vague, chose_float, failed;
};

static uint64_t cmix(uint64_t a, uint64_t b) {
    a ^= b + 0x9e3779b97f4a7c15ULL + (a << 6) + (a >> 2);
    return a;
}

static bool is_free_tvar_ret(const TcContext *ctx, const TcType *ty, const AstType **con_out, bool *open_out) {
    if (!ty || ty->kind != TC_TY_VAR || ty->as.var.id >= ctx->tvar_count) return false;
    const TcTypeVar *tv = &ctx->tvars[ty->as.var.id];
    if (tv->bound || tv->lit_kind != TC_LIT_NONE || tv->awaited || tv->tuple_arity) return false;
    if (con_out) *con_out = tv->constraint;
    if (open_out) *open_out = tv->open;
    return true;
}

static uint64_t closure_builder_shape(const TcContext *ctx, TcType *ty, bool *has_var_out) {
    *has_var_out = false;
    if (!ty) return 1u;
    uint64_t s = tc_type_shape(ctx, ty, false, 0);
    if (s) return s;
    if (ty->kind != TC_TY_NOMINAL || !ty->as.nominal.type_arg_count || ty->as.nominal.type_arg_count > 4u) return 0;
    uint64_t h = cmix(0xB1D00001ULL, (uint64_t)ty->as.nominal.type_def_idx);
    h = cmix(h, (uint64_t)ty->as.nominal.type_arg_count);
    for (uint32_t i = 0; i < ty->as.nominal.type_arg_count; ++i) {
        TcType *ta = tc_resolve(ctx, ty->as.nominal.type_args[i]);
        while (ta && ta->kind == TC_TY_OPTIONAL) {
            h = cmix(h, 0x09710001ULL);
            ta = tc_resolve(ctx, ta->as.inner);
        }
        const AstType *con = NULL;
        bool is_open = false;
        if (!is_free_tvar_ret(ctx, ta, &con, &is_open)) return 0;
        h = cmix(h, cmix((uint64_t)(uintptr_t)con, (uint64_t)is_open + 1u));
    }
    *has_var_out = true;
    return h ? h : 1u;
}

static uint64_t closure_sig_shape(const TcContext *ctx, TcType *ty, bool top_ret_var,
                                  TcType **ret_tvar_out, uint32_t depth, bool trial_ok) {
    if (!ty || depth > 16u) return 0;
    ty = tc_resolve(ctx, ty);
    if (ty->kind != TC_TY_FUNC) return tc_type_shape(ctx, ty, trial_ok, 0);
    uint64_t h = (uint64_t)ty->as.func.param_count * 1315423911u +
                 (ty->as.func.is_throws ? 17u : 0u) + (ty->as.func.is_async ? 31u : 0u) + 1u;
    for (uint32_t i = 0; i < ty->as.func.param_count; ++i) {
        const TcFuncParam *p = &ty->as.func.params[i];
        uint64_t ps = closure_sig_shape(ctx, p->type, false, NULL, depth + 1u, trial_ok);
        if (!ps) return 0;
        h = cmix(h, ps);
        h = cmix(h, (uint64_t)(p->is_variadic * 4u + p->is_inout * 2u + p->facts.autoclosure));
    }
    TcType *ret = tc_resolve(ctx, ty->as.func.ret);
    uint64_t rs = 0;
    const AstType *ret_con = NULL;
    bool ret_open = false;
    if (top_ret_var && is_free_tvar_ret(ctx, ret, &ret_con, &ret_open)) {
        rs = cmix(0xCAFEBABE0001ULL + (uint64_t)ret_open, (uint64_t)(uintptr_t)ret_con);
        if (ret_tvar_out) *ret_tvar_out = ret;
    } else {
        rs = closure_sig_shape(ctx, ret, false, NULL, depth + 1u, trial_ok);
    }
    if (!rs) return 0;
    h = cmix(h, rs);
    return h ? h : 1u;
}

static uint64_t closure_env_hash(const TcContext *ctx, const AstExpr *arg) {
    bool opt = false;
    if (!ctx->cur_scope || ctx->in_implicit_chain_base ||
        ctx->applied_path || ctx->receiver_given || ctx->optional_twice ||
        ctx->lift || ctx->body_eq_count || ctx->assumed_count) return 0;
    if (ctx->receiver == arg) return 0;
    if (ctx->member_of && tc_used_base(ctx->member_of, &opt) == arg) return 0;
    uint64_t h = cmix((uint64_t)ctx->cur_file, (uint64_t)ctx->cur_owner_idx);
    h = cmix(h, (uint64_t)(uintptr_t)ctx->member_of);
    h = cmix(h, (uint64_t)(uintptr_t)ctx->receiver);
    h = cmix(h, (uint64_t)ctx->known_property_types);
    h = cmix(h, (uint64_t)(uintptr_t)ctx->global_scope.syms);
    uint64_t sh = ctx->cur_self_type ? tc_type_shape(ctx, ctx->cur_self_type, false, 0) : 1u;
    if (!sh) return 0;
    h = cmix(h, sh);
    for (uint32_t g = 0; g < ctx->active_gen_count; ++g) {
        h = cmix(h, (uint64_t)ctx->active_gens[g].id);
        h = cmix(h, sv_hash(ctx->active_gens[g].name));
    }
    uint32_t scopes = 0, syms = 0;
    for (const TcScope *s = ctx->cur_scope; s && s != &ctx->global_scope; s = s->parent) {
        if (++scopes > 16u) return 0;
        h = cmix(h, (uint64_t)s->is_later + 1u);
        for (const TcSymbol *sym = s->syms; sym; sym = sym->next) {
            if (++syms > 64u) return 0;
            h = cmix(h, (uint64_t)sym->kind);
            h = cmix(h, sv_hash(sym->name));
            if (sym->kind == TC_SYM_VAR) {
                uint64_t ts = sym->type ? closure_sig_shape(ctx, sym->type, false, NULL, 0, true) : 0;
                if (!ts) return 0;
                h = cmix(h, ts);
                h = cmix(h, (uint64_t)(sym->is_mutable | (sym->is_wrapped << 1) | ((uint32_t)sym->init_state << 2)));
            } else if (sym->kind == TC_SYM_FUNC) {
                h = cmix(h, (uint64_t)(uintptr_t)sym->ast_decl);
            } else {
                uint64_t ts = sym->type ? closure_sig_shape(ctx, sym->type, false, NULL, 0, true) : 1u;
                if (!ts) return 0;
                h = cmix(h, ts);
            }
        }
        h = cmix(h, 0xA5A5A5A5ULL);
    }
    return h ? h : 1u;
}

static bool try_candidate(TcContext *ctx, TcSpecCand *cand,
                            const AstCallArg *args, uint32_t n,
                            const AstTrailingClosure *trailing, uint32_t nt, TcType *expected,
                            TcIndexSelection *index) {
    if (n > UINT32_MAX - nt || cand->owner_gen_param_count > 64 ||
        cand->gen_param_count > 64 - cand->owner_gen_param_count)
        return fail_candidate(cand, "arity", "generic signature is too large");
    uint32_t total = n + nt;
    uint32_t *map = total ? TC_SCRATCH_N(ctx, uint32_t, total) : NULL;
    cand->cost = cand->is_disfavored ? 5 : 0;
    cand->accepted = cand->omitted = cand->inner_omitted = cand->lost_sendable = 0;
    cand->mapping = map;
    cand->failed_at = (SrcLoc){0};
    cand->saw_unknown = cand->guessed = cand->beyond_table = cand->needs_default = false;
    if (cand->packs) tc_close_packs(cand);
    choose_scan(ctx, cand, args, n, trailing, nt, expected, false);
    if (!map_arguments(ctx, cand, map, args, n, trailing, nt, false)) return false;
    if (ctx->lift && !ctx->lift->gen_id) {
        prepare_lift(ctx, cand, args, n, trailing, nt, map, ctx->lift);
        if (!ctx->lift->gen_id) return false;
    }
    if (!tc_open_packs(ctx, cand, map, args, n, trailing, total, expected))
        return fail_candidate(cand, "arity", "the parameter packs of the call do not fit");
    /* In Empty().erased() the call that ends the chain says what the parameters of Empty are, or finds that nothing does. */
    const bool continued = is_continued(ctx);
    bool left = false;
    const bool joined = tc_joins_branches(ctx) || (ctx->branch_call && ctx->current_expr == ctx->branch_call);
    cand->keep_open |= joined || continued;

    /* In an extension where Data == Range<Int> a call of another member is one of Box<Range<Int>>. */
    const bool inside = ctx->opts.image && (ctx->body_eq_count || ctx->fixed_self);
    /* tc_subst_add initializes pairs as they enter the substitution. */
    TcSubst sub;
    sub.count = 0;
    sub.requested = NULL;
    sub.opened = sub.equated = 0;
    sub.keeps_members = false;
    sub.self_type = inside && cand->self_type ? tc_body_type(ctx, cand->self_type) : cand->self_type;
    /* In draw(Counter()) the rest of the outer call can still choose T. */
    bool chosen_outside = expected && expected->kind == TC_TY_VAR && tc_resolve(ctx, expected)->kind == TC_TY_VAR;
    /* In take([.a(1), .b(err)]) an outer call owns the variable inside Box<Int, ?T>. */
    const bool outer_open = ctx->outer_call && expected && tc_type_is_open(ctx, expected);
    /* In pair(1)("a") the second call chooses what the result of the first still leaves open. */
    bool called = chosen_outside && expected == ctx->applied;
    for (uint32_t i = 0; i < cand->owner_gen_param_count && i < cand->owner_type_arg_count; ++i) {
        TcType *arg = tc_resolve(ctx, cand->owner_type_args[i]);
        if (cand->is_init && cand->is_from_sdk && arg->kind == TC_TY_VAR && !ctx->tvars[arg->as.var.id].open) {
            tc_trail_push(ctx, arg->as.var.id);
            ctx->tvars[arg->as.var.id].open = true;
        }
        tc_subst_add(&sub, cand->owner_gen_params[i].id,
                     inside ? tc_body_type(ctx, cand->owner_type_args[i]) : cand->owner_type_args[i]);
    }
    for (uint32_t i = 0; i < cand->gen_param_count; ++i) {
        TcType *fresh = cand->joined && cand->joined[i] ? cand->joined[i] : tc_mk_tvar(ctx, TC_LIT_NONE, false);
        if (fresh->kind == TC_TY_VAR) ctx->tvars[fresh->as.var.id].open = cand->is_from_sdk;
        if (cand->lifted && cand->lifted_id == cand->gen_params[i].id) (void)tc_unify(ctx, fresh, cand->lifted, NULL);
        tc_subst_add(&sub, cand->gen_params[i].id, fresh);
    }
    if (cand->packs && !tc_bind_packs(ctx, cand, &sub))
        return fail_candidate(cand, "arity", "the parameter packs of the call do not fit");

    settle_receiver(ctx, cand, &sub);

    TcRequirement *reqs;
    uint32_t nreq, raw_eq_n = 0;
    RawEq *raw_eqs = NULL;
    if (!constrain_signature(ctx, cand, &sub, &reqs, &nreq, &raw_eqs, &raw_eq_n)) return false;
    /* A closure that cannot have the parameter's shape rules the overload out
     * before any argument is accepted, so another one explains the failure. */
    for (uint32_t i = 0; i < total; ++i) {
        const AstExpr *arg = i < n ? args[i].value : trailing[i-n].closure;
        if (!arg || arg->kind != EXPR_CLOSURE || cand->params[map[i]].facts.autoclosure) continue;
        const char *why = tc_closure_misfit(ctx, arg, tc_subst(ctx, cand->params[map[i]].type, &sub, 0));
        if (why) return fail_candidate(cand, "type_mismatch", why);
    }
    tc_seed_thrown(ctx, cand, &sub, args, n, trailing, map, total);
    cand->rules_open = false;
    if (cand->rules && tc_image_requirements(ctx, cand->rules, &sub, false) == TC_IMAGE_NO)
        return fail_candidate(cand, "type_mismatch", tc_image_failed_rule(ctx));
    /* The constructor receiver already has its use-site arguments. A
     * second substitution would invert a permutation such as Pair<B,A>. */
    TcType *ret = cand->is_init && cand->self_type
        ? tc_init_result(ctx, cand->self_type, cand->is_failable_init, cand->is_forced_init)
        : returns_by_handler(ctx, cand, map, total) ? tc_mk_unknown(ctx)
        : tc_subst(ctx, cand->ret_type ? cand->ret_type : tc_mk_void(ctx), &sub, 0);
    /* Seed the result before checking arguments such as identity(.case).
     * All four forms need an inference variable in the result. A fixed shape
     * can go straight to the usual conversion check. */
    const bool seed = expected && !cand->early_result && !ret->shape;
    bool existential = seed && boxes_result(ctx, ret, expected);
    bool boxed = existential || (expected && !cand->early_result && cand->late_result);
    if (seed && !boxed) {
        boxed = seed_boxed_result(ctx, ret, expected) || lifts_result(ctx, cand, ret, expected, args, map, n);
        if (!boxed && converts_result(ctx, cand, ret, expected, args, map, n, trailing, nt))
            boxed = cand->result_waits = true;
    }
    TcType *exp_res = expected && expected->kind == TC_TY_VAR ? tc_resolve(ctx, expected) : expected;
    const AstType *exp_bound = exp_res && exp_res->kind == TC_TY_VAR
                             ? ctx->tvars[exp_res->as.var.id].constraint : NULL;
    TcType *view = expected ? result_as_superclass(ctx, cand, &sub, tc_resolve(ctx, ret), expected) : ret;
    if (exp_bound && !boxed) {
        TcType *vr = tc_resolve(ctx, view);
        if (vr->kind != TC_TY_VAR && vr->kind != TC_TY_ERROR &&
            !tc_type_has_unknown(ctx, vr, 0) && !tc_type_has_variable(ctx, vr, 0)) {
            const TcOuterCall *outer = ctx->outer_call;
            uint32_t opened_id = 0;
            bool opened = ctx->opts.image && outer && outer->cand && outer->arg &&
                          tc_unwrap_parens(outer->arg) == ctx->current_expr &&
                          tc_opens_box(ctx, outer->cand, outer->param_idx, outer->arg, vr, &opened_id) &&
                          tc_resolve(ctx, tc_subst_lookup(outer->sub, opened_id)) == exp_res;
            if (!satisfies_bound(ctx, cand, vr, exp_bound, opened)) return false;
        }
    }
    if (expected && !boxed) seed_optional_result(ctx, cand, &sub, reqs, nreq, view, expected);
    if (expected && !boxed && !tc_assignable(ctx, view, expected, &cand->cost))
        return FAIL_CANDIDATE(cand, "ret_mismatch",
            "cannot convert value of type '%s' to expected type '%s'",
            tc_ty_str(ctx, ret), tc_ty_str(ctx, expected));

    if (chosen_outside) (void)tc_ask_outer_call(ctx, expected, ret);
    if (!fits_outer_call(ctx, cand, &sub)) return false;

    if (sub.count) tc_seed_sequence_literals(ctx, cand, &sub, args, map, n);
    TcOuterCall here = {.sub = &sub, .rules = cand->rules, .requirements = reqs, .requirement_count = nreq, .next = ctx->outer_call};
    TcType *small_actuals[4];
    TcType **actuals = total <= 4u ? small_actuals : TC_SCRATCH_N(ctx, TcType *, total);
    uint64_t fixed = 0;             /* the generic parameters that are CGFloat or Double by a type around them */
    bool chose_float = false;
    uint32_t sub_arg_idx = UINT32_MAX, sub_want_vid = UINT32_MAX, iuo_arg_idx = UINT32_MAX;

    /* A later value may fix the type of an earlier shorthand member or
     * closure. The original parameter mapping remains in source order. In sleep(for: .seconds(1))
     * only the default of another parameter does: such arguments have a round of their own. Those that a closure
     * decides come last. */
    enum { AFTER_VALUES = 4, AFTER_CLOSURES = 7 };
    uint8_t small_waiting[4] = {0};
    uint8_t *waiting = !total || !ctx->opts.image ? NULL : total <= 4u ? small_waiting :
                       ARENA_ALLOC_N(&ctx->scratch, uint8_t, total);
    const TcTriedArgs *tried = ctx->tried;
    uint8_t *passes = tried && tried->args == args && tried->arg_count == n ? tried->passes : NULL;
    for (unsigned round = 0; round <= AFTER_CLOSURES; ++round) {
        const unsigned pass = round < AFTER_VALUES ? round : round == AFTER_CLOSURES ? 3u : round - 1u;
        const bool late = round == AFTER_VALUES || round == AFTER_CLOSURES;
        if (late && !waiting) continue;
        bool asked = false;
        for (uint32_t i = 0; i < total; ++i) {
            if (late && waiting[i] != round) continue;
            const AstExpr *arg = i < n ? args[i].value : trailing[i-n].closure;
            TcFuncParamInfo *p = &cand->params[map[i]];
            bool after_values = false, after_closures = false;
            if (!late) {
                unsigned order = passes && i < n ? passes[i] : 0;
                if (!order) {
                    bool fixed_base = false;
                    order = names_its_root(ctx, arg, p->type, &sub) ? 0
                          : literal_waits(ctx, cand, args, map, n, trailing, nt, i, &after_values, &after_closures) ? 3u
                          : argument_priority(ctx, arg, &fixed_base) + 1u;
                    if (fixed_base && passes && i < n) passes[i] = (uint8_t)order;
                }
                if (order != pass) continue;
            }
            if (waiting && after_closures && round < AFTER_CLOSURES) {
                waiting[i] = AFTER_CLOSURES;
                continue;
            }
            if (waiting && after_values && round < AFTER_VALUES) {
                waiting[i] = AFTER_VALUES;
                continue;
            }
            const AstExpr *raw_arg = tc_unwrap_parens(arg);
            if (waiting && round < AFTER_VALUES && total > 1u && waits_for_tuple(ctx, raw_arg, p->type, &sub)) {
                waiting[i] = AFTER_VALUES;
                continue;
            }
            /* When an argument is itself a generic parameter, a sibling
             * closure can determine its function signature by passing it on. */
            if (waiting && round < AFTER_CLOSURES && total > 1u && raw_arg && raw_arg->kind == EXPR_CLOSURE &&
                closure_decides(ctx, cand, args, n, trailing, nt, map, i) && tc_closure_lacks_types(raw_arg)) {
                TcType *open = tc_resolve(ctx, tc_subst(ctx, p->type, &sub, 0));
                if (open->kind == TC_TY_VAR && !ctx->tvars[open->as.var.id].awaited) {
                    tc_trail_push(ctx, open->as.var.id);
                    ctx->tvars[open->as.var.id].awaited = raw_arg;
                    waiting[i] = AFTER_CLOSURES;
                    continue;
                }
            }
            /* An overloaded method reference (e.g. Type.show) has lower pass priority than
             * a sibling closure that can bind a shared generic parameter; defer it until
             * closures have run so the overload is chosen with the bound type. */
            if (waiting && !late && total > 1u && raw_arg && round < AFTER_CLOSURES &&
                (raw_arg->kind == EXPR_MEMBER || raw_arg->kind == EXPR_IDENT) &&
                p->type && p->type->kind == TC_TY_FUNC &&
                tc_type_has_variable(ctx, tc_subst(ctx, p->type, &sub, 0), 0) &&
                is_overloaded_method_ref(ctx, raw_arg, NULL)) {
                bool sib_closure = false;
                for (uint32_t j = 0; j < total && !sib_closure; ++j) {
                    if (j == i) continue;
                    const AstExpr *other = tc_unwrap_parens(j < n ? args[j].value : trailing[j - n].closure);
                    TcType *op = cand->params[map[j]].type;
                    if (!other || other->kind != EXPR_CLOSURE || !op || cand->params[map[j]].facts.autoclosure ||
                        tc_closure_lacks_types(other) || !tc_type_has_variable(ctx, tc_subst(ctx, op, &sub, 0), 0)) continue;
                    for (uint32_t gi = 0; gi < sub.count && !sib_closure; ++gi) {
                        uint32_t id = sub.pairs[gi].gen_id;
                        if (tc_resolve(ctx, sub.pairs[gi].replacement)->kind == TC_TY_VAR &&
                            tc_names_param(ctx, p->type, id, 0) && tc_names_param(ctx, op, id, 0))
                            sib_closure = true;
                    }
                }
                if (sib_closure) {
                    waiting[i] = AFTER_CLOSURES;
                    continue;
                }
            }
            if (waiting && raw_arg && raw_arg->kind == EXPR_BOOL && round < AFTER_CLOSURES &&
                closure_decides(ctx, cand, args, n, trailing, nt, map, i)) {
                waiting[i] = AFTER_CLOSURES;
                continue;
            }
            if (waiting && !late && p->type && !p->is_inout && p->type->kind == TC_TY_GEN_PARAM &&
                round < AFTER_VALUES && arg && arg->kind != EXPR_CLOSURE &&
                bare_param_wrapped_in_sibling(ctx, cand, map, args, n, total, i, p->type->as.gen_param.id)) {
                waiting[i] = AFTER_VALUES;
                continue;
            }
            const bool member_place = is_member_of_place(arg);
            const bool open_op = !member_place && (is_open_op_of_place(arg, 0) || projected_operator(ctx, arg, p->type));
            if (waiting && pass == 3u && (member_place || open_op)) {
                const TcType *open = tc_resolve(ctx, argument_context(ctx, cand, map[i], tc_subst(ctx, p->type, &sub, 0)));
                /* An argument of type T.Item? can use a shorthand member of T.Item.
                 * Inspect the payload for scheduling and keep the optional for conversion. */
                if (open->kind == TC_TY_OPTIONAL && projected_input(ctx, p->type)) {
                    while (open->kind == TC_TY_OPTIONAL) open = tc_resolve(ctx, open->as.inner);
                }
                const AstType *bound = open->kind == TC_TY_VAR ? ctx->tvars[open->as.var.id].constraint : NULL;
                const bool defer_bound = bound && member_place && closure_decides(ctx, cand, args, n, trailing, nt, map, i) &&
                    !constraint_has_implicit_member(ctx, bound, arg);
                const bool is_open = open->kind == TC_TY_VAR && (open_op || !bound || defer_bound);
                const bool sibling_value = !is_open && member_place && open->kind == TC_TY_VAR &&
                    has_pass3_value(ctx, cand, args, n, trailing, map, total, i);
                if ((is_open || sibling_value) && round < AFTER_VALUES) {
                    waiting[i] = is_open && member_place && closure_decides(ctx, cand, args, n, trailing, nt, map, i)
                        ? AFTER_CLOSURES : AFTER_VALUES;
                    if (waiting[i] == AFTER_CLOSURES) {
                        tc_trail_push(ctx, open->as.var.id);
                        ctx->tvars[open->as.var.id].awaited = arg;
                    }
                    continue;
                }
                if (late && !asked) {
                    infer_from_defaults(ctx, cand, &sub, map, total, &here);
                    if (!tc_bind_projections(ctx, &sub, false)) return fail_candidate(cand, "type_mismatch", "incompatible associated type");
                    asked = true;
                }
            }
            TcType *want = argument_context(ctx, cand, map[i], tc_subst(ctx, p->type, &sub, 0));
            TcType *want_raw = want;
            if (ctx->opts.image && arg && arg->kind == EXPR_CALL && tc_type_has_variable(ctx, want, 0)) {
                uint32_t lmark = tc_trail_mark(ctx);
                tc_image_settle_literals(ctx, want);
                bool settled_lit = tc_trail_mark(ctx) != lmark;
                tc_trail_rollback(ctx, lmark);
                if (settled_lit && !tc_try_context(ctx, arg, want)) {
                    lmark = tc_trail_mark(ctx);
                    tc_image_settle_literals(ctx, want);
                    if (!tc_try_context(ctx, arg, want)) tc_trail_rollback(ctx, lmark);
                }
            }
            if (i < n && args[i].label.len && args[i].label.ptr[0] == '$' && !sv_eq(args[i].label, p->label)) {
                TcWrapping *w = tc_param_wrapping(ctx, cand->declaration, map[i], want);
                want = w && w->projected ? w->projected : tc_mk_unknown(ctx);
            }
            if (arg && arg->kind == EXPR_CLOSURE)
                ctx->closure_use = (TcClosureUse){param_builder(ctx, cand, p, &sub),
                                                  !cand->declaration && cand->is_from_sdk, true};
            int32_t previous = ctx->spec_cost;
            uint32_t prev_omitted = ctx->spec_omitted;
            bool vague = ctx->spec_vague;
            ctx->spec_cost = 0;
            ctx->spec_omitted = 0;
            ctx->spec_vague = false;
            want = settle_owner(ctx, cand, &sub, map, total, arg, want, &here);
            here.param = open_member_parameter(ctx, cand, arg, want);
            here.member_of = NULL;
            here.path = arg && arg->kind == EXPR_KEYPATH;
            here.cand = cand;
            here.arg = arg;
            here.param_idx = map[i];
            ctx->outer_call = &here;
            TcType *actual = open_with_rules(ctx, cand, &sub, arg, want) ? NULL : settled_type(ctx, arg);
            bool pointer = !p->is_inout && tc_is_pointer_parameter(ctx, want);
            bool widen_alone = false;
            TcType *sub_override = NULL;
            const AstExpr *arg_call = tc_unwrap_parens(arg);
            while (arg_call && (arg_call->kind == EXPR_TRY || arg_call->kind == EXPR_AWAIT))
                arg_call = tc_unwrap_parens(arg_call->kind == EXPR_TRY ? arg_call->as.try_expr.expr : arg_call->as.unary.inner);
            if (!actual && !pointer && !p->is_inout && ctx->opts.image &&
                arg_call && arg_call->kind == EXPR_CALL && want_raw && want_raw->kind == TC_TY_VAR) {
                TcType *wnow = tc_underlying_type(ctx, want);
                if (wnow->kind != TC_TY_VAR && wnow->kind != TC_TY_ERROR && wnow->kind != TC_TY_OPTIONAL &&
                    !tc_try_context(ctx, arg, want)) {
                    TcType *opt_w = tc_mk_opt(ctx, wnow);
                    TcType *solo = tc_try_context(ctx, arg, opt_w);
                    if (solo && can_widen_optional_param(ctx, cand, &sub, want_raw, wnow, solo, NULL, NULL)) {
                        sub_override = opt_w;
                    } else {
                        solo = tc_try_context(ctx, arg, NULL);
                        if (solo && can_widen_optional_param(ctx, cand, &sub, want_raw, wnow, solo, NULL, NULL))
                            widen_alone = true;
                    }
                }
            }
            /* A message about a call that is right by itself would name the wrong place. */
            bool alone = !sub_override && (widen_alone || (!actual && !pointer && !ctx->silent && cand->keep_going && arg && arg->kind == EXPR_CALL &&
                         !tc_try_context(ctx, arg, want) && tc_try_context(ctx, arg, NULL)));
            TcType *bound = ctx->opts.image ? path_bound(ctx, cand, &sub, reqs, nreq, arg, want) : NULL;
            const AstExpr *applied = ctx->applied_path;
            const bool rooted = bound && arg->as.keypath.root_type;
            if (rooted) ctx->applied_path = arg;
            uint32_t missing = ctx->missing_sendable;   /* that of the argument itself is the same for every overload */
            ctx->chose_float = false;
            TcType *want_before = tc_resolve(ctx, want);
            if (!actual && !pointer && !p->is_inout && cand->subscript_retry_arg == i + 1u && cand->subscript_hint) {
                sub_override = cand->subscript_hint;
                if (!tc_try_context(ctx, arg, sub_override)) {
                    TcType *opt = tc_mk_opt(ctx, sub_override);
                    if (tc_try_context(ctx, arg, opt)) sub_override = opt;
                }
            }
            if (!actual && ctx->lift && ctx->lift->gen_id && arg && tc_unwrap_parens(arg)->kind == EXPR_DICT &&
                want_before->kind == TC_TY_VAR &&
                tc_resolve(ctx, tc_subst_lookup(&sub, ctx->lift->gen_id)) == want_before) {
                actual = tc_mk_tvar(ctx, TC_LIT_NONE, false);
                ctx->tvars[actual->as.var.id].open = true;
            }
            if (!actual) {
                TcType *eff_want = sub_override ? sub_override : alone ? NULL : bound ? bound : want;
                const bool try_clos_memo = ctx->silent && arg && arg->kind == EXPR_CLOSURE && !pointer && !p->is_inout;
                uint64_t cw_shape = 0, cb_shape = 0, cenv = 0;
                uint32_t cflags = 0;
                TcType *ret_tvar = NULL;
                struct TcClosureMemo *cslot = NULL;
                bool c_hit = false, cb_has_var = false;
                if (try_clos_memo) {
                    cw_shape = closure_sig_shape(ctx, eff_want, true, &ret_tvar, 0, true);
                    cb_shape = closure_builder_shape(ctx, ctx->closure_use.builder, &cb_has_var);
                    cenv = (cw_shape && cb_shape) ? closure_env_hash(ctx, arg) : 0;
                    if (cenv) {
                        cflags = (uint32_t)ctx->in_mutating | ((uint32_t)ctx->in_init << 1) |
                                 ((uint32_t)ctx->in_closure << 2) | ((uint32_t)ctx->in_await << 3) |
                                 ((uint32_t)ctx->in_void_single_expr << 4) | ((uint32_t)ctx->in_extension << 5) |
                                 ((uint32_t)ctx->subtype_only << 6) | ((uint32_t)ctx->closure_use.unlisted << 7) |
                                 ((uint32_t)ctx->cur_is_throws << 8) | ((uint32_t)ctx->in_made_for << 9) |
                                 ((uint32_t)ctx->member_of_needs_opt << 10) | ((uint32_t)cb_has_var << 11);
                        if (!ctx->closure_checks)
                            ctx->closure_checks = ARENA_ALLOC_N(&ctx->arena, struct TcClosureMemo, TC_CLOS_SLOTS);
                        uint64_t ch = cmix(cmix(cmix((uint64_t)(uintptr_t)arg, cw_shape), cb_shape), cenv);
                        cslot = &ctx->closure_checks[ch % TC_CLOS_SLOTS];
                        if (cslot->expr == arg && cslot->want_shape == cw_shape &&
                            cslot->builder_shape == cb_shape && cslot->env_hash == cenv &&
                            cslot->flags == cflags) {
                            actual = cslot->type;
                            if (ret_tvar && actual && actual->kind == TC_TY_FUNC && actual->as.func.ret)
                                (void)tc_unify(ctx, ret_tvar, actual->as.func.ret, NULL);
                            ctx->spec_cost += cslot->cost;
                            ctx->spec_omitted += cslot->omitted;
                            ctx->spec_vague |= cslot->vague;
                            ctx->chose_float |= cslot->chose_float;
                            ctx->dot_resolutions += cslot->dots;
                            ctx->overload_resolutions += cslot->overloads;
                            ctx->missing_sendable += cslot->missing_sendable;
                            ctx->spec_had_error |= cslot->failed;
                            c_hit = true;
                        }
                    }
                }
                if (!c_hit) {
                    uint32_t c_open = ctx->closure_open_reads, c_undec = ctx->undecided_reads, c_diags = ctx->diags.count;
                    uint32_t c_thrown = ctx->init_flow.thrown ? ctx->init_flow.thrown->count : 0;
                    uint32_t c_dots = ctx->dot_resolutions, c_ovs = ctx->overload_resolutions;
                    int32_t c_cost = ctx->spec_cost;
                    uint32_t c_omit = ctx->spec_omitted, c_msend = ctx->missing_sendable;
                    uint32_t c_saved_floor = ctx->memo_tvar_floor;
                    const TcScope *c_saved_scope = ctx->memo_scope;
                    bool c_prev_err = ctx->spec_had_error, c_prev_vague = ctx->spec_vague, c_prev_flt = ctx->chose_float;
                    if (cslot) {
                        ctx->spec_had_error = false;
                        ctx->spec_vague = false;
                        ctx->chose_float = false;
                        ctx->memo_tvar_floor = ctx->tvar_count + 1u;
                        ctx->memo_scope = ctx->cur_scope;
                    }
                    actual = pointer ? pointer_operand(ctx, arg, want) : tc_check_expr(ctx, arg, eff_want, p->is_inout);
                    if (cslot) {
                        ctx->memo_tvar_floor = c_saved_floor;
                        ctx->memo_scope = c_saved_scope;
                        bool c_failed = ctx->spec_had_error, c_vague = ctx->spec_vague, c_flt = ctx->chose_float;
                        ctx->spec_had_error |= c_prev_err;
                        ctx->spec_vague |= c_prev_vague;
                        ctx->chose_float |= c_prev_flt;
                        uint32_t c_thrown_after = ctx->init_flow.thrown ? ctx->init_flow.thrown->count : 0;
                        TcType *memo_ty = c_failed ? tc_mk_error(ctx) : actual;
                        if (!c_failed && memo_ty && !closure_sig_shape(ctx, memo_ty, false, NULL, 0, false)) {
                            TcSubst none = {.count = 1, .pairs = {{UINT32_MAX, NULL}}};
                            memo_ty = tc_subst(ctx, memo_ty, &none, 0);
                        }
                        if (ctx->closure_open_reads == c_open && ctx->undecided_reads == c_undec &&
                            ctx->diags.count == c_diags &&
                            c_thrown_after == c_thrown && (!cb_has_var || c_failed) &&
                            memo_ty && (c_failed || closure_sig_shape(ctx, memo_ty, false, NULL, 0, false) != 0)) {
                            *cslot = (struct TcClosureMemo){
                                .expr = arg, .want_shape = cw_shape, .builder_shape = cb_shape,
                                .env_hash = cenv, .flags = cflags, .type = memo_ty,
                                .cost = ctx->spec_cost - c_cost, .omitted = ctx->spec_omitted - c_omit,
                                .overloads = ctx->overload_resolutions - c_ovs,
                                .dots = ctx->dot_resolutions - c_dots,
                                .missing_sendable = ctx->missing_sendable - c_msend,
                                .vague = c_vague, .chose_float = c_flt,
                                .failed = c_failed,
                            };
                        }
                    }
                }
            }
            if (!sub_override && want_before->kind == TC_TY_VAR && arg && tc_unwrap_parens(arg)->kind == EXPR_SUBSCRIPT &&
                sub_arg_idx == UINT32_MAX && tc_resolve(ctx, actual)->kind != TC_TY_ERROR) {
                sub_arg_idx = i;
                sub_want_vid = want_before->as.var.id;
            }
            /* An unspecialized generic metatype argument such as `Box.self` leaves its
             * own generic arguments open so the call and enclosing context can infer them. */
            if (actual && arg && tc_unwrap_parens(arg)->kind == EXPR_MEMBER) {
                const AstExpr *mem = tc_unwrap_parens(arg);
                TcType *mty = tc_underlying_type(ctx, actual);
                if (sv_eq_cstr(mem->as.member.member.name, "self") && !mem->as.member.member.backticked &&
                    mty->kind == TC_TY_METATYPE) {
                    TcType *inner = tc_unwrap_alias(ctx, tc_resolve(ctx, mty->as.inner));
                    uint32_t tid = inner->kind == TC_TY_NOMINAL ? inner->as.nominal.type_def_idx : TC_NO_INDEX;
                    const AstExpr *base = tc_unwrap_parens(mem->as.member.base);
                    if (tid < ctx->typedef_count && inner->as.nominal.type_arg_count &&
                        base->kind != EXPR_SPECIALIZE && tc_names_type(ctx, base)) {
                        TcType *opened = tc_open_owner(ctx, inner, tid);
                        if (opened != inner) {
                            actual = tc_mk_meta_of(ctx, opened);
                            tc_set_expr_type(ctx, mem, actual);
                            tc_set_expr_type(ctx, base, actual);
                        }
                    }
                }
            }
            ctx->applied_path = applied;
            int32_t upcast = 0;
            if (bound && !rooted && tc_resolve(ctx, actual)->kind != TC_TY_ERROR && tc_assignable(ctx, actual, bound, &upcast))
                actual = bound;
            ctx->outer_call = here.next;
            ctx->missing_sendable = missing;
            cand->cost += ctx->spec_cost;
            cand->inner_omitted += ctx->spec_omitted;
            cand->saw_unknown |= ctx->spec_vague;
            ctx->spec_cost = previous;
            ctx->spec_omitted = prev_omitted;
            ctx->spec_vague = vague;
            actuals[i] = actual;
            const uint32_t mark = tc_trail_mark(ctx);
            if (ctx->opts.image && arg && arg->kind != EXPR_CLOSURE &&
                tc_settle_float(ctx, &sub, p->type, actual, tc_unwrap_parens(arg)->kind == EXPR_CALL && ctx->chose_float, &fixed) &&
                keeps_rules(ctx, cand, &sub, reqs, nreq, mark)) {
                chose_float = expected != NULL;
                want = tc_subst(ctx, p->type, &sub, 0);
            }
            if (tc_resolve(ctx, actual)->kind == TC_TY_ERROR ||
                tc_resolve(ctx, want)->kind == TC_TY_ERROR || names_open_value(ctx, arg, actual) ||
                (tc_is_c_typedef(ctx, tc_resolve(ctx, actual)) && !tc_is_c_typedef(ctx, tc_resolve(ctx, want))))
                cand->saw_unknown = true;
            if (lacks_inout_mark(ctx, cand, map[i], arg))
                FAIL_CANDIDATE(cand, "type_mismatch",
                    "passing value of type '%s' to an inout parameter requires explicit '&'", tc_ty_str(ctx, actual));
            /* The operand of an operator already has the type that the pointer has here. */
            bool operand = ctx->settled && (ctx->settled->expr[0] == arg || ctx->settled->expr[1] == arg);
            bool place = arg && arg->kind == EXPR_INOUT && !p->is_inout && !operand;
            if (place && !pointer && ctx->opts.image && tc_resolve(ctx, want)->kind != TC_TY_ERROR)
                FAIL_CANDIDATE(cand, "type_mismatch",
                    "'&' used with non-inout argument of type '%s'", tc_ty_str(ctx, actual));
            if (!p->is_inout && !pointer && !place && ctx->opts.image)
                actual = widen_array_for_element(ctx, cand, &sub, actual, want, want_before, &cand->cost);
            if (!p->is_inout && !pointer && !place &&
                !((ctx->silent && ctx->spec_had_error) || cand->fail_reason)) {
                TcType *a0 = tc_underlying_type(ctx, actual);
                if (want_raw && want_raw->kind == TC_TY_VAR && a0->kind == TC_TY_OPTIONAL && a0->implicit_unwrap) {
                    TcType *inner = tc_unwrap_alias(ctx, tc_resolve(ctx, a0->as.inner));
                    if (inner->kind != TC_TY_ERROR && inner->kind != TC_TY_VAR) {
                        if (cand->iuo_retry_arg == i + 1u) {
                            actual = inner;
                            cand->cost += tc_conversion_cost(ctx, TC_CONV_OPTIONAL, 0);
                        } else if (iuo_arg_idx == UINT32_MAX) {
                            iuo_arg_idx = i;
                        }
                    }
                }
                actual = unwrap_iuo_for_generic_bounds(ctx, cand, &sub, reqs, nreq, want_raw, actual);
                TcType *opt = tc_resolve(ctx, actual);
                if (ctx->opts.image && want_before->kind == TC_TY_VAR && opt->kind == TC_TY_OPTIONAL &&
                    opt->implicit_unwrap && closure_decides(ctx, cand, args, n, trailing, nt, map, i)) {
                    if (!cand->iuo_arg) cand->iuo_arg = i + 1u;
                    if (cand->use_iuo_payload && cand->iuo_arg == i + 1u) {
                        actual = opt->as.inner;
                        cand->cost += tc_conversion_cost(ctx, TC_CONV_FORCE, 1);
                    }
                }
            }
            if (!p->is_inout && !pointer && !place && ctx->opts.image &&
                !((ctx->silent && ctx->spec_had_error) || cand->fail_reason) &&
                tc_resolve(ctx, actual)->kind == TC_TY_OPTIONAL && tc_resolve(ctx, want)->kind != TC_TY_OPTIONAL)
                (void)widen_optional_param(ctx, cand, &sub, reqs, nreq, want_raw, actual, &want, &cand->cost);
            /* A non-generic `Self.Type` parameter on an existential receiver cannot match another type's metatype. */
            if (ctx->opts.image && cand->self_type && tc_is_existential(ctx, cand->self_type) && !p->is_inout && !pointer) {
                const TcType *pt = tc_resolve(ctx, p->type);
                const TcType *in = pt && pt->kind == TC_TY_METATYPE ? tc_resolve(ctx, pt->as.inner) : NULL;
                if (in && ((in->kind == TC_TY_NOMINAL && sv_eq_cstr(in->as.nominal.name, "Self") && !in->as.nominal.module.len) ||
                           (in->kind == TC_TY_GEN_PARAM && sv_eq_cstr(in->as.gen_param.name, "Self")))) {
                    return FAIL_CANDIDATE(cand, "type_mismatch",
                        "cannot convert value of type '%s' to expected argument type '%s'",
                        tc_ty_str(ctx, actual), tc_ty_str(ctx, want));
                }
            }
            if ((ctx->silent && ctx->spec_had_error) || cand->fail_reason ||
                !((!(place && pointer) && tc_assignable(ctx, actual, want, &cand->cost)) ||
                  (pointer && tc_pointer_argument(ctx, actual, want, place, p->facts.autoclosure, tc_is_of_header(ctx, cand), &cand->cost)) ||
                  (!ctx->opts.image && passes_pointer(ctx, actual, want, &cand->cost)))) {
                if (!cand->fail_reason) {
                    if (i < n) cand->failed_at = args[i].loc;
                    cand->beyond_table = cand->is_from_sdk && cand->is_member &&
                                         may_have_overload(ctx, cand, own_type(ctx, arg, actual));
                    FAIL_CANDIDATE(cand, "type_mismatch",
                        "cannot convert value of type '%s' to expected argument type '%s'",
                        tc_ty_str(ctx, actual), tc_ty_str(ctx, want));
                }
                if (!cand->subscript_retry_arg && !cand->keep_going && sub_arg_idx != UINT32_MAX &&
                    want_raw && want_raw->kind == TC_TY_VAR && want_raw->as.var.id == sub_want_vid && arg) {
                    TcType *sib = tc_resolve(ctx, actual);
                    if (sib->kind == TC_TY_ERROR || sib->kind == TC_TY_VAR) {
                        TcType *solo = tc_try_context(ctx, arg, NULL);
                        if (solo) sib = tc_resolve(ctx, solo);
                    }
                    sib = tc_literal_default(ctx, tc_unwrap_alias(ctx, sib));
                    if (sib && sib->kind != TC_TY_ERROR && sib->kind != TC_TY_VAR && !tc_type_has_unknown(ctx, sib, 0)) {
                        cand->subscript_retry_arg = sub_arg_idx + 1u;
                        cand->subscript_hint = sib;
                    }
                }
                if (!cand->iuo_retry_arg && !cand->keep_going && iuo_arg_idx != UINT32_MAX)
                    cand->iuo_retry_arg = iuo_arg_idx + 1u;
                if (!cand->keep_going) return false;
                /* The rest is checked for its types only. */
                ctx->muted = true;
                continue;
            }
            ++cand->accepted;
            cand->lost_sendable += ctx->opts.image && arg && tc_loses_sendable(ctx, arg, actual, want);
            /* Only the callee's own generic parameters can open an existential. */
            if (ctx->opts.image && cand->gen_param_count) {
                uint32_t opened;
                if (tc_opens_box(ctx, cand, map[i], arg, actual, &opened)) {
                    for (uint32_t k = 0; k < sub.count; ++k) if (sub.pairs[k].gen_id == opened) sub.opened |= UINT64_C(1) << k;
                } else if (tc_box_type_misfits(ctx, cand, map[i], arg, actual)) {
                    return FAIL_CANDIDATE(cand, "type_mismatch", "cannot convert value of type 'any %s' to expected argument type '%s'",
                                          tc_ty_str(ctx, actual), tc_ty_str(ctx, p->type));
                }
            }
            if (!tc_bind_projections(ctx, &sub, false)) {
                cand->result_clashes = expected && !boxed;
                cand->lists_clash = ctx->opts.image && list_literals(args, n) > 1u;
                return fail_candidate(cand, "type_mismatch", "incompatible associated type");
            }
        }
    }
    if (cand->fail_reason) return false;
    if (!fits_outer_call(ctx, cand, &sub) || (chosen_outside && !fits_path_around(ctx, cand, ret))) return false;
    /* Reject a more-specific overload whose concrete result violates the outer call's associated-type constraints. */
    if (ctx->opts.image && ctx->outer_call && ctx->outer_call->sub && ctx->outer_call->arg &&
        expected && !boxed && !tc_type_is_open(ctx, ret)) {
        const AstExpr *oa = tc_unwrap_parens(ctx->outer_call->arg);
        while (oa && (oa->kind == EXPR_TRY || oa->kind == EXPR_AWAIT))
            oa = tc_unwrap_parens(oa->kind == EXPR_TRY ? oa->as.try_expr.expr : oa->as.unary.inner);
        if (oa == ctx->current_expr) {
            TcSubst osub = *ctx->outer_call->sub;
            uint32_t omark = tc_trail_mark(ctx);
            bool holds = !tc_unify(ctx, expected, ret, NULL) || tc_bind_projections(ctx, &osub, false);
            tc_trail_rollback(ctx, omark);
            if (!holds) return fail_candidate(cand, "type_mismatch", "incompatible associated type");
        }
    }
    if (existential) settle_literal(ctx, ret);
    /* A T.Magnitude is known from T, not from the box that it goes into. */
    if (existential && ctx->opts.image && !tc_bind_projections(ctx, &sub, true))
        return fail_candidate(cand, "type_mismatch", "unsatisfied associated type requirement");
    const uint32_t mark = tc_trail_mark(ctx);
    if (boxed && ctx->opts.image && tc_settle_float_result(ctx, cand, &sub, expected, fixed)) (void)keeps_rules(ctx, cand, &sub, reqs, nreq, mark);
    if (boxed && !tc_assignable(ctx, ret, expected, &cand->cost))
        return FAIL_CANDIDATE(cand, "ret_mismatch",
            "cannot convert value of type '%s' to expected type '%s'",
            tc_ty_str(ctx, ret), tc_ty_str(ctx, expected));
    if (cand->is_from_sdk) tc_bind_failure(ctx, cand, &sub);
    if (cand->is_from_sdk && cand->is_init && total == 1 && !takes_elements(ctx, cand, actuals[0]))
        return fail_candidate(cand, "type_mismatch", "the sequence has elements of another type");
    /* An empty array can bind an otherwise unconstrained generic value
     * to [Any], or to [Element] when a required protocol constrains Array's Element. */
    for (uint32_t i = 0; i < sub.count; ++i) {
        TcType *t = tc_resolve(ctx, sub.pairs[i].replacement);
        if (t->kind == TC_TY_VAR && ctx->tvars[t->as.var.id].lit_kind == TC_LIT_EMPTY_ARRAY) {
            TcType *elem = empty_array_element(ctx, cand, &sub, sub.pairs[i].gen_id, t, reqs, nreq);
            if (!tc_unify(ctx, t, tc_mk_array(ctx, elem), NULL))
                return fail_candidate(cand, "type_mismatch", "cannot infer array element type");
        }
        if (t->kind == TC_TY_ARRAY || (t->kind == TC_TY_NOMINAL && t->as.nominal.type_arg_count == 1 &&
                                       sv_eq_cstr(t->as.nominal.name, "Array"))) {
            TcType *inner = tc_resolve(ctx, t->kind == TC_TY_ARRAY ? t->as.inner : t->as.nominal.type_args[0]);
            if (inner->kind == TC_TY_VAR) {
                TcType *elem = required_array_element(ctx, cand, sub.pairs[i].gen_id, t, reqs, nreq);
                if (elem) {
                    uint32_t elem_mark = tc_trail_mark(ctx);
                    if (!tc_unify(ctx, inner, elem, &cand->cost)) tc_trail_rollback(ctx, elem_mark);
                }
            }
        }
        if (t->kind == TC_TY_VAR && ctx->tvars[t->as.var.id].lit_kind == TC_LIT_EMPTY_DICT) {
            uint32_t ah = tc_sdk_find_and_register_type(ctx, sv_from_cstr("Swift"), sv_from_cstr("AnyHashable"));
            TcType *key = ah != TC_NO_INDEX ? tc_mk_nominal(ctx, sv_from_cstr("Swift"), sv_from_cstr("AnyHashable"), NULL, 0, ah)
                                            : tc_mk_any(ctx);
            if (!tc_unify(ctx, t, tc_mk_dict(ctx, key, tc_mk_any(ctx)), NULL))
                return fail_candidate(cand, "type_mismatch", "cannot infer dictionary type");
        }
    }
    if (sub.count) infer_from_defaults(ctx, cand, &sub, map, total, &here);
    if (total == 2 && tc_awaits_argument(cand->declaration)) take_opened(ctx, cand, &sub, actuals[0]);
    tc_settle_thrown(ctx, cand, &sub, actuals, map, total);
    if (!tc_bind_projections(ctx, &sub, true))
        return fail_candidate(cand, "type_mismatch", "unsatisfied associated type requirement");
    for (uint32_t i = 0; i < raw_eq_n; ++i) {
        bool from_array = false;
        TcType *lhs = project_raw(ctx, &sub, raw_eqs[i].lhs, &from_array, 0);
        TcType *rhs = project_raw(ctx, &sub, raw_eqs[i].rhs, &from_array, 0);
        if (lhs && rhs && !same_tuple_labels(ctx, lhs, rhs, 0)) {
            if (!from_array) return fail_candidate(cand, "type_mismatch", "unsatisfied same-type requirement");
            cand->cost += 1;
        }
    }
    if (cand->rules) {
        if (!cand->rules->unknown) {
            TcType *int_ty = tc_mk_int(ctx), *dbl_ty = tc_mk_double(ctx);
            for (uint32_t i = 0; i < cand->rules->count; ++i) {
                const TcImageRule *r = &cand->rules->items[i];
                if (r->kind != SDK_REQ_CONFORMS || r->def == TC_NO_INDEX) continue;
                TcType *subj = tc_resolve(ctx, tc_subst(ctx, r->subject, &sub, 0));
                if (subj->kind != TC_TY_VAR || ctx->tvars[subj->as.var.id].lit_kind != TC_LIT_INT) continue;
                if (!tc_image_conforms_to_def(ctx, int_ty, r->def) && tc_image_conforms_to_def(ctx, dbl_ty, r->def))
                    float_literal_for_bound(ctx, cand, subj->as.var.id);
            }
        }
        const char *misfit = tc_image_implicit_misfit(ctx, cand, &sub);
        if (misfit) return fail_candidate(cand, "type_mismatch", misfit);
        TcImageAnswer met = tc_image_requirements(ctx, cand->rules, &sub, true);
        if (met == TC_IMAGE_NO)
            return fail_candidate(cand, "type_mismatch", tc_image_failed_rule(ctx));
        if (met == TC_IMAGE_UNKNOWN && !cand->rules->unknown && ctx->opts.image && sub.self_type) {
            /* Unsettled literal type variables inside the receiver (e.g. a tuple
             * literal passed to Task) can leave requirements like Sendable unknown;
             * check whether the literal defaults already satisfy the rules without
             * locking those literals prematurely. */
            uint32_t rmark = tc_trail_mark(ctx);
            tc_image_settle_literals(ctx, sub.self_type);
            for (uint32_t i = 0; i < sub.count; ++i) tc_image_settle_literals(ctx, sub.pairs[i].replacement);
            if (tc_trail_mark(ctx) != rmark) {
                TcImageAnswer settled = tc_image_requirements(ctx, cand->rules, &sub, true);
                tc_trail_rollback(ctx, rmark);
                if (settled == TC_IMAGE_YES) met = TC_IMAGE_YES;
            }
        }
        cand->rules_open = met == TC_IMAGE_UNKNOWN;
        /* The end of the chain, the other branch, or an enclosing call says which types they are. */
        if (cand->rules_open && !cand->rules->unknown && (continued || joined)) {
            for (uint32_t i = 0; !left && i < sub.count; ++i)
                left = tc_type_is_open(ctx, sub.pairs[i].replacement);
        } else if (cand->rules_open && !cand->rules->unknown && outer_open) {
            bool any_open = false, all_in_outer = true;
            for (uint32_t i = 0; all_in_outer && i < sub.count; ++i) {
                TcType *rep = sub.pairs[i].replacement;
                if (!tc_type_is_open(ctx, rep)) continue;
                any_open = true;
                all_in_outer = open_vars_in(ctx, rep, expected, 0);
            }
            left = any_open && all_in_outer;
        }
        cand->rules_open &= !left;
    }
    for (uint32_t i = 0; i < nreq; ++i) {
        if (!reqs[i].super) continue;
        TcType *have = tc_resolve(ctx, reqs[i].lhs), *want = tc_resolve(ctx, reqs[i].super);
        if (have->kind == TC_TY_VAR || have->kind == TC_TY_ERROR || want->kind != TC_TY_NOMINAL) continue;
        have = tc_as_superclass(ctx, have, want->as.nominal.type_def_idx);
        if (!have || !tc_unify(ctx, have, want, NULL))
            return FAIL_CANDIDATE(cand, "type_mismatch",
                "type '%s' does not inherit from '%s'", tc_ty_str(ctx, reqs[i].lhs), tc_ty_str(ctx, want));
    }
    /* Whatever has an unknown part could have been what fixes a parameter. */
    bool unread = tc_type_has_unknown(ctx, ret, 0) || (expected && tc_type_has_unknown(ctx, expected, 0));
    for (uint32_t i = 0; i < total && !unread; ++i) unread = tc_type_has_unknown(ctx, actuals[i], 0);
    for (uint32_t i = 0; i < cand->param_count && !unread; ++i) unread = tc_type_has_unknown(ctx, cand->params[i].type, 0);
    for (uint32_t i = 0; i < cand->gen_param_count; ++i) {
        TcGenParamInfo gp = cand->gen_params[i];
        TcType *t = tc_resolve(ctx, tc_subst_lookup(&sub, gp.id));
        if (t->kind == TC_TY_VAR && ctx->tvars[t->as.var.id].pointer_to_raw &&
            ctx->tvars[t->as.var.id].lit_kind == TC_LIT_NONE &&
            !(chosen_outside && tc_resolve(ctx, expected) == t) &&
            !(outer_open && tc_occurs(ctx, t->as.var.id, expected, 0)) &&
            !(called && tc_occurs(ctx, t->as.var.id, ret, 0))) {
            tc_unify(ctx, t, tc_mk_prim(ctx, TC_PRIM_VOID), NULL);
            continue;
        }
        if ((cand->declaration || left_to_default(ctx, cand, gp.id, map, total)) && t->kind == TC_TY_VAR &&
            !cand->saw_unknown && !unread && !cand->keep_open && !(chosen_outside && tc_resolve(ctx, expected) == t) &&
            !(outer_open && tc_occurs(ctx, t->as.var.id, expected, 0)) &&
            !(called && tc_occurs(ctx, t->as.var.id, ret, 0)) &&
            ctx->tvars[t->as.var.id].lit_kind == TC_LIT_NONE && !infer_superclass(ctx, cand, t, reqs, nreq))
            return FAIL_CANDIDATE(cand, "type_mismatch",
                "generic parameter '%.*s' could not be inferred", (int)gp.name.len, gp.name.ptr);
        const TcTypeDef *made = t->kind == TC_TY_NOMINAL && t->as.nominal.type_def_idx < ctx->typedef_count
                              ? &ctx->typedefs[t->as.nominal.type_def_idx] : NULL;
        for (uint32_t k = 0; made && made->ast_decl && !chosen_outside && !cand->saw_unknown && !cand->keep_open &&
                             k < made->gen_param_count && k < t->as.nominal.type_arg_count; ++k) {
            TcType *part = tc_resolve(ctx, t->as.nominal.type_args[k]);
            if (part->kind != TC_TY_VAR || ctx->tvars[part->as.var.id].lit_kind != TC_LIT_NONE ||
                (outer_open && tc_occurs(ctx, part->as.var.id, expected, 0))) continue;
            return FAIL_CANDIDATE(cand, "type_mismatch",
                "generic parameter '%.*s' could not be inferred", (int)made->gen_params[k].name.len,
                made->gen_params[k].name.ptr);
        }
    }
    if (cand->is_member && cand->owner_type_idx < ctx->typedef_count &&
        ctx->typedefs[cand->owner_type_idx].ast_decl) {
        for (uint32_t i = 0; i < cand->owner_type_arg_count && i < cand->owner_gen_param_count; ++i) {
            TcType *t = tc_resolve(ctx, cand->owner_type_args[i]);
            if (t->kind != TC_TY_VAR || ctx->tvars[t->as.var.id].lit_kind != TC_LIT_NONE ||
                chosen_outside || cand->saw_unknown || continued ||
                (outer_open && tc_occurs(ctx, t->as.var.id, expected, 0))) continue;
            if (infer_superclass(ctx, cand, t, reqs, nreq)) continue;
            StrView name = cand->owner_gen_params[i].name;
            return FAIL_CANDIDATE(cand, "type_mismatch",
                "generic parameter '%.*s' could not be inferred", (int)name.len, name.ptr);
        }
    }
    /* Check bounds after defaulting. A shorthand member can leave an
     * argument open with just its own, less specific, protocol bound. */
    bool stated = cand->image_id && cand->rules && !cand->rules->unknown;
    for (uint32_t i = 0; !stated && i < nreq; ++i) {
        bool opened = false;
        for (uint32_t k = 0; sub.opened && k < sub.count; ++k)
            opened |= (sub.opened >> k & 1u) && sub.pairs[k].replacement == reqs[i].lhs;
        if (!satisfies_bound(ctx, cand, reqs[i].lhs, reqs[i].bound, opened)) return false;
    }
    /* What the unknown argument would have fixed stays open. */
    for (uint32_t i = 0; cand->saw_unknown && i < sub.count; ++i) {
        TcType *t = tc_resolve(ctx, sub.pairs[i].replacement);
        if (t->kind != TC_TY_VAR || ctx->tvars[t->as.var.id].open || ctx->tvars[t->as.var.id].lit_kind != TC_LIT_NONE) continue;
        tc_trail_push(ctx, t->as.var.id);
        ctx->tvars[t->as.var.id].open = true;
    }
    /* max(0, unknown) is not an Int: the other argument would have decided.
     * So would the elements of the receiver in values.reduce(0, +). */
    TcType *open = tc_resolve(ctx, ret);
    bool optional = open->kind == TC_TY_OPTIONAL;
    if (optional) open = tc_resolve(ctx, open->as.inner);
    bool vague = cand->saw_unknown || (cand->self_type && tc_type_has_unknown(ctx, cand->self_type, 0));
    for (uint32_t i = 0; i < cand->owner_type_arg_count && !vague; ++i)
        vague = tc_type_has_unknown(ctx, cand->owner_type_args[i], 0);
    if (open->kind == TC_TY_VAR && vague)
        ret = optional ? tc_mk_opt(ctx, tc_mk_unknown(ctx)) : tc_mk_unknown(ctx);
    cand->inst_ret = ret;
    ctx->chose_float = chose_float;
    if (cand->is_ranked) tc_keep_bindings(ctx, cand, &sub);
    if (index) {
        index->candidate = cand;
        /* A defaulted index is captured too. Evaluate the substituted
         * parameter list, including parameters omitted at the use site. */
        index->count = cand->param_count;
        if (index->count) index->types = ARENA_ALLOC_N(&ctx->arena, TcType *, index->count);
        for (uint32_t i = 0; i < index->count; ++i)
            index->types[i] = tc_subst(ctx, cand->params[i].type, &sub, 0);
        if (index->made) save_resolution(ctx, cand, &sub, map, total);
    } else {
        if (sub.opened && ctx->opts.language_mode && ctx->opts.language_mode < 6u &&
            !keep_fitting_boxes(ctx, cand, &sub, reqs, nreq)) return false;
        save_resolution(ctx, cand, &sub, map, total);
        if (left) tc_leave_rules(ctx, cand->rules, &sub, ctx->current_expr);
        if (!ctx->silent) {
            const AstExpr **used = total ? TC_SCRATCH_N(ctx, const AstExpr *, total) : NULL;
            for (uint32_t i = 0; i < total; ++i) used[i] = i < n ? args[i].value : trailing[i-n].closure;
            tc_record_effects(ctx, cand, &sub, used, map, total);
        }
    }
    return true;
}

/* ---- T from the place around the call ----
 *
 * func f<T>(...) -> T where an Any, a protocol or an AnyHashable is wanted: T is what the arguments are and its value is converted,
 * or T is the type of the place and the arguments are converted. Measured with 200 forms; stock keeps what converts less:
 * 1. T is what the arguments are, unless
 * 2. nothing but closures of several statements say what T is, which are read after the place: make { log(); return 1 };
 * 3. or a literal would not get its usual type, two(1.5, 1) and two(byte, 1), or the arguments have no type in common, two(1, "a"),
 *    and the place takes them. One argument alone is what it is. An AnyHashable costs more than the literal;
 * 4. or nothing but literals say what T is, and the place is an Optional or AnyHashable. */

typedef struct ParamSources { bool typed, literal, late; uint32_t count; } ParamSources;

bool tc_mentions_param(TcContext *ctx, TcType *ty, uint32_t id, unsigned depth) {
    if (!ty || depth > 24u) return false;
    ty = tc_resolve(ctx, ty);
    switch (ty->kind) {
        case TC_TY_GEN_PARAM: return ty->as.gen_param.id == id;
        case TC_TY_OPTIONAL: case TC_TY_ARRAY: case TC_TY_SET: case TC_TY_METATYPE: return tc_mentions_param(ctx, ty->as.inner, id, depth + 1u);
        case TC_TY_DICT: return tc_mentions_param(ctx, ty->as.dict.key, id, depth + 1u) || tc_mentions_param(ctx, ty->as.dict.val, id, depth + 1u);
        case TC_TY_TUPLE:
            for (uint32_t i = 0; i < ty->as.tuple.count; ++i) if (tc_mentions_param(ctx, ty->as.tuple.elems[i].type, id, depth + 1u)) return true;
            return false;
        case TC_TY_NOMINAL:
            for (uint32_t i = 0; i < ty->as.nominal.type_arg_count; ++i) if (tc_mentions_param(ctx, ty->as.nominal.type_args[i], id, depth + 1u)) return true;
            return false;
        default: return false;
    }
}

/* The one value that a closure gives; NULL if it has more statements or chooses between values. */
static const AstExpr *only_value(const AstExpr *closure) {
    const AstStmt *s = closure->as.closure.body_count == 1 ? closure->as.closure.body[0] : NULL;
    const AstExpr *value = s && (s->kind == STMT_EXPR || s->kind == STMT_RETURN) ? s->as.expr : NULL;
    return value && value->kind != EXPR_IF && value->kind != EXPR_SWITCH && value->kind != EXPR_DO ? value : NULL;
}

/* A call that gives its closure what it makes itself: thr { log(); return 1 }. */
static bool waits_inside(TcContext *ctx, const AstExpr *e) {
    while (e && (e->kind == EXPR_TRY || e->kind == EXPR_AWAIT)) e = tc_unwrap_parens(e->kind == EXPR_TRY ? e->as.try_expr.expr : e->as.unary.inner);
    if (!e || e->kind != EXPR_CALL) return false;
    bool late = false;
    for (uint32_t i = 0; i < e->as.call.arg_count + e->as.call.trailer_count; ++i) {
        const AstExpr *arg = i < e->as.call.arg_count ? tc_unwrap_parens(e->as.call.args[i].value) : e->as.call.trailers[i - e->as.call.arg_count].closure;
        if (!arg || arg->kind != EXPR_CLOSURE) return false;
        const AstExpr *value = only_value(arg);
        late |= !arg->as.closure.ret_type && (!value || waits_inside(ctx, value));
    }
    return late && tc_has_open_type(ctx, e);
}

static void read_source(TcContext *ctx, const TcSpecCand *cand, uint32_t parameter, uint32_t id, const AstExpr *arg, ParamSources *out) {
    TcType *param = tc_resolve(ctx, cand->params[parameter].type);
    if (!arg || arg->kind == EXPR_NIL || tc_expr_starts_with_implicit_member(arg)) return;
    if (param->kind == TC_TY_OPTIONAL && arg->kind == EXPR_CLOSURE) param = tc_resolve(ctx, param->as.inner);
    if (param->kind == TC_TY_FUNC) {
        if (!tc_mentions_param(ctx, param->as.func.ret, id, 0)) return;
        const bool own = cand->params[parameter].facts.autoclosure;
        if (!own && (arg->kind != EXPR_CLOSURE || arg->as.closure.ret_type || !arg->as.closure.body_count)) {
            ++out->count;
            out->typed = true;
            return;
        }
        const AstExpr *value = own ? arg : only_value(arg);
        ++out->count;
        if (!value || waits_inside(ctx, value)) out->late = true;
        else if (has_own_type(value, true) || (value->kind == EXPR_CALL && tc_has_closed_type(ctx, value))) out->typed = true;
        else out->literal = true;
    } else if (tc_mentions_param(ctx, param, id, 0)) {
        out->count += param->kind == TC_TY_ARRAY && arg->kind == EXPR_ARRAY ? arg->as.array.elem_count : 1u;
        if (settles_param(ctx, param, id, arg, true) || (arg->kind == EXPR_CALL && tc_has_closed_type(ctx, arg))) out->typed = true;
        else out->literal = true;
    }
}

/* One silent attempt. The price counts from literals of an unusual type on; what costs less is no reason to leave the arguments. */
static bool attempt(TcContext *ctx, const TcSpecCand *cand, const AstCallArg *args, uint32_t n, const AstTrailingClosure *trailing,
                    uint32_t nt, TcType *expected, bool place, int32_t *price) {
    TcSpecCand trial = *cand;
    const uint32_t mark = tc_trail_mark(ctx), vars = ctx->tvar_count, dots = ctx->dot_resolutions, overloads = ctx->overload_resolutions;
    const uint32_t missing = ctx->missing_sendable;
    const uint32_t proto_defaults = ctx->proto_defaults;
    const bool silent = ctx->silent, had_error = ctx->spec_had_error;
    const int32_t cost = ctx->spec_cost;
    trial.early_result = place;
    trial.late_result = !place;
    trial.fail_reason = trial.fail_detail = NULL;
    trial.keep_going = false;
    ctx->silent = true;
    ctx->spec_had_error = false;
    ctx->spec_cost = 0;
    const bool fits = try_candidate(ctx, &trial, args, n, trailing, nt, expected, NULL) && !ctx->spec_had_error;
    *price = trial.cost / tc_literal_cost(ctx, false, 1);
    tc_trail_rollback(ctx, mark);
    tc_drop_tvars(ctx, vars);
    ctx->silent = silent;
    ctx->spec_had_error = had_error;
    ctx->spec_cost = cost;
    ctx->dot_resolutions = dots;
    ctx->overload_resolutions = overloads;
    ctx->missing_sendable = missing;
    ctx->proto_defaults = proto_defaults;
    return fits;
}

/* The arguments that say what T is have types of which no other type is the common one. When that is not sure: false. */
static bool are_apart(TcContext *ctx, const TcSpecCand *cand, const AstCallArg *args, const uint32_t *map, uint32_t n, uint32_t id) {
    TcType **types = TC_SCRATCH_N(ctx, TcType *, n + 1u);
    uint32_t count = 0;
    bool apart = false, literal;
    for (uint32_t i = 0; i < n; ++i) {
        TcType *param = tc_resolve(ctx, cand->params[map[i]].type);
        const AstExpr *arg = tc_unwrap_parens(args[i].value);
        if (!tc_mentions_param(ctx, param, id, 0)) continue;
        if (param->kind == TC_TY_ARRAY && arg && arg->kind == EXPR_ARRAY && tc_resolve(ctx, param->as.inner)->kind == TC_TY_GEN_PARAM) {
            TcType **more = TC_SCRATCH_N(ctx, TcType *, count + arg->as.array.elem_count + n + 1u);
            if (count) memcpy(more, types, count * sizeof(*more));
            types = more;
            for (uint32_t k = 0; k < arg->as.array.elem_count; ++k)
                if (!(types[count++] = tc_type_alone(ctx, arg->as.array.elems[k], &literal))) return false;
        } else if (param->kind != TC_TY_GEN_PARAM || !(types[count++] = tc_type_alone(ctx, arg, &literal))) return false;
    }
    /* Of each two neighbours: if one pair is apart, all are, as long as no pair is unsure. */
    for (uint32_t i = 1; i < count; ++i) {
        const TcImageAnswer one = tc_share_no_type(ctx, types[i - 1u], types[i]);
        if (one == TC_IMAGE_UNKNOWN) return false;
        apart |= one == TC_IMAGE_YES;
    }
    return apart;
}

static void settle_place(TcContext *ctx, TcSpecCand *cand, const AstCallArg *args, uint32_t n, const AstTrailingClosure *trailing,
                         uint32_t nt, TcType *expected) {
    if (cand->place_of == expected) return;                     /* decided by the trial before */
    if (cand->place_of) cand->early_result = cand->late_result = false;
    cand->place_of = NULL;
    TcType *own = cand->ret_type ? tc_resolve(ctx, cand->ret_type) : NULL;
    if (!own || own->kind != TC_TY_GEN_PARAM || cand->is_init || n + nt == 0) return;
    bool is_own = false;
    for (uint32_t i = 0; i < cand->gen_param_count; ++i) is_own |= cand->gen_params[i].id == own->as.gen_param.id;
    if (!is_own) return;
    TcType *place = tc_unwrap_alias(ctx, tc_resolve(ctx, expected));
    const bool optional = place->kind == TC_TY_OPTIONAL;
    while (place->kind == TC_TY_OPTIONAL) place = tc_unwrap_alias(ctx, tc_resolve(ctx, place->as.inner));
    const bool hashable = place->kind == TC_TY_NOMINAL && tc_is_any_hashable(ctx, place);
    if (!hashable && place->kind != TC_TY_ANY && !tc_is_existential(ctx, place)) return;
    uint32_t *map = TC_SCRATCH_N(ctx, uint32_t, n + nt);
    if (!map_arguments(ctx, cand, map, args, n, trailing, nt, true)) return;
    ParamSources from = {0};
    for (uint32_t i = 0; i < n + nt; ++i)
        read_source(ctx, cand, map[i], own->as.gen_param.id, tc_unwrap_parens(i < n ? args[i].value : trailing[i - n].closure), &from);
    if (!from.typed && !from.literal && !from.late) return;
    cand->place_of = expected;
    int32_t kept = 0, taken = 0;
    bool keeps = false;
    const bool late = !from.typed && !from.literal, literals = !from.typed && from.literal;
    if (!late && !(literals && optional && !hashable)) {
        keeps = attempt(ctx, cand, args, n, trailing, nt, expected, false, &kept);
        const int32_t hash = tc_conversion_cost(ctx, TC_CONV_HASHABLE, 1) / tc_literal_cost(ctx, false, 1), unusual = hashable ? kept % hash : kept;
        if (keeps && (hashable ? from.typed || unusual : !unusual || from.count == 1u)) {
            cand->late_result = true;
            return;
        }
        if (!keeps && !are_apart(ctx, cand, args, map, n, own->as.gen_param.id)) return;
    }
    bool takes = attempt(ctx, cand, args, n, trailing, nt, expected, true, &taken);
    if (takes && keeps && !hashable && taken >= kept) takes = false;
    cand->by_price = takes && keeps;
    if (takes) cand->early_result = true;
    else if (late) cand->early_result = true;                   /* stock has no second choice either: an error */
    else cand->late_result = keeps || attempt(ctx, cand, args, n, trailing, nt, expected, false, &kept);
}

/* Tries a call and leaves nothing of that behind but `lift`. */
static bool try_quietly(TcContext *ctx, const TcSpecCand *cand, const AstCallArg *args, uint32_t n,
                        const AstTrailingClosure *trailing, uint32_t nt, TcType *expected, TcLift *lift) {
    TcSpecCand trial = *cand;
    const uint32_t mark = tc_trail_mark(ctx), vars = ctx->tvar_count, dots = ctx->dot_resolutions, overloads = ctx->overload_resolutions;
    const bool silent = ctx->silent, had_error = ctx->spec_had_error, vague = ctx->spec_vague;
    const int32_t cost = ctx->spec_cost;
    const uint32_t missing = ctx->missing_sendable;
    const uint32_t proto_defaults = ctx->proto_defaults;
    TcLift *outer = ctx->lift;
    ctx->silent = true;
    ctx->spec_had_error = false;
    ctx->lift = lift;
    trial.fail_reason = trial.fail_detail = NULL;
    trial.keep_going = false;
    const bool fits = try_candidate(ctx, &trial, args, n, trailing, nt, expected, NULL) && !ctx->spec_had_error;
    ctx->lift = outer;
    tc_trail_rollback(ctx, mark);
    tc_drop_tvars(ctx, vars);
    ctx->silent = silent;
    ctx->spec_had_error = had_error;
    ctx->spec_vague = vague;
    ctx->spec_cost = cost;
    ctx->missing_sendable = missing;
    ctx->proto_defaults = proto_defaults;
    ctx->dot_resolutions = dots;
    ctx->overload_resolutions = overloads;
    return fits;
}

/* See TcLift. */
static void lift_literal(TcContext *ctx, TcSpecCand *cand, const AstCallArg *args, uint32_t n,
                         const AstTrailingClosure *trailing, uint32_t nt, TcType *expected) {
    cand->lifted = NULL;
    if (!ctx->opts.image || !cand->gen_param_count) return;
    bool literal = false, closure = nt != 0;
    for (uint32_t i = 0; i < n; ++i) {
        literal |= is_literal(args[i].value);
        closure |= args[i].value && args[i].value->kind == EXPR_CLOSURE;
    }
    if (!literal || !closure) return;
    TcLift lift = {0};
    (void)try_quietly(ctx, cand, args, n, trailing, nt, expected, &lift);
    if (!lift.want) return;
    cand->lifted_id = lift.gen_id;
    cand->lifted = lift.want;
    if (!try_quietly(ctx, cand, args, n, trailing, nt, expected, NULL)) cand->lifted = NULL;
}

static uint32_t optional_depth(TcContext *ctx, TcType *type) {
    uint32_t depth = 0;
    for (type = tc_unwrap_alias(ctx, tc_resolve(ctx, type));
         type && type->kind == TC_TY_OPTIONAL;
         type = tc_unwrap_alias(ctx, tc_resolve(ctx, type->as.inner)))
        depth++;
    return depth;
}

/* In `let a: [Base] = Array(derived.values)` the argument fixes the elements, and the list is converted afterwards. That shows
 * when the elements of the place clash with those of the argument. */
static bool is_proto_default(const TcContext *ctx, const TcSpecCand *c) {
    if (c->default_protocol) return true;
    const uint32_t owner = c->declared_in ? c->declared_in - 1u : TC_NO_INDEX;
    return c->is_init && owner != TC_NO_INDEX && owner < ctx->typedef_count &&
           ctx->typedefs[owner].kind == TC_NOM_PROTOCOL;
}

static bool solve_candidate(TcContext *ctx, TcSpecCand *cand,
                            const AstCallArg *args, uint32_t n,
                            const AstTrailingClosure *trailing, uint32_t nt, TcType *expected,
                            TcIndexSelection *index) {
    if (ctx->opts.image && expected) settle_place(ctx, cand, args, n, trailing, nt, expected);
    const uint32_t before = ctx->missing_sendable;
    const uint32_t before_proto = ctx->proto_defaults;
    const bool open_owner = cand->is_init && cand->self_type && tc_type_has_variable(ctx, cand->self_type, 0);
    const uint32_t mark = tc_trail_mark(ctx), vars = ctx->tvar_count;
    const bool had_error = ctx->spec_had_error;
    cand->result_clashes = cand->result_waits = false;
    cand->subscript_hint = NULL;
    cand->subscript_retry_arg = 0;
    lift_literal(ctx, cand, args, n, trailing, nt, expected);
    bool fits = try_candidate(ctx, cand, args, n, trailing, nt, expected, index);
    if (!fits && ctx->opts.image && cand->iuo_retry_arg && !cand->keep_going) {
        const char *reason = cand->fail_reason, *detail = cand->fail_detail;
        const bool clashes = cand->result_clashes, waits = cand->result_waits, erred = ctx->spec_had_error;
        uint32_t iarg = cand->iuo_retry_arg;
        tc_trail_rollback(ctx, mark);
        tc_drop_tvars(ctx, vars);
        ctx->spec_had_error = had_error;
        cand->fail_reason = cand->fail_detail = NULL;
        cand->iuo_retry_arg = iarg;
        fits = try_candidate(ctx, cand, args, n, trailing, nt, expected, index) && ctx->spec_had_error == had_error;
        if (!fits) {
            cand->iuo_retry_arg = 0;
            cand->result_clashes = clashes, cand->result_waits = waits;
            cand->fail_reason = reason;
            cand->fail_detail = detail;
            ctx->spec_had_error = erred;
        }
    }
    /* An IUO normally binds T to Optional<U>. A use of T inside a closure
     * can require U instead. Retry only during the trial, then replay the
     * chosen binding when publishing the call and its argument conversions. */
    if (!fits && ctx->silent && cand->iuo_arg && !cand->use_iuo_payload && !cand->keep_going) {
        TcSpecCand retry = *cand;
        bool erred = ctx->spec_had_error;
        tc_trail_rollback(ctx, mark);
        tc_drop_tvars(ctx, vars);
        ctx->spec_had_error = had_error;
        retry.fail_reason = retry.fail_detail = NULL;
        retry.use_iuo_payload = true;
        fits = try_candidate(ctx, &retry, args, n, trailing, nt, expected, index) && ctx->spec_had_error == had_error;
        if (fits) *cand = retry;
        else ctx->spec_had_error = erred;
    }
    if (!fits && ctx->opts.image && cand->subscript_retry_arg && cand->subscript_hint && !cand->keep_going) {
        const char *reason = cand->fail_reason, *detail = cand->fail_detail;
        const bool clashes = cand->result_clashes, waits = cand->result_waits, erred = ctx->spec_had_error;
        TcType *sh = cand->subscript_hint;
        uint32_t sarg = cand->subscript_retry_arg;
        tc_trail_rollback(ctx, mark);
        if (!tc_type_has_variable(ctx, sh, 0)) tc_drop_tvars(ctx, vars);
        ctx->spec_had_error = had_error;
        cand->fail_reason = cand->fail_detail = NULL;
        cand->subscript_hint = sh;
        cand->subscript_retry_arg = sarg;
        fits = try_candidate(ctx, cand, args, n, trailing, nt, expected, index) && ctx->spec_had_error == had_error;
        if (!fits) {
            cand->subscript_hint = NULL;
            cand->subscript_retry_arg = 0;
            cand->result_clashes = clashes, cand->result_waits = waits;
            cand->fail_reason = reason;
            cand->fail_detail = detail;
            ctx->spec_had_error = erred;
        }
    }
    if (!fits && ctx->opts.image && !cand->joined && !cand->keep_going && cand->gen_param_count && n + nt && cand->accepted) {
        /* What the arguments have in common, see typecheck_join.c. */
        const char *reason = cand->fail_reason, *detail = cand->fail_detail;
        const bool clashes = cand->result_clashes, waits = cand->result_waits, erred = ctx->spec_had_error;
        tc_trail_rollback(ctx, mark);
        tc_drop_tvars(ctx, vars);
        ctx->spec_had_error = had_error;
        if (tc_join_arguments(ctx, cand, cand->mapping, args, n, trailing, nt)) {
            cand->fail_reason = cand->fail_detail = NULL;
            fits = try_candidate(ctx, cand, args, n, trailing, nt, expected, index) && ctx->spec_had_error == had_error;
        }
        if (!fits) {
            cand->joined = NULL;
            cand->result_clashes = clashes, cand->result_waits = waits;
            cand->fail_reason = reason;
            cand->fail_detail = detail;
            ctx->spec_had_error = erred;
        }
    }
    /* Matching T? against an optional existential first binds T to the
     * payload. If that fails, infer T from the arguments and box afterwards. */
    bool opt_wait = false;
    if (!fits && ctx->opts.image && expected && cand->ret_type && !cand->late_result && !cand->early_result) {
        const uint32_t depth = optional_depth(ctx, expected);
        opt_wait = depth > optional_depth(ctx, cand->ret_type);
        if (depth && !opt_wait && cand->gen_param_count && n + nt) {
            TcType *box = tc_unwrap_alias(ctx, tc_resolve(ctx, expected));
            while (box->kind == TC_TY_OPTIONAL) box = tc_unwrap_alias(ctx, tc_resolve(ctx, box->as.inner));
            opt_wait = tc_is_existential(ctx, box);
        }
    }
    if (!fits && (cand->result_clashes || cand->result_waits || opt_wait) && ctx->opts.image) {
        const char *reason = cand->fail_reason, *detail = cand->fail_detail;
        const bool erred = ctx->spec_had_error;
        tc_trail_rollback(ctx, mark);
        tc_drop_tvars(ctx, vars);
        ctx->spec_had_error = had_error;
        cand->fail_reason = cand->fail_detail = NULL;
        cand->late_result = cand->result_clashes || opt_wait;
        cand->early_result = !cand->late_result;
        fits = try_candidate(ctx, cand, args, n, trailing, nt, expected, index);
        if (!fits && opt_wait && !cand->result_clashes) {
            tc_trail_rollback(ctx, mark);
            tc_drop_tvars(ctx, vars);
            ctx->spec_had_error = had_error;
            cand->fail_reason = cand->fail_detail = NULL;
            cand->late_result = false;
            cand->early_result = true;
            fits = try_candidate(ctx, cand, args, n, trailing, nt, expected, index);
        }
        if (!fits) {
            cand->late_result = cand->early_result = false;
            cand->fail_reason = reason;
            cand->fail_detail = detail;
            ctx->spec_had_error = erred;
        }
    }
    cand->missing = ctx->missing_sendable - before;
    cand->proto_defaults = ctx->proto_defaults - before_proto;
    ctx->proto_defaults = before_proto;
    if (fits) tc_note_open_result(ctx, cand, open_owner);
    return fits;
}

/* A call following T(x) can supply the last argument of T. Try a unique
 * method with the bindings of this initializer still in scope. The inner
 * trial rolls back its own bindings before we try another initializer. */
static bool initializer_allows_member(TcContext *ctx, TcSpecCand *c, TcType *result, uint32_t tid, StrView name) {
    TcMemberDef members[2];
    uint32_t n = tc_collect_members_rec(ctx, tid, name, false, true, members, 2, 0);
    if (!n) return false;
    const TcMemberDef *m = &members[0];
    const AstExpr *call = ctx->member_call;
    if (n == 1 && !m->not_known && m->owner_type_idx == tid && !m->gen_param_count && m->kind == TC_MEM_FUNC &&
        call && call->kind == EXPR_CALL && call->as.call.callee == ctx->member_of && !call->as.call.trailer_count && !ctx->in_made_for) {
        TcSpecCand next = tc_member_to_cand(ctx, m, result, tid, NULL);
        const AstExpr *inner = ctx->current_expr, *use = ctx->member_of;
        ctx->current_expr = call;
        ctx->member_of = NULL;
        ctx->in_made_for = true;
        bool fits = tc_match_and_check_candidate(ctx, &next, call->as.call.args, call->as.call.arg_count, NULL, 0, NULL);
        ctx->in_made_for = false;
        ctx->member_of = use;
        ctx->current_expr = inner;
        return fits;
    }
    /* Without a single signature, keep the open alternative as a fallback. */
    for (uint32_t i = 0; i < c->owner_type_arg_count; ++i) {
        TcType *t = tc_resolve(ctx, c->owner_type_args[i]);
        if (t->kind == TC_TY_VAR && ctx->tvars[t->as.var.id].lit_kind == TC_LIT_NONE) c->open_constructor = true;
    }
    return true;
}

/* Whether what follows a call, as in f().count or f()[0], can be done with a result of this type.
 * What is not known is taken to be possible. */
static bool allows_use(TcContext *ctx, TcSpecCand *candidate) {
    /* In test(x) ? x + 1 : x, try both branches before committing to an overload that fixes x. */
    const AstExpr *branches = ctx->tested_branches;
    if (branches && branches->as.ternary.cond == ctx->current_expr) {
        return tc_try_context(ctx, branches->as.ternary.then_expr, NULL) &&
               tc_try_context(ctx, branches->as.ternary.else_expr, NULL);
    }
    TcType *result = candidate->inst_ret;
    const AstExpr *use = ctx->member_of;
    bool optional = false;
    if (!use || !ctx->current_expr || tc_used_base(use, &optional) != ctx->current_expr) return true;
    TcType *type = tc_unwrap_alias(ctx, tc_resolve(ctx, result));
    if (tc_type_has_unknown(ctx, type, 0)) return true;
    if (optional || type->implicit_unwrap) {
        if (type->kind != TC_TY_OPTIONAL) return false;
        if (!optional) candidate->cost += tc_conversion_cost(ctx, TC_CONV_FORCE, 0);
        type = tc_unwrap_alias(ctx, tc_resolve(ctx, type->as.inner));
    }
    if (use->kind == EXPR_MEMBER) {
        StrView member = use->as.member.member.name;
        if (sv_eq_cstr(member, "self")) return true;
        uint32_t tid = tc_get_type_def_for_type(ctx, type);
        TcMemberDef found;
        if (tid == TC_NO_INDEX) {
            /* A projection of an active parameter has only the members its
             * bounds provide, just like the parameter itself. */
            while (type->kind == TC_TY_GEN_PARAM && type->as.gen_param.id < ctx->gen_slot_cap) {
                const TcProjection *part = ctx->gen_slots[type->as.gen_param.id].projection;
                if (!part) break;
                type = part->base;
            }
            uint32_t id = 0;
            return type->kind != TC_TY_GEN_PARAM ||
                   !tc_lookup_active_gen(ctx, type->as.gen_param.name, &id) || id != type->as.gen_param.id;
        }
        if (!ctx->member_of_needs_opt) {
            if (!candidate->constructs || candidate->owner_type_idx != tid || !candidate->owner_type_arg_count)
                return tc_collect_members_rec(ctx, tid, member, false, true, &found, 1, 0);
            return initializer_allows_member(ctx, candidate, type, tid, member);
        }
        uint32_t nm = 0;
        TcMemberDef *ms = tc_all_members(ctx, tid, member, false, true, &nm);
        for (uint32_t i = 0; i < nm; ++i) {
            if (ms[i].not_known) return true;
            if (ms[i].kind != TC_MEM_VAR && ms[i].kind != TC_MEM_LET) continue;
            TcSubst sub;
            tc_receiver_subst(ctx, &sub, type, tid, &ms[i]);
            TcType *pt = tc_unwrap_alias(ctx, tc_resolve(ctx, tc_subst(ctx, ms[i].type, &sub, 0)));
            if (pt->kind == TC_TY_OPTIONAL || pt->implicit_unwrap ||
                pt->kind == TC_TY_VAR || tc_type_has_unknown(ctx, pt, 0))
                return true;
        }
        return false;
    }
    if (type->kind == TC_TY_OPTIONAL) return false;
    const AstCallArg *args = use->as.call.args;
    uint32_t count = use->as.call.arg_count;
    if (count && sv_eq_cstr(args[0].label, "keyPath")) return true;
    const AstExpr *current = ctx->current_expr;
    bool outer_needs_opt = ctx->member_of_needs_opt;
    ctx->member_of = NULL;
    ctx->member_of_needs_opt = false;
    ctx->current_expr = use;
    TcIndexSelection chosen = {0};
    if (!tc_dynamic_subscript(ctx, type, args, count, use->loc, NULL, &chosen))
        (void)tc_indexed_value(ctx, tc_open_collection(ctx, type), args, count, use->loc, NULL, NULL, NULL);
    ctx->member_of = use;
    ctx->member_of_needs_opt = outer_needs_opt;
    ctx->current_expr = current;
    bool allowed = !ctx->spec_had_error;
    ctx->spec_had_error = false;
    return allowed;
}

/* f() is not the overload whose result lacks what is asked of it, if another one has that. */
static uint32_t leave_out_useless(TcSpecCand *cands, uint32_t count, uint32_t feasible) {
    uint32_t useful = 0;
    for (uint32_t i = 0; i < count; ++i) useful += cands[i].fits && !cands[i].is_useless;
    if (!useful) return feasible;
    for (uint32_t i = 0; i < count; ++i) cands[i].fits &= !cands[i].is_useless;
    return useful;
}

bool tc_match_and_check_candidate(TcContext *ctx, TcSpecCand *cand,
                                  const AstCallArg *args, uint32_t n,
                                  const AstTrailingClosure *trailing, uint32_t nt,
                                  TcType *expected) {
    uint32_t mark = tc_trail_mark(ctx), vars = ctx->tvar_count;
    TcScratchMark sm = tc_scratch_mark(ctx);
    bool silent = ctx->silent, had_error = ctx->spec_had_error;
    int32_t cost = ctx->spec_cost;
    uint32_t omitted = ctx->spec_omitted;
    uint32_t dots = ctx->dot_resolutions, overloads = ctx->overload_resolutions;
    ctx->silent = true;
    ctx->spec_had_error = false;
    ctx->spec_cost = 0;
    ctx->spec_omitted = 0;
    cand->fail_reason = cand->fail_detail = NULL;
    bool ok = solve_candidate(ctx, cand, args, n, trailing, nt, expected, NULL) &&
              !ctx->spec_had_error;
    cand->open_constructor = false;
    cand->is_useless = ok && ctx->opts.image && !allows_use(ctx, cand);
    /* An inferred closure result provides no evidence for a generic return type. Prefer an overload
     * whose arguments settle the result, keeping the open one if there is no such alternative. */
    if (ok && expected && expected == ctx->cur_ret_type) {
        TcType *result = tc_resolve(ctx, expected);
        if (result->kind == TC_TY_VAR && ctx->tvars[result->as.var.id].lit_kind == TC_LIT_NONE) cand->is_useless = true;
    }
    uint32_t total = n + nt;
    uint32_t map_stack[32], *map_copy = NULL;
    bool keep_map = ok && cand->mapping && total;
    if (keep_map) {
        map_copy = total <= 32u ? map_stack : malloc(total * sizeof(*map_copy));
        if (map_copy) memcpy(map_copy, cand->mapping, total * sizeof(*map_copy));
        else keep_map = false;
    }
    TcRequirement req_stack[16], *req_copy = NULL;
    uint32_t req_n = cand->demand_count;
    bool keep_req = ok && cand->demands && req_n;
    if (keep_req) {
        req_copy = req_n <= 16u ? req_stack : malloc(req_n * sizeof(*req_copy));
        if (req_copy) memcpy(req_copy, cand->demands, req_n * sizeof(*req_copy));
        else keep_req = false;
    }
    tc_trail_rollback(ctx, mark);
    tc_drop_tvars(ctx, vars);
    tc_scratch_release(ctx, sm);
    if (keep_map) {
        uint32_t *kept = TC_SCRATCH_N(ctx, uint32_t, total);
        memcpy(kept, map_copy, total * sizeof(*kept));
        cand->mapping = kept;
        if (map_copy != map_stack) free(map_copy);
    } else {
        cand->mapping = NULL;
    }
    if (keep_req) {
        TcRequirement *kept = TC_SCRATCH_N(ctx, TcRequirement, req_n);
        memcpy(kept, req_copy, req_n * sizeof(*kept));
        cand->demands = kept;
        if (req_copy != req_stack) free(req_copy);
    } else if (!ok) {
        cand->demands = NULL;
        cand->demand_count = 0;
    }
    ctx->silent = silent;
    ctx->spec_had_error = had_error;
    ctx->spec_cost = cost;
    ctx->spec_omitted = omitted;
    ctx->dot_resolutions = dots;
    ctx->overload_resolutions = overloads;
    return ok;
}

bool tc_type_has_unknown(TcContext *ctx, TcType *ty, unsigned depth) {
    if (!ty || depth > 24u) return false;
    if (ty->kind == TC_TY_VAR) ty = tc_resolve(ctx, ty);
    switch (ty->kind) {
        case TC_TY_ERROR: return true;
        case TC_TY_OPTIONAL: case TC_TY_ARRAY: case TC_TY_SET: case TC_TY_METATYPE:
            return tc_type_has_unknown(ctx, ty->as.inner, depth + 1u);
        case TC_TY_DICT:
            return tc_type_has_unknown(ctx, ty->as.dict.key, depth + 1u) ||
                   tc_type_has_unknown(ctx, ty->as.dict.val, depth + 1u);
        case TC_TY_TUPLE:
            for (uint32_t i = 0; i < ty->as.tuple.count; ++i)
                if (tc_type_has_unknown(ctx, ty->as.tuple.elems[i].type, depth + 1u)) return true;
            return false;
        case TC_TY_FUNC:
            for (uint32_t i = 0; i < ty->as.func.param_count; ++i)
                if (tc_type_has_unknown(ctx, ty->as.func.params[i].type, depth + 1u)) return true;
            return tc_type_has_unknown(ctx, ty->as.func.ret, depth + 1u);
        case TC_TY_NOMINAL:
            for (uint32_t i = 0; i < ty->as.nominal.type_arg_count; ++i)
                if (tc_type_has_unknown(ctx, ty->as.nominal.type_args[i], depth + 1u)) return true;
            return false;
        default: return false;
    }
}

bool tc_type_is_open(TcContext *ctx, TcType *ty) { return has_variable(ctx, ty, false, 0); }

bool tc_type_has_variable(TcContext *ctx, TcType *ty, unsigned depth) {
    return has_variable(ctx, ty, true, depth);
}

/* Generic library signatures omit their requirements, and headers their
 * Swift names, so a mismatch against one is no proof of a wrong call. */
static bool approximate_signature(TcContext *ctx, const TcSpecCand *cand) {
    if (cand->is_exact) return false;
    if (cand->is_objc || cand->headers_add_more || (cand->is_from_sdk && (cand->gen_param_count ||
                                                cand->owner_gen_param_count))) return true;
    for (uint32_t i = 0; i < cand->param_count; ++i)
        if (tc_type_has_unknown(ctx, cand->params[i].type, 0)) return true;
    return tc_type_has_unknown(ctx, cand->self_type, 0);
}

/* A type of the program can have the name of a library type. */
static bool same_declarations(TcContext *ctx, TcType *a, TcType *b, unsigned depth) {
    a = tc_unwrap_alias(ctx, tc_resolve(ctx, a)), b = tc_unwrap_alias(ctx, tc_resolve(ctx, b));
    if (a == b || depth > 24u) return true;
    if ((a->opaque || b->opaque) && !tc_same_hidden(ctx, a->opaque, b->opaque)) return false;
    if (a->kind != b->kind) {
        const TcType *named = a->kind == TC_TY_NOMINAL ? a : b->kind == TC_TY_NOMINAL ? b : NULL;
        return !named || named->as.nominal.type_def_idx >= ctx->typedef_count || !ctx->typedefs[named->as.nominal.type_def_idx].ast_decl;
    }
    switch (a->kind) {
        case TC_TY_OPTIONAL: case TC_TY_ARRAY: case TC_TY_SET: case TC_TY_METATYPE:
            return same_declarations(ctx, a->as.inner, b->as.inner, depth + 1u);
        case TC_TY_DICT:
            return same_declarations(ctx, a->as.dict.key, b->as.dict.key, depth + 1u) &&
                   same_declarations(ctx, a->as.dict.val, b->as.dict.val, depth + 1u);
        case TC_TY_TUPLE:
            for (uint32_t i = 0; i < a->as.tuple.count && i < b->as.tuple.count; ++i)
                if (!same_declarations(ctx, a->as.tuple.elems[i].type, b->as.tuple.elems[i].type, depth + 1u)) return false;
            return true;
        case TC_TY_FUNC:
            for (uint32_t i = 0; i < a->as.func.param_count && i < b->as.func.param_count; ++i)
                if (!same_declarations(ctx, a->as.func.params[i].type, b->as.func.params[i].type, depth + 1u)) return false;
            return same_declarations(ctx, a->as.func.ret, b->as.func.ret, depth + 1u);
        case TC_TY_NOMINAL: {
            uint32_t x = a->as.nominal.type_def_idx, y = b->as.nominal.type_def_idx;
            if (x < ctx->typedef_count && y < ctx->typedef_count && x != y) return false;
            for (uint32_t i = 0; i < a->as.nominal.type_arg_count && i < b->as.nominal.type_arg_count; ++i)
                if (!same_declarations(ctx, a->as.nominal.type_args[i], b->as.nominal.type_args[i], depth + 1u)) return false;
            return true;
        }
        default: return true;
    }
}

static int fmt_eff_kind(const TcContext *ctx, const TcType *r, TcPrimKind *prim, TcLitKind *lit) {
    if (r->kind == TC_TY_VAR && r->as.var.id < ctx->tvar_count) {
        TcLitKind lk = ctx->tvars[r->as.var.id].lit_kind;
        if (lk == TC_LIT_INT) { *prim = TC_PRIM_INT; return TC_TY_PRIM; }
        if (lk == TC_LIT_FLOAT) { *prim = TC_PRIM_DOUBLE; return TC_TY_PRIM; }
        if (lk == TC_LIT_STRING) { *prim = TC_PRIM_STRING; return TC_TY_PRIM; }
        *lit = lk;
    }
    if (r->kind == TC_TY_PRIM) *prim = r->as.prim;
    return r->kind;
}

/* Structural equality matching tc_format_type without building strings. Returns -1 to request fallback. */
static int type_same_rec(const TcContext *ctx, const TcType *a, const TcType *b, uint32_t depth) {
    if (a == b) return 1;
    if (depth > 16u) return -1;
    if (!a || !b) return 0;
    if (a->kind == TC_TY_VAR) a = tc_resolve(ctx, (TcType *)a);
    if (b->kind == TC_TY_VAR) b = tc_resolve(ctx, (TcType *)b);
    if (a == b) return 1;
    if (a->opaque || b->opaque) {
        const bool ab = a->opaque && a->opaque->base;
        const bool bb = b->opaque && b->opaque->base;
        if (ab || bb) {
            if (ab != bb) return 0;
            if (!sv_eq(a->opaque->member, b->opaque->member)) return 0;
            return type_same_rec(ctx, a->opaque->base, b->opaque->base, depth + 1u);
        }
        if ((!a->opaque) != (!b->opaque)) return 0;
    }
    if (a->kind != TC_TY_VAR && b->kind != TC_TY_VAR && a->kind != b->kind) return 0;
    TcPrimKind pa = TC_PRIM_INT, pb = TC_PRIM_INT;
    TcLitKind la = TC_LIT_NONE, lb = TC_LIT_NONE;
    int ka = fmt_eff_kind(ctx, a, &pa, &la);
    int kb = fmt_eff_kind(ctx, b, &pb, &lb);
    if (ka != kb) return 0;
    switch (ka) {
        case TC_TY_ERROR:
            return 1;
        case TC_TY_ANY:
            return ((a->exist & TC_EXIST_ANY_OBJECT) != 0) == ((b->exist & TC_EXIST_ANY_OBJECT) != 0);
        case TC_TY_PRIM:
            return pa == pb;
        case TC_TY_VAR:
            if (la != lb) return 0;
            if (la != TC_LIT_NONE) return 1;
            if (a->as.var.id >= ctx->tvar_count || b->as.var.id >= ctx->tvar_count) return -1;
            return a->as.var.id == b->as.var.id &&
                   ctx->tvars[a->as.var.id].open == ctx->tvars[b->as.var.id].open;
        case TC_TY_GEN_PARAM:
            return sv_eq(a->as.gen_param.name, b->as.gen_param.name);
        case TC_TY_OPTIONAL:
        case TC_TY_ARRAY:
        case TC_TY_SET:
        case TC_TY_METATYPE:
            return type_same_rec(ctx, a->as.inner, b->as.inner, depth + 1u);
        case TC_TY_DICT: {
            int k = type_same_rec(ctx, a->as.dict.key, b->as.dict.key, depth + 1u);
            if (k <= 0) return k;
            return type_same_rec(ctx, a->as.dict.val, b->as.dict.val, depth + 1u);
        }
        case TC_TY_TUPLE: {
            bool ra = tc_is_repeat(a), rb = tc_is_repeat(b);
            if (ra || rb) {
                if (ra != rb) return 0;
                return type_same_rec(ctx, a->as.tuple.elems[0].type, b->as.tuple.elems[0].type, depth + 1u);
            }
            if (tc_is_pack(a) != tc_is_pack(b)) return 0;
            if (a->as.tuple.count != b->as.tuple.count) return 0;
            for (uint32_t i = 0; i < a->as.tuple.count; i++) {
                StrView la_s = a->as.tuple.elems[i].label;
                StrView lb_s = b->as.tuple.elems[i].label;
                if (sv_eq_cstr(la_s, "_")) la_s = sv_empty();
                if (sv_eq_cstr(lb_s, "_")) lb_s = sv_empty();
                if (!sv_eq(la_s, lb_s)) return 0;
                int eq = type_same_rec(ctx, a->as.tuple.elems[i].type, b->as.tuple.elems[i].type, depth + 1u);
                if (eq <= 0) return eq;
            }
            return 1;
        }
        case TC_TY_FUNC: {
            if (a->as.func.param_count != b->as.func.param_count) return 0;
            if (a->as.func.is_async != b->as.func.is_async) return 0;
            const TcType *ta = NULL, *tb = NULL;
            int tha = 0, thb = 0;
            if (a->as.func.is_throws && a->as.func.thrown) {
                ta = tc_resolve(ctx, a->as.func.thrown);
                if (ta->kind != TC_TY_PRIM || ta->as.prim != TC_PRIM_NEVER) tha = 2;
            } else if (a->as.func.is_throws) tha = 1;
            if (b->as.func.is_throws && b->as.func.thrown) {
                tb = tc_resolve(ctx, b->as.func.thrown);
                if (tb->kind != TC_TY_PRIM || tb->as.prim != TC_PRIM_NEVER) thb = 2;
            } else if (b->as.func.is_throws) thb = 1;
            if (tha != thb) return 0;
            if (tha == 2) {
                int eq = type_same_rec(ctx, ta, tb, depth + 1u);
                if (eq <= 0) return eq;
            }
            for (uint32_t i = 0; i < a->as.func.param_count; i++) {
                if (a->as.func.params[i].is_inout != b->as.func.params[i].is_inout) return 0;
                if (a->as.func.params[i].is_variadic != b->as.func.params[i].is_variadic) return 0;
                int eq = type_same_rec(ctx, a->as.func.params[i].type, b->as.func.params[i].type, depth + 1u);
                if (eq <= 0) return eq;
            }
            return type_same_rec(ctx, a->as.func.ret, b->as.func.ret, depth + 1u);
        }
        case TC_TY_NOMINAL: {
            if (a->as.nominal.sendable_keypath != b->as.nominal.sendable_keypath) return 0;
            if (a->as.nominal.type_arg_count != b->as.nominal.type_arg_count) return 0;
            if (!sv_eq(a->as.nominal.name, b->as.nominal.name)) return 0;
            if (a->as.nominal.type_arg_count > 0 &&
                !(a->as.nominal.type_def_idx == b->as.nominal.type_def_idx &&
                  a->as.nominal.type_def_idx < ctx->typedef_count)) {
                uint32_t oa = 0, ob = 0, ga = 0, gb = 0;
                if (a->as.nominal.type_def_idx < ctx->typedef_count) {
                    oa = ctx->typedefs[a->as.nominal.type_def_idx].outer_name_len;
                    ga = ctx->typedefs[a->as.nominal.type_def_idx].outer_gens;
                }
                if (b->as.nominal.type_def_idx < ctx->typedef_count) {
                    ob = ctx->typedefs[b->as.nominal.type_def_idx].outer_name_len;
                    gb = ctx->typedefs[b->as.nominal.type_def_idx].outer_gens;
                }
                if (oa != ob || (oa && ga != gb)) return -1;
            }
            for (uint32_t i = 0; i < a->as.nominal.type_arg_count; i++) {
                int eq = type_same_rec(ctx, a->as.nominal.type_args[i], b->as.nominal.type_args[i], depth + 1u);
                if (eq <= 0) return eq;
            }
            return 1;
        }
    }
    return -1;
}

bool tc_type_same(TcContext *ctx, TcType *a, TcType *b) {
    if (a == b) return true;
    int eq = type_same_rec(ctx, a, b, 0);
    if (eq == 0) return false;
    if (eq < 0) {
        char x[256], y[256];
        tc_format_type(ctx, a, x, sizeof(x));
        tc_format_type(ctx, b, y, sizeof(y));
        if (strcmp(x, y) != 0) return false;
    }
    return !ctx->opts.image || same_declarations(ctx, a, b, 0);
}

/* Whether every call that a accepts would be accepted by b too: hand b the
 * parameters of a, whose own generic parameters stay fixed. */
static bool as_specialized(TcContext *ctx, const TcSpecCand *a, const TcSpecCand *b, uint32_t count, int32_t *total) {
    uint32_t mark = tc_trail_mark(ctx), vars = ctx->tvar_count, gens = tc_push_gen_params(ctx, a->owner_gen_params, a->owner_gen_param_count);
    tc_push_gen_params(ctx, a->gen_params, a->gen_param_count);
    TcSubst fixed = {0}, open = {0};
    fixed.self_type = a->self_type;
    open.self_type = b->self_type;
    for (uint32_t i = 0; i < a->owner_gen_param_count && i < a->owner_type_arg_count; ++i)
        tc_subst_add(&fixed, a->owner_gen_params[i].id, a->owner_type_args[i]);
    for (uint32_t i = 0; i < b->owner_gen_param_count && i < b->owner_type_arg_count; ++i)
        tc_subst_add(&open, b->owner_gen_params[i].id, b->owner_type_args[i]);
    for (uint32_t i = 0; i < b->gen_param_count; ++i)
        tc_subst_add(&open, b->gen_params[i].id, tc_mk_tvar(ctx, TC_LIT_NONE, false));
    bool fits = true;
    for (uint32_t i = 0; i < count && fits; ++i) {
        TcType *from = tc_subst(ctx, a->params[a->mapping[i]].type, &fixed, 0);
        TcType *to = tc_subst(ctx, b->params[b->mapping[i]].type, &open, 0);
        fits = tc_assignable(ctx, from, to, total);
    }
    TcSpecCand probe = {0};
    for (uint32_t i = 0; i < b->gen_param_count && fits; ++i) {
        TcType *t = tc_resolve(ctx, tc_subst_lookup(&open, b->gen_params[i].id));
        if (b->gen_params[i].constraint && t->kind != TC_TY_VAR)
            fits = satisfies_bound(ctx, &probe, t, b->gen_params[i].constraint, false);
    }
    tc_pop_gen_params(ctx, gens);
    tc_trail_rollback(ctx, mark);
    tc_drop_tvars(ctx, vars);
    return fits;
}

static bool same_demand(TcContext *ctx, const TcRequirement *a, const TcRequirement *b) {
    return (tc_type_same(ctx, a->lhs, b->lhs) && tc_type_same(ctx, a->equal, b->equal)) ||
           (tc_type_same(ctx, a->lhs, b->equal) && tc_type_same(ctx, a->equal, b->lhs));
}

/* Whether what `a` demands of its owner includes everything that `b` demands of the same owner. */
static bool demands_all(TcContext *ctx, const TcSpecCand *a, const TcSpecCand *b) {
    for (uint32_t i = 0; i < b->demand_count; ++i) {
        const TcRequirement *want = &b->demands[i];
        const AstType *parts[16];
        uint32_t n = want->bound ? tc_bound_parts(ctx, want->bound, parts, 0, 16u) : 1u;
        for (uint32_t p = 0; p < n; ++p) {
            bool met = false;
            for (uint32_t k = 0; k < a->demand_count && !met; ++k) {
                const TcRequirement *have = &a->demands[k];
                if (want->equal) {
                    met = have->equal && same_demand(ctx, have, want);
                } else if (tc_type_same(ctx, have->lhs, want->lhs)) {
                    if (want->super) met = have->super && tc_type_same(ctx, have->super, want->super);
                    else if (parts[p]->kind != TYPE_NAMED) met = false;
                    else if (have->bound) met = tc_entails_bound(ctx, have->bound, parts[p]->as.named.name.name);
                    else if (have->equal && have->equal->kind != TC_TY_GEN_PARAM)
                        met = tc_check_type_conforms(ctx, have->equal, parts[p]->as.named.name.name, 0);
                }
            }
            if (!met) return false;
        }
    }
    return true;
}

/* Of two members of one type, the one in the extension with the stricter where clause. */
static int compare_owner_demands(TcContext *ctx, const TcSpecCand *a, const TcSpecCand *b) {
    if (ctx->opts.image || !a->is_member || !b->is_member || a->default_protocol != b->default_protocol ||
        (a->owner_type_idx != b->owner_type_idx && !a->default_protocol) || a->gen_param_count || b->gen_param_count) return 0;
    bool x = demands_all(ctx, a, b), y = demands_all(ctx, b, a);
    return x == y ? 0 : x ? -1 : 1;
}

static bool takes_any_number(const TcSpecCand *c) {
    for (uint32_t i = 0; i < c->param_count; ++i) if (c->params[i].is_variadic) return true;
    return false;
}

/* Whether an overload is preferred whatever the table leaves out about the other. */
static bool surer(const TcSpecCand *a, const TcSpecCand *b) {
    return (a->needs_default <= b->needs_default && a->is_disfavored <= b->is_disfavored) &&
           (a->needs_default != b->needs_default || a->is_disfavored != b->is_disfavored);
}

/* Negative when a is the better of two overloads that both accept the
 * arguments, zero when neither is. */
static int compare_accepted(TcContext *ctx, const TcSpecCand *a, const TcSpecCand *b, uint32_t count) {
    /* `await` selects an async overload over a synchronous one, and its
     * absence the other, before anything else is compared. */
    if (a->is_async != b->is_async) return a->is_async == ctx->in_await ? -1 : 1;
    /* A trailing closure that fits only when it is matched from the front loses before conversions are counted. */
    if (a->second_choice != b->second_choice) return a->second_choice ? 1 : -1;
    if (a->unproven != b->unproven) return a->unproven ? 1 : -1;
    if (a->open_constructor != b->open_constructor && a->constructs && b->constructs && a->owner_type_idx == b->owner_type_idx)
        return a->open_constructor ? 1 : -1;
    /* What the author disfavors loses before conversions are counted. */
    const uint32_t x_wish = tc_disfavor(ctx, a), y_wish = tc_disfavor(ctx, b);
    if (x_wish != y_wish && a->needs_default == b->needs_default) return x_wish < y_wish ? -1 : 1;
    /* An overload that has every argument is surer than one that would need an unseen default. */
    if (a->needs_default != b->needs_default && a->is_disfavored == b->is_disfavored) return a->needs_default ? 1 : -1;
    if (a->cost != b->cost) return a->cost < b->cost ? -1 : 1;
    if (a->missing != b->missing) return a->missing < b->missing ? -1 : 1;
    /* A declaration in this module shadows one in a library. */
    if (a->is_from_sdk != b->is_from_sdk) return a->is_from_sdk ? 1 : -1;
    /* Prefer a non-pack overload over a parameter-pack overload when both fit. */
    if ((a->packs != NULL) != (b->packs != NULL)) return a->packs ? 1 : -1;
    /* The rules below are for declarations that the tables describe in part. */
    if (ctx->opts.image && a->is_member == b->is_member) {
        int ranked = tc_compare_declarations(ctx, a, b);
        if (ranked) return ranked;
        if ((a->ref.origin == TC_ORIGIN_SOURCE) != (b->ref.origin == TC_ORIGIN_SOURCE))
            return a->ref.origin == TC_ORIGIN_SOURCE ? -1 : 1;
        if ((a->ref.origin == TC_ORIGIN_IMAGE) != (b->ref.origin == TC_ORIGIN_IMAGE))
            return a->ref.origin == TC_ORIGIN_IMAGE ? 1 : -1;
        if (a->proto_defaults != b->proto_defaults)
            return a->proto_defaults < b->proto_defaults ? -1 : 1;
        if (a->default_protocol != b->default_protocol && (!a->default_protocol || !b->default_protocol))
            return a->default_protocol ? 1 : -1;
        if (a->is_generic != b->is_generic)
            return a->is_generic ? 1 : -1;
        if (a->omitted == b->omitted && a->inner_omitted != b->inner_omitted)
            return a->inner_omitted < b->inner_omitted ? -1 : 1;
        return 0;
    }
    if (a->default_protocol != b->default_protocol) {
        /* Prefer a direct implementation, then a more refined
         * protocol. Unrelated defaults remain ambiguous. */
        if (!a->default_protocol || !b->default_protocol) return a->default_protocol ? 1 : -1;
        uint32_t x = a->default_protocol - 1u, y = b->default_protocol - 1u;
        if (tc_nominal_is_subtype_of(ctx, x, ctx->typedefs[y].name, 0)) return -1;
        return tc_nominal_is_subtype_of(ctx, y, ctx->typedefs[x].name, 0) ? 1 : 0;
    }
    if (a->requirement_of != b->requirement_of && a->requirement_of && b->requirement_of) {
        /* A refining protocol may state an inherited requirement again. */
        uint32_t x = a->requirement_of - 1u, y = b->requirement_of - 1u;
        if (tc_nominal_is_subtype_of(ctx, x, ctx->typedefs[y].name, 0)) return -1;
        if (tc_nominal_is_subtype_of(ctx, y, ctx->typedefs[x].name, 0)) return 1;
    }
    if (a->is_member != b->is_member) return a->is_member ? -1 : 1;
    if (count) {
        bool silent = ctx->silent, failed = ctx->spec_had_error;
        int32_t cost = ctx->spec_cost;
        ctx->silent = true;
        int32_t there = 0, back = 0;
        bool x = as_specialized(ctx, a, b, count, &there), y = as_specialized(ctx, b, a, count, &back);
        ctx->silent = silent;
        ctx->spec_had_error = failed;
        ctx->spec_cost = cost;
        if (x != y) return x ? -1 : 1;
        /* T? is taken by T as it is, but T by T? only after a conversion. */
        if (x && there != back) return there < back ? -1 : 1;
    }
    int demands = compare_owner_demands(ctx, a, b);
    if (demands) return demands;
    if (a->is_generic != b->is_generic) return a->is_generic ? 1 : -1;
    if (a->constrained != b->constrained && a->default_protocol == b->default_protocol) return a->constrained ? -1 : 1;
    bool x = takes_any_number(a), y = takes_any_number(b);
    if (x != y) return x ? 1 : -1;
    if (a->omitted != b->omitted) return a->omitted < b->omitted ? -1 : 1;
    if ((a->ref.origin == TC_ORIGIN_IMAGE) != (b->ref.origin == TC_ORIGIN_IMAGE))
        return a->ref.origin == TC_ORIGIN_IMAGE ? 1 : -1;
    if (a->proto_defaults != b->proto_defaults)
        return a->proto_defaults < b->proto_defaults ? -1 : 1;
    /* Prefer an overload whose inner calls skip fewer default arguments. */
    if (a->omitted == b->omitted && a->inner_omitted != b->inner_omitted)
        return a->inner_omitted < b->inner_omitted ? -1 : 1;
    return 0;
}

static bool same_protocol_requirement(TcContext *ctx, const TcSpecCand *a, const TcSpecCand *b) {
    if (!a->requirement_of || !b->requirement_of || a->default_protocol || b->default_protocol) return false;
    if (a->param_count != b->param_count || a->gen_param_count != b->gen_param_count ||
        a->ref.kind != b->ref.kind || a->is_mutating != b->is_mutating ||
        a->is_throws != b->is_throws || a->is_async != b->is_async) return false;
    if (a->declaration && b->declaration &&
        ((a->declaration->mods & MOD_STATIC) != 0) != ((b->declaration->mods & MOD_STATIC) != 0)) return false;
    for (uint32_t i = 0; i < a->param_count; ++i) {
        if (!sv_eq(a->params[i].label, b->params[i].label) ||
            a->params[i].is_inout != b->params[i].is_inout ||
            a->params[i].is_variadic != b->params[i].is_variadic ||
            !tc_type_same(ctx, a->params[i].type, b->params[i].type)) return false;
    }
    if (!a->ret_type || !b->ret_type || !tc_type_same(ctx, a->ret_type, b->ret_type)) return false;
    return true;
}

static int compare_candidates(TcContext *ctx, const TcSpecCand *a, const TcSpecCand *b, uint32_t count) {
    const bool comparing = ctx->comparing;
    ctx->comparing = true;
    int order = tc_compare_presence(a, b);
    if (!order) order = compare_accepted(ctx, a, b, count);
    ctx->comparing = comparing;
    return order;
}

/* The result all candidates promise, when no argument can change it. It is
 * known even when the arguments could not be matched. */
static TcType *declared_result(TcContext *ctx, const TcSpecCand *cands, uint32_t count) {
    TcType *result = NULL;
    for (uint32_t i = 0; i < count; ++i) {
        const TcSpecCand *c = &cands[i];
        if (c->gen_param_count) return NULL;
        /* None of the initializers fitted, so a header declares it and it may fail. */
        if ((c->is_init && c->is_objc) || c->headers_add_more) return NULL;
        /* With another name for a parameter in Swift it could still be the async one. */
        if (returns_by_handler(ctx, c, NULL, 0)) return NULL;
        TcSubst sub = {0};
        sub.self_type = c->self_type;
        for (uint32_t g = 0; g < c->owner_gen_param_count && g < c->owner_type_arg_count; ++g)
            tc_subst_add(&sub, c->owner_gen_params[g].id, c->owner_type_args[g]);
        TcType *t = c->ret_type ? c->ret_type : tc_mk_void(ctx);
        if (c->is_init && c->self_type)
            t = tc_init_result(ctx, c->self_type, c->is_failable_init, c->is_forced_init);
        t = tc_subst(ctx, t, &sub, 0);
        if (tc_type_has_unknown(ctx, t, 0) || tc_type_has_variable(ctx, t, 0) ||
            (result && !tc_type_same(ctx, result, t))) return NULL;
        result = t;
    }
    return result;
}

/* The result of a call whose signature is known only in outline. */
static TcType *outline_result(TcContext *ctx, const TcSpecCand *cands, uint32_t count) {
    TcType *declared = tc_header_may_overload(ctx, cands, count, cands->debug_name ? cands->debug_name : "")
        ? NULL : declared_result(ctx, cands, count), *unknown = tc_mk_unknown(ctx);
    return declared ? declared : unknown;
}

/* Whether the arguments found their parameters before the trial failed. */
static bool matched_arguments(const TcSpecCand *c) {
    return !c->fail_reason || (strcmp(c->fail_reason, "arity") && strcmp(c->fail_reason, "label"));
}

static bool takes_void(TcContext *ctx, const TcSpecCand *c) {
    TcType *t = c->is_from_sdk && c->param_count ? tc_resolve(ctx, c->params[0].type) : NULL;
    return t && ((t->kind == TC_TY_PRIM && t->as.prim == TC_PRIM_VOID) ||
                 (t->kind == TC_TY_TUPLE && !t->as.tuple.count));
}

/* Whether the declaration demands more than its trial has checked. */
static bool open_requirements(const TcSpecCand *c) {
    return c->not_known || c->rules_open;
}

/* No overload can be named. The arguments are still checked by themselves. */
static TcType *unresolved_call(TcContext *ctx, const AstCallArg *args, uint32_t arg_count,
                               const AstTrailingClosure *trailers, uint32_t trailer_count) {
    for (uint32_t i = 0; i < arg_count; ++i) tc_check_loose(ctx, args[i].value);
    for (uint32_t i = 0; i < trailer_count; ++i) tc_check_loose(ctx, trailers[i].closure);
    if (!ctx->silent && ctx->current_expr) tc_ensure_expr_slot(ctx, ctx->current_expr)->call = NULL;
    return tc_mk_unknown(ctx);
}

/* Whether some argument has no type of its own that is known. In a trial it took the type
 * of the parameter instead, so it fitted every overload. */
static bool vague_argument(TcContext *ctx, const AstCallArg *args, uint32_t count) {
    bool silent = ctx->silent, failed = ctx->spec_had_error, vague = false;
    int32_t cost = ctx->spec_cost;
    uint32_t mark = tc_trail_mark(ctx);
    ctx->silent = true;
    for (uint32_t i = 0; i < count && !vague; ++i) {
        if (!args[i].value || args[i].value->kind == EXPR_CLOSURE || tc_awaits_context(args[i].value, 0)) continue;
        TcType *t = tc_resolve(ctx, tc_check_expr(ctx, args[i].value, NULL, false));
        vague = tc_type_has_unknown(ctx, t, 0) || tc_is_c_typedef(ctx, t) ||
                (t->kind == TC_TY_VAR && ctx->tvars[t->as.var.id].lit_kind == TC_LIT_NONE);
    }
    tc_trail_rollback(ctx, mark);
    ctx->silent = silent;
    ctx->spec_had_error = failed;
    ctx->spec_cost = cost;
    return vague;
}

/* Whether a declaration that is not known in full can be the one meant. All that it demands must hold, so
 * an argument that a parameter of a known type cannot take settles it, whatever the rest demands. */
static bool may_be_meant(TcContext *ctx, const TcSpecCand *cand, const AstCallArg *args, uint32_t arg_count,
                         const AstTrailingClosure *trailers, uint32_t trailer_count, TcType *expected) {
    if (!cand->declaration) return true;
    TcSpecCand trial = *cand;
    if (tc_match_and_check_candidate(ctx, &trial, args, arg_count, trailers, trailer_count, expected)) return true;
    return matched_arguments(&trial) && (trial.saw_unknown || trial.accepted == arg_count + trailer_count);
}

/* T(x) makes a T where it can. T.init(x) has no such preference without a context. */
static bool names_no_init(const TcContext *ctx, const char *callee_name) {
    const AstExpr *call = ctx->current_expr;
    if (!call || call->kind != EXPR_CALL) return strcmp(callee_name, "init") && strcmp(callee_name, ".init");
    const AstExpr *callee = call->as.call.callee;
    if (callee->kind == EXPR_MEMBER) return !sv_eq_cstr(callee->as.member.member.name, "init");
    return callee->kind != EXPR_IMPLICIT_MEMBER || !sv_eq_cstr(callee->as.ident.name, "init");
}

/* Result-to-Any/Any? boxing cost is charged by the caller's tc_assignable
 * (fits_elements or outer try_candidate); don't also carry it out of resolve_overload. */
static int32_t ret_any_cost(TcContext *ctx, TcType *ret, TcType *expected) {
    if (!ctx->opts.image || !ret || !expected) return 0;
    TcType *re = tc_unwrap_alias(ctx, tc_resolve(ctx, expected));
    while (re->kind == TC_TY_OPTIONAL) re = tc_unwrap_alias(ctx, tc_resolve(ctx, re->as.inner));
    TcType *r = tc_resolve(ctx, ret);
    if (re->kind != TC_TY_ANY || r->kind == TC_TY_ANY || r->kind == TC_TY_ERROR || r->kind == TC_TY_VAR) return 0;
    uint32_t mark = tc_trail_mark(ctx);
    int32_t c = 0;
    if (!tc_assignable(ctx, r, expected, &c)) c = 0;
    tc_trail_rollback(ctx, mark);
    return c;
}

/* An enclosing overload compares the same argument costs whether a nested
 * call has a unique candidate or needs a full overload search. */
static void record_call_cost(TcContext *ctx, const TcSpecCand *best, TcType *expected_ret) {
    int32_t rc = ret_any_cost(ctx, best->inst_ret, expected_ret);
    ctx->spec_cost += best->cost > rc ? best->cost - rc : 0;
    ctx->spec_omitted += best->omitted + best->inner_omitted;
    ctx->proto_defaults += best->proto_defaults + (is_proto_default(ctx, best) ? 1u : 0u);
    ctx->spec_vague |= best->saw_unknown && best->gen_param_count && expected_ret;
}

static TcType *resolve_overload(TcContext *ctx, const char *callee_name,
                            TcSpecCand *cands, uint32_t cand_count,
                            const AstCallArg *args, uint32_t arg_count,
                            const AstTrailingClosure *trailers, uint32_t trailer_count,
                            TcType *expected_ret, SrcLoc loc, TcIndexSelection *index) {
    if (cand_count == 0) {
        /* The arguments are still checked when the callee is unknown. */
        uint32_t errors = ctx->error_count;
        for (uint32_t i = 0; i < arg_count; ++i)
            tc_check_loose(ctx, args[i].value);
        for (uint32_t i = 0; i < trailer_count; ++i) tc_check_loose(ctx, trailers[i].closure);
        if (tc_name_may_be_imported(ctx, sv_from_cstr(callee_name))) return tc_mk_unknown(ctx);
        if (ctx->error_count == errors)
            tc_diag_emit(ctx, TC_DIAG_ERROR, loc, "cannot find '%s' in scope", callee_name);
        return tc_mk_error(ctx);
    }

    TcTriedArgs tried = {0};
    for (uint32_t i = 0; i < cand_count; ++i) {
        if (!cands[i].not_known) continue;
        if (ctx->tried != &tried) try_arguments(ctx, &tried, args, arg_count);
        ctx->tried = &tried;
        if (may_be_meant(ctx, &cands[i], args, arg_count, trailers, trailer_count, expected_ret))
            return unresolved_call(ctx, args, arg_count, trailers, trailer_count);
    }

    /* Nested unambiguous calls already have an enclosing trial snapshot. */
    if (ctx->silent && cand_count > 1) {
        uint32_t only = TC_NO_INDEX, fitting = 0, *map = TC_SCRATCH_N(ctx, uint32_t, arg_count + trailer_count + 1u);
        for (uint32_t i = 0; i < cand_count && fitting < 2; ++i) {
            TcScan scan = cands[i].scan;
            choose_scan(ctx, &cands[i], args, arg_count, trailers, trailer_count, expected_ret, true);
            if (map_arguments(ctx, &cands[i], map, args, arg_count, trailers, trailer_count, true)) only = i, ++fitting;
            cands[i].scan = scan;
        }
        if (fitting == 1 && !approximate_signature(ctx, &cands[only])) {
            cands += only;
            cand_count = 1;
        }
    }
    if (ctx->silent && cand_count == 1) {
        const bool had_error = ctx->spec_had_error;
        uint32_t before = tc_trail_mark(ctx);
        ctx->spec_had_error = false;
        if (solve_candidate(ctx, cands, args, arg_count, trailers, trailer_count, expected_ret, index)) {
            ctx->spec_had_error = had_error;
            record_call_cost(ctx, cands, expected_ret);
            return open_requirements(&cands[0]) ? tc_mk_unknown(ctx) : cands[0].inst_ret;
        }
        if (!ctx->spec_had_error && (approximate_signature(ctx, &cands[0]) || cands[0].beyond_table)) {
            /* What did not fit must not decide the type that is asked for. */
            tc_trail_rollback(ctx, before);
            ctx->spec_had_error = had_error;
            return outline_result(ctx, cands, 1);
        }
        ctx->spec_had_error = true;
        return tc_mk_error(ctx);
    }
    uint32_t best_idx = TC_NO_INDEX;
    int32_t best_cost = INT32_MAX;
    uint32_t ties = 0;
    uint32_t feasible = 0;
    uint32_t total = arg_count + trailer_count;

    if (ctx->tried != &tried) try_arguments(ctx, &tried, args, arg_count);
    ctx->tried = &tried;
    const TcType *context = expected_ret ? tc_resolve(ctx, expected_ret) : NULL;
    bool wanted = context && context->kind != TC_TY_VAR && context->kind != TC_TY_ERROR;
    bool want_void = (wanted && context->kind == TC_TY_PRIM && context->as.prim == TC_PRIM_VOID) ||
                     (!expected_ret && ctx->in_void_single_expr);
    bool constructs = cands[0].is_init && names_no_init(ctx, callee_name);
    tc_mark_newer(ctx, cands, cand_count, loc);
    const bool explain = ctx->explain;
    for (uint32_t i = 0; i < cand_count; i++) {
        cands[i].is_ranked = ctx->opts.image != NULL;
        cands[i].constructs = constructs;
        if (tc_match_and_check_candidate(ctx, &cands[i], args, arg_count, trailers, trailer_count,
                                         expected_ret)) {
            /* Only a call with no viable overload prints a trial failure.
             * The selected overload still gets a reporting replay. */
            ctx->explain = false;
            feasible++;
            cands[i].fits = true;
            cands[i].is_wanted = wanted || constructs;
            if (want_void && cands[i].inst_ret) {
                TcType *ri = tc_resolve(ctx, cands[i].inst_ret);
                if (!(ri->kind == TC_TY_PRIM && (ri->as.prim == TC_PRIM_VOID || ri->as.prim == TC_PRIM_NEVER)))
                    cands[i].cost += 1;
            }
        }
    }
    ctx->explain = explain;
    /* f([1], ["a"]) with `where A.Element == B.Element`: stock makes both lists of Any, and may prefer that overload. */
    for (uint32_t i = 0; feasible && i < cand_count; ++i)
        if (!cands[i].fits && cands[i].lists_clash) return unresolved_call(ctx, args, arg_count, trailers, trailer_count);
    if (feasible > 1) feasible = leave_out_useless(cands, cand_count, feasible);
    if (feasible > 1 && ctx->opts.image) {
        const uint32_t favored = tc_keep_favored(ctx, cands, cand_count, args, arg_count, trailer_count, index != NULL);
        if (favored) feasible = favored;
    }
    for (uint32_t i = 0; i < cand_count; ++i)
        if (cands[i].fits && (best_idx == TC_NO_INDEX || compare_candidates(ctx, &cands[i], &cands[best_idx], total) < 0))
            best_idx = i;
    if (feasible) {
        if (open_requirements(&cands[best_idx]))
            return unresolved_call(ctx, args, arg_count, trailers, trailer_count);
        best_cost = cands[best_idx].cost;
        ctx->rank_unknown = false;
        for (uint32_t i = 0; i < cand_count; ++i) {
            const TcSpecCand *c = &cands[i], *b = &cands[best_idx];
            if (i == best_idx || (c->fits && compare_candidates(ctx, b, c, total) >= 0 &&
                /* The library tables list some overloads twice. */
                !(b->is_from_sdk && c->is_from_sdk && b->param_count == c->param_count) &&
                !same_protocol_requirement(ctx, b, c))) {
                if (open_requirements(c)) return unresolved_call(ctx, args, arg_count, trailers, trailer_count);
                ++ties;
            }
        }
        if (ctx->rank_unknown) return unresolved_call(ctx, args, arg_count, trailers, trailer_count);
    }

    if (feasible == 0 && tc_header_may_overload(ctx, cands, cand_count, callee_name)) {
        for (uint32_t i = 0; i < arg_count; ++i) tc_check_loose(ctx, args[i].value);
        for (uint32_t i = 0; i < trailer_count; ++i) tc_check_loose(ctx, trailers[i].closure);
        return tc_mk_unknown(ctx);
    }
    if (feasible == 0) {
        /* Check the closest candidate again with reporting enabled. An
         * error inside an argument is the cause and replaces any message
         * about the call as a whole. */
        bool approximate = false;
        uint32_t closest = 0;
        for (uint32_t i = 0; i < cand_count; ++i) {
            /* Labels and the number of parameters are exact in the image: who fails by them is out, whatever its types are. */
            const bool out = ctx->opts.image && !matched_arguments(&cands[i]);
            if (!out && (approximate_signature(ctx, &cands[i]) || cands[i].beyond_table)) approximate = true;
            bool near = matched_arguments(&cands[i]), nearest = matched_arguments(&cands[closest]);
            if (takes_void(ctx, &cands[closest]) && !takes_void(ctx, &cands[i])) closest = i;
            else if (near != nearest ? near : cands[i].accepted > cands[closest].accepted) closest = i;
        }
        if (!ctx->silent && arg_count + trailer_count) {
            uint32_t errors = ctx->error_count, first = ctx->deferred_count;
            TcSpecCand *c = &cands[closest];
            const char *why = c->fail_reason, *detail = c->fail_detail;
            int32_t cost = ctx->spec_cost;
            bool muted = ctx->muted;
            c->fail_reason = c->fail_detail = NULL;
            c->keep_going = true;
            /* A result that does not fit says nothing about the arguments. */
            bool result_fits = !why || strcmp(why, "ret_mismatch");
            /* Nor may a signature known in outline decide a type that is still open. */
            if (approximate && expected_ret && tc_resolve(ctx, expected_ret)->kind == TC_TY_VAR) expected_ret = NULL;
            bool solved = solve_candidate(ctx, c, args, arg_count, trailers, trailer_count,
                                          result_fits ? expected_ret : NULL, index);
            /* An argument whose own problem is not known to be an error
             * makes the trial fail, but not the call. */
            if (solved && result_fits && ctx->error_count == errors) {
                c->keep_going = false;
                ctx->spec_cost = cost;
                return c->inst_ret;
            }
            bool vague = c->saw_unknown;
            c->keep_going = false;
            /* No later use can settle a literal of this call. */
            ctx->muted = true;
            tc_finish_literals(ctx, first);
            ctx->muted = muted;
            ctx->spec_cost = cost;
            /* Of a call that is an argument only the second check knows its own type. */
            if (!why || !c->fail_reason || !c->fail_detail || strcmp(c->fail_reason, why)) {
                c->fail_reason = why;
                c->fail_detail = detail;
            }
            /* The trial may have recorded a call that is now rejected. */
            if (ctx->current_expr) tc_ensure_expr_slot(ctx, ctx->current_expr)->call = NULL;
            if (ctx->error_count != errors) return tc_mk_error(ctx);
            if (vague && result_fits) return outline_result(ctx, cands, cand_count);
        }
        if (approximate) return outline_result(ctx, cands, cand_count);
        /* Prefer diagnostic from a candidate with type_mismatch/label over arity */
        const char *best_msg = NULL;
        int best_pri = -1;
        for (uint32_t i = 0; i < cand_count; i++) {
            if (!cands[i].fail_detail) continue;
            int pri = 0;
            /* An operator for () explains nothing about other operands. */
            if (cand_count > 1 && i != closest && takes_void(ctx, &cands[i])) continue;
            if (cands[i].fail_reason && strcmp(cands[i].fail_reason, "type_mismatch") == 0) pri = 3;
            else if (cands[i].fail_reason && strcmp(cands[i].fail_reason, "label") == 0) pri = 2;
            else if (cands[i].fail_reason && strcmp(cands[i].fail_reason, "ret_mismatch") == 0) pri = 2;
            else pri = 1;
            pri = pri * 2 + (i == closest);
            if (pri > best_pri) {
                best_pri = pri;
                best_msg = cands[i].fail_detail;
            }
        }
        if (cands[closest].failed_at.line) loc = cands[closest].failed_at;
        if (cand_count == 1 && best_msg) {
            tc_diag_emit(ctx, TC_DIAG_ERROR, loc, "%s", best_msg);
        } else if (best_msg) {
            tc_diag_emit(ctx, TC_DIAG_ERROR, loc, "no matching overload for '%s': %s", callee_name, best_msg);
        } else {
            tc_diag_emit(ctx, TC_DIAG_ERROR, loc, "no exact matches in call to '%s'", callee_name);
        }
        return tc_mk_error(ctx);
    }

    /* The table does not say which of two overloads can leave out a parameter. */
    bool undecided = false, other_type = false, doubtful = cands[best_idx].guessed || cands[best_idx].is_disfavored;
    for (uint32_t i = 0; doubtful && i < cand_count; ++i) {
        if (i == best_idx || !cands[i].fits || !cands[i].guessed || surer(&cands[best_idx], &cands[i])) continue;
        undecided = true;
        other_type |= !cands[best_idx].guessed && !tc_type_same(ctx, cands[best_idx].ret_type, cands[i].ret_type);
    }
    bool vague = feasible > 1 && (cands[best_idx].saw_unknown || (ties > 1 && vague_argument(ctx, args, arg_count)));
    /* Nor does an overload with a parameter of unknown type tie for certain. */
    for (uint32_t i = 0; ties > 1 && i < cand_count; ++i)
        vague |= cands[i].fits && cands[i].saw_unknown && cands[i].cost == best_cost;
    /* The table leaves out the bounds of S in init?(S), so an initializer beside it could be
     * meant that gives no optional. */
    bool either = false;
    if (cands[best_idx].is_init && cands[best_idx].gen_param_count && approximate_signature(ctx, &cands[best_idx]))
        for (uint32_t i = 0; i < cand_count; ++i)
            if (cands[i].fits && cands[i].is_failable_init != cands[best_idx].is_failable_init)
                either = true;
    vague |= either;
    if ((ties > 1 && undecided) || vague) {
        /* Any of the tied overloads could be the intended one. */
        TcType *ret = NULL;
        bool same = true;
        for (uint32_t i = 0; i < cand_count; ++i) {
            if (!cands[i].fits || (!vague && cands[i].cost != best_cost)) continue;
            TcType *t = cands[i].ret_type;
            if (ret && (!t || !tc_type_same(ctx, ret, t))) same = false;
            if (cands[i].is_failable_init != cands[best_idx].is_failable_init) same = false;
            ret = t;
        }
        bool guessing = ctx->guessing;
        ctx->guessing = true;
        (void)solve_candidate(ctx, &cands[best_idx], args, arg_count, trailers, trailer_count,
                              expected_ret, index);
        ctx->guessing = guessing;
        if (undecided && !ctx->silent && ctx->current_expr) keep_family(ctx, cands, cand_count, best_idx);
        ctx->spec_cost += best_cost;
        return same && cands[best_idx].inst_ret ? cands[best_idx].inst_ret : tc_mk_unknown(ctx);
    }
    if (ties > 1 && cand_count > 1 && approximate_signature(ctx, &cands[best_idx])) ties = 1;
    if (ties > 1 && cand_count > 1) {
        bool muted = ctx->muted;
        ctx->muted = true;
        if (!ctx->silent) {
            (void)solve_candidate(ctx, &cands[best_idx], args, arg_count, trailers, trailer_count, expected_ret, index);
            if (ctx->current_expr) tc_ensure_expr_slot(ctx, ctx->current_expr)->call = NULL;
        }
        ctx->muted = muted;
        tc_diag_emit(ctx, TC_DIAG_ERROR, loc, "ambiguous use of '%s'", callee_name);
        return tc_mk_error(ctx);
    }

    if (cand_count > 1) ctx->overload_resolutions++;
    TcSpecCand *best = &cands[best_idx];
    /* pow(Double, Double) is declared by a header only, and fits better than what is listed. */
    if ((best->cost > 0 || best->saw_unknown) && tc_header_may_overload(ctx, cands, cand_count, callee_name)) {
        (void)solve_candidate(ctx, best, args, arg_count, trailers, trailer_count, expected_ret, index);
        if (!ctx->silent && ctx->current_expr) tc_ensure_expr_slot(ctx, ctx->current_expr)->call = NULL;
        return tc_mk_unknown(ctx);
    }
    if (solve_candidate(ctx, best, args, arg_count, trailers, trailer_count, expected_ret, index)) {
        record_call_cost(ctx, best, expected_ret);
        if (undecided && !ctx->silent && ctx->current_expr) keep_family(ctx, cands, cand_count, best_idx);
        if (other_type) return tc_mk_unknown(ctx);
        return best->inst_ret;
    }
    tc_diag_emit(ctx, TC_DIAG_ERROR, loc, "%s", best->fail_detail ? best->fail_detail :
                 "could not apply selected overload");
    return tc_mk_error(ctx);
}

TcType *tc_resolve_overload(TcContext *ctx, const char *callee_name,
                            TcSpecCand *cands, uint32_t cand_count,
                            const AstCallArg *args, uint32_t arg_count,
                            const AstTrailingClosure *trailers, uint32_t trailer_count,
                            TcType *expected_ret, SrcLoc loc, TcIndexSelection *index) {
    /* The closures behind a[0] { ... } find their parameters like those behind a(0). */
    uint32_t behind = 0;
    while (!trailer_count && behind < arg_count && args[arg_count - behind - 1u].value &&
           args[arg_count - behind - 1u].value->kind == EXPR_CLOSURE &&
           args[arg_count - behind - 1u].value->as.closure.trails_subscript) ++behind;
    if (behind) {
        AstTrailingClosure *closures = ARENA_ALLOC_N(&ctx->arena, AstTrailingClosure, behind);
        arg_count -= behind;
        for (uint32_t i = 0; i < behind; ++i) closures[i] = (AstTrailingClosure){args[arg_count + i].label, args[arg_count + i].value};
        trailers = closures;
        trailer_count = behind;
    }
    const TcTriedArgs *outer = ctx->tried;
    bool explain = ctx->explain;
    ctx->explain = !ctx->silent;
    TcType *result = resolve_overload(ctx, callee_name, cands, cand_count, args, arg_count, trailers,
                                      trailer_count, expected_ret, loc, index);
    ctx->tried = outer;
    ctx->explain = explain;
    return result;
}

TcType *tc_resolve_overload_call(TcContext *ctx, const char *callee_name,
                                 TcSpecCand *cands, uint32_t cand_count,
                                 const AstCallArg *args, uint32_t arg_count,
                                 const AstTrailingClosure *trailers, uint32_t trailer_count,
                                 TcType *expected_ret, SrcLoc loc) {
    return tc_resolve_overload(ctx, callee_name, cands, cand_count, args, arg_count,
                               trailers, trailer_count, expected_ret, loc, NULL);
}

TcSpecCand tc_member_to_cand(TcContext *ctx, const TcMemberDef *m, TcType *receiver_ty,
                             uint32_t owner_td_idx, const char *name_cstr) {
    TcSpecCand c;
    memset(&c, 0, sizeof(c));
    c.debug_name = name_cstr;
    c.params = m->params;
    c.declaration = m->ast_decl;
    c.extension_where = m->extension_where;
    c.conformance_where = m->conformance_where;
    if (m->ast_decl && !m->image_id && !m->is_from_sdk && !m->is_from_rmod)
        c.ext_file = m->file + 1u;
    if (m->is_protocol_default) c.default_protocol = m->owner_type_idx + 1u;
    else if (m->owner_type_idx < ctx->typedef_count && ctx->typedefs[m->owner_type_idx].kind == TC_NOM_PROTOCOL)
        c.requirement_of = m->owner_type_idx + 1u;
    c.declared_in = m->owner_type_idx + 1u;
    c.image_id = m->image_id;
    c.param_count = m->param_count;
    c.ret_type = m->ret_type ? m->ret_type : m->type;
    c.gen_params = m->gen_params;
    c.gen_param_count = m->gen_param_count;
    c.is_generic = (m->gen_param_count > 0);
    c.is_disfavored = m->is_disfavored || states_disfavored(m->ast_decl);
    c.from_pack = m->from_pack;
    c.is_mutating = m->is_mutating;
    c.is_throws = m->is_throws;
    c.is_async = m->is_async;
    c.is_rethrows = m->is_rethrows || (m->ast_decl && (m->ast_decl->mods & MOD_RETHROWS));
    c.thrown = m->thrown;
    c.is_from_sdk = m->is_from_sdk;
    c.is_objc = m->is_objc;
    c.unproven = m->unproven;
    c.not_known = m->not_known;
    c.rules = m->rules;
    c.is_enum_case = (m->kind == TC_MEM_CASE);
    c.is_member = true;
    c.ref = tc_member_ref(ctx, m);
    c.is_init = (m->kind == TC_MEM_INIT);
    c.is_failable_init = m->is_failable_init;
    c.is_forced_init = m->is_forced_init;
    /* A method of a generic superclass is generic over the parameters of
     * that class. Open a bare subclass before projecting onto its superclass:
     * the inherited arguments can contain parameters of the subclass. */
    if (receiver_ty && (m->is_static || c.is_init) && owner_td_idx < ctx->typedef_count &&
        owner_td_idx != m->owner_type_idx && ctx->typedefs[owner_td_idx].kind == TC_NOM_CLASS &&
        m->owner_type_idx < ctx->typedef_count && ctx->typedefs[m->owner_type_idx].kind == TC_NOM_CLASS)
        receiver_ty = tc_open_owner(ctx, receiver_ty, owner_td_idx);
    TcType *inherited = tc_declaring_class(ctx, receiver_ty, m);
    if (inherited) owner_td_idx = m->owner_type_idx;
    c.owner_type_idx = owner_td_idx;
    if (owner_td_idx != TC_NO_INDEX && owner_td_idx < ctx->typedef_count) {
        /* A subclass inherits initializers that only the header knows. */
        if (c.is_init && ctx->typedefs[owner_td_idx].ast_decl && !ctx->typedefs[owner_td_idx].has_designated_init &&
            tc_unread_superclass(ctx, owner_td_idx)) c.is_objc = true;
        TcTypeDef *td = &ctx->typedefs[owner_td_idx];
        /* The image holds what the headers declare. */
        if (!ctx->opts.image && c.is_init && td->open_inits) c.is_objc = true;
        c.headers_add_more = !ctx->opts.image && !c.is_init && m->is_from_sdk && !m->is_objc && td->is_from_sdk &&
                             td->sdk_v2_objc_idx != TC_NO_INDEX;
        c.is_value_owner = tc_is_value_type_def(td);
        c.owner_gen_params = td->gen_params;
        c.owner_gen_param_count = td->gen_param_count;
        if (receiver_ty) {
            c.self_type = receiver_ty;
            if (!inherited && receiver_ty->kind == TC_TY_NOMINAL && receiver_ty->as.nominal.type_def_idx == owner_td_idx &&
                td->kind != TC_NOM_TYPEALIAS && !receiver_ty->as.nominal.type_arg_count) return c;
            TcTypeArgs args;
            tc_receiver_args(ctx, inherited ? inherited : receiver_ty, owner_td_idx, &args);
            /* Opening the candidate must leave the receiver's arguments intact. */
            uint32_t nta = args.count;
            TcType **targs = nta ? ARENA_ALLOC_N(&ctx->arena, TcType *, nta) : NULL;
            if (nta) memcpy(targs, args.items, sizeof(*targs) * nta);
            td = &ctx->typedefs[owner_td_idx];
            /* A bare generic metatype used in Box.init, Box.make or an
             * enum case has fresh variables at each use. Keep an explicit
             * argument referring to a parameter in the enclosing scope. */
            if (td->gen_param_count && (m->is_static || c.is_init || c.is_enum_case)) {
                TcSubst fresh = {0};
                bool opens_pack = false;
                for (uint32_t i = 0; i < nta && i < td->gen_param_count; ++i) {
                    uint32_t id = td->gen_params[i].id;
                    if (!tc_is_own_arg(ctx, targs[i], id)) continue;
                    opens_pack |= tc_is_pack(targs[i]);
                    if (tc_gen_is_active(ctx, id)) continue;
                    targs[i] = tc_mk_tvar(ctx, TC_LIT_NONE, false);
                    ctx->tvars[targs[i]->as.var.id].open = td->is_from_sdk;
                    tc_subst_add(&fresh, id, targs[i]);
                }
                /* The variable stands for the whole pack, not for each element of it. */
                if (opens_pack && !inherited && tc_resolve(ctx, receiver_ty)->kind == TC_TY_NOMINAL) {
                    c.self_type = tc_mk_nominal(ctx, td->module, td->name, targs, nta, owner_td_idx);
                }
                else if (fresh.count) c.self_type = tc_subst(ctx, receiver_ty, &fresh, 0);
            }
            c.owner_type_args = targs;
            c.owner_type_arg_count = nta;
        } else {
            c.self_type = tc_build_owner_self_type(ctx, td, owner_td_idx);
        }
    }
    return c;
}

/* Reuse the same signature trial for protocol-bound generic calls and
 * conversions. A query must not bind literals or publish a call record. */
bool tc_conditional_conformance(TcContext *ctx, uint32_t tid, TcType *ty, StrView protocol) {
    if (tid >= ctx->typedef_count || ctx->conformance_depth >= 16u) return false;
    if (ctx->opts.image) return tc_image_conforms_to(ctx, ty, protocol);
    for (TcConditionalConformance *c = ctx->typedefs[tid].conditional; c; c = c->next) {
        bool half = sv_eq_cstr(c->protocol, "Codable") && (sv_eq_cstr(protocol, "Encodable") || sv_eq_cstr(protocol, "Decodable"));
        if (!half && !sv_eq(c->protocol, protocol) &&
            !tc_nominal_is_subtype_of(ctx, tc_find_typedef_idx(ctx, c->protocol), protocol, 0)) continue;
        TcScratchMark mark = tc_scratch_mark(ctx);
        TcMemberDef condition = {.conformance_where = c->where};
        TcSpecCand probe = tc_member_to_cand(ctx, &condition, ty, tid, "conformance");
        ++ctx->conformance_depth;
        bool match = tc_match_and_check_candidate(ctx, &probe, NULL, 0, NULL, 0, NULL);
        --ctx->conformance_depth;
        tc_scratch_release(ctx, mark);
        if (match) return true;
    }
    return false;
}

/* Bound method references and closure-valued properties bypass the call
 * solver for the member itself. Check their witness before exposing it. */
uint32_t tc_filter_conditional_refs(TcContext *ctx, TcType *base, uint32_t tid,
                                    TcMemberDef *members, uint32_t count, bool called) {
    uint32_t kept = 0;
    for (uint32_t i = 0; i < count; ++i) {
        TcMemberDef *m = &members[i];
        if (m->conformance_where && ((m->kind == TC_MEM_FUNC && !called) ||
            ((m->kind == TC_MEM_VAR || m->kind == TC_MEM_LET) && called)) &&
            !tc_conditional_conformance(ctx, tid, base, ctx->typedefs[m->owner_type_idx].name))
            continue;
        if (!called && m->kind == TC_MEM_FUNC && m->extension_where && m->extension_where->req_count &&
            tid < ctx->typedef_count && base && !tc_type_has_variable(ctx, base, 0) &&
            !tc_type_has_unknown(ctx, base, 0)) {
            TcMemberDef cond = {.extension_where = m->extension_where, .owner_type_idx = m->owner_type_idx};
            TcSpecCand probe = tc_member_to_cand(ctx, &cond, base, tid, "extension");
            const uint32_t mark = tc_trail_mark(ctx);
            const bool silent = ctx->silent, failed = ctx->spec_had_error;
            const int32_t cost = ctx->spec_cost;
            const uint32_t dots = ctx->dot_resolutions, overloads = ctx->overload_resolutions;
            ctx->silent = true;
            ctx->spec_had_error = false;
            ctx->spec_cost = 0;
            const bool match = tc_match_and_check_candidate(ctx, &probe, NULL, 0, NULL, 0, NULL);
            tc_trail_rollback(ctx, mark);
            ctx->silent = silent;
            ctx->spec_had_error = failed;
            ctx->spec_cost = cost;
            ctx->dot_resolutions = dots;
            ctx->overload_resolutions = overloads;
            if (!match) continue;
        }
        if (kept != i) members[kept] = *m;
        ++kept;
    }
    return kept;
}

TcSpecCand tc_sym_to_cand(const TcSymbol *sym, const char *name_cstr) {
    TcSpecCand c;
    memset(&c, 0, sizeof(c));
    c.debug_name = name_cstr;
    c.params = sym->params;
    c.declaration = sym->ast_decl;
    if (sym->ast_decl && tc_is_imported(sym->file)) c.ext_file = sym->file + 1u;
    c.param_count = sym->param_count;
    c.ret_type = sym->ret_type;
    c.gen_params = sym->gen_params;
    c.gen_param_count = sym->gen_param_count;
    c.is_generic = (sym->gen_param_count > 0);
    c.is_throws = sym->is_throws;
    c.is_async = sym->is_async;
    c.is_rethrows = sym->ast_decl && (sym->ast_decl->mods & MOD_RETHROWS);
    c.is_disfavored = sym->is_disfavored || states_disfavored(sym->ast_decl);
    c.is_from_sdk = sym->is_from_sdk;
    c.is_never_return = sym->is_never_return;
    c.not_known = sym->not_known;
    c.rules = sym->rules;
    if (!sym->ast_decl && sym->type && sym->type->kind == TC_TY_FUNC) c.thrown = sym->type->as.func.thrown;
    c.image_id = sym->image_id;
    c.ref = tc_symbol_ref(sym);
    return c;
}

static bool states_unavailable(const AstDecl *d) {
    for (uint32_t i = 0; d && i < d->attrs.count; ++i) {
        if (!sv_eq_cstr(d->attrs.items[i].name, "@available")) continue;
        StrView args = d->attrs.items[i].raw_args;
        bool star = false, unavail = false;
        for (uint32_t k = 0; k < args.len; ++k) {
            if (args.ptr[k] == '*') star = true;
            if (args.len - k >= 11u && !memcmp(args.ptr + k, "unavailable", 11u) &&
                (k == 0 || (!isalnum((unsigned char)args.ptr[k - 1u]) && args.ptr[k - 1u] != '_')) &&
                (k + 11u == args.len || (!isalnum((unsigned char)args.ptr[k + 11u]) && args.ptr[k + 11u] != '_')))
                unavail = true;
        }
        if (star && unavail) return true;
    }
    return false;
}

static void mark_function_presence(TcContext *ctx, TcSpecCand *cands, uint32_t count, SrcLoc loc) {
    tc_mark_newer(ctx, cands, count, loc);
    if (!ctx->opts.min_os && count >= 2u) {
        for (uint32_t i = 0; i < count; ++i)
            cands[i].may_be_missing |= states_unavailable(cands[i].declaration);
    }
}

/* The type of a function that is named and not called. A method named
 * through its type takes the instance first. */
static TcType *reference_type(TcContext *ctx, TcSpecCand *c, bool curried, TcType *want, int32_t *cost) {
    const bool inside = ctx->opts.image && (ctx->body_eq_count || ctx->fixed_self);
    TcSubst sub = {0};
    sub.self_type = inside && c->self_type ? tc_body_type(ctx, c->self_type) : c->self_type;
    for (uint32_t i = 0; i < c->owner_gen_param_count && i < c->owner_type_arg_count; ++i)
        tc_subst_add(&sub, c->owner_gen_params[i].id,
                     inside ? tc_body_type(ctx, c->owner_type_args[i]) : c->owner_type_args[i]);
    for (uint32_t i = 0; i < c->gen_param_count; ++i) {
        TcType *fresh = tc_mk_tvar(ctx, TC_LIT_NONE, false);
        ctx->tvars[fresh->as.var.id].open = c->is_from_sdk;
        tc_subst_add(&sub, c->gen_params[i].id, fresh);
    }
    TcRequirement *reqs = NULL;
    uint32_t count = 0;
    if (!constrain_signature(ctx, c, &sub, &reqs, &count, NULL, NULL)) return NULL;
    TcFuncParam *ps = c->param_count ? TC_SCRATCH_N(ctx, TcFuncParam, c->param_count) : NULL;
    for (uint32_t i = 0; i < c->param_count; ++i)
        ps[i] = (TcFuncParam){.label = c->params[i].label, .type = tc_subst(ctx, c->params[i].type, &sub, 0),
                              .has_default = c->params[i].has_default, .is_inout = c->params[i].is_inout,
                              .is_variadic = c->params[i].is_variadic, .facts = c->params[i].facts};
    TcType *ret = (c->is_init || c->is_enum_case) && sub.self_type ? sub.self_type
                : tc_subst(ctx, c->ret_type ? c->ret_type : tc_mk_void(ctx), &sub, 0);
    if (c->is_init && (c->is_failable_init || c->is_forced_init)) ret = tc_mk_opt(ctx, ret);
    TcType *fn = tc_mk_func(ctx, ps, c->param_count, ret, c->is_throws || c->is_rethrows, c->ref.is_async);
    tc_describe_candidate(ctx, fn, c, &sub);
    if (curried) {
        TcFuncParam self = {.label = sv_from_cstr("_"), .type = sub.self_type,
                            .is_inout = c->is_mutating && c->is_value_owner};
        fn = tc_mk_func(ctx, &self, 1, fn, false, false);
    }
    if (want) {
        if (!tc_assignable(ctx, fn, want, cost)) return NULL;
        /* .map(Array.init) makes arrays of what the sequences hold. */
        if (!curried && c->is_from_sdk && c->is_init && want->as.func.param_count == 1u &&
            !takes_elements(ctx, c, want->as.func.params[0].type)) return NULL;
    }
    if (!tc_bind_projections(ctx, &sub, true)) return NULL;
    if (tc_image_implicit_misfit(ctx, c, &sub)) return NULL;
    if (c->rules && tc_image_requirements(ctx, c->rules, &sub, true) == TC_IMAGE_NO) return NULL;
    for (uint32_t i = 0; i < count; ++i) {
        if (!reqs[i].super) continue;
        TcType *have = tc_resolve(ctx, reqs[i].lhs), *need = tc_resolve(ctx, reqs[i].super);
        if (have->kind == TC_TY_VAR || have->kind == TC_TY_ERROR || need->kind != TC_TY_NOMINAL) continue;
        have = tc_as_superclass(ctx, have, need->as.nominal.type_def_idx);
        if (!have || !tc_unify(ctx, have, need, NULL)) return NULL;
    }
    bool stated = c->image_id && c->rules && !c->rules->unknown;
    for (uint32_t i = 0; !stated && i < count; ++i)
        if (reqs[i].bound && tc_resolve(ctx, reqs[i].lhs)->kind != TC_TY_VAR &&
            !satisfies_bound(ctx, c, reqs[i].lhs, reqs[i].bound, false)) return NULL;
    if (c->is_ranked) tc_keep_bindings(ctx, c, &sub);
    return fn;
}

/* The best overload that converts to a function type, or TC_NO_INDEX. An
 * applied one gets its arguments as they are written in a call. */
uint32_t tc_pick_function(TcContext *ctx, TcSpecCand *cands, uint32_t count, bool curried, bool applied,
                          TcType *want) {
    uint32_t best = TC_NO_INDEX;
    bool silent = ctx->silent, failed = ctx->spec_had_error;
    int32_t spent = ctx->spec_cost;
    mark_function_presence(ctx, cands, count, ctx->current_expr ? ctx->current_expr->loc : (SrcLoc){0});
    ctx->silent = true;
    for (uint32_t i = 0; i < count; ++i) {
        TcSpecCand *c = &cands[i];
        c->fits = false;
        if (c->not_known) continue;
        uint32_t mark = tc_trail_mark(ctx), vars = ctx->tvar_count, arity = curried ? 1u : c->param_count;
        bool splat = false;
        if (arity != want->as.func.param_count) {
            if (!curried && want->as.func.param_count == 1u && arity > 1u) {
                const TcType *p0 = tc_unwrap_alias(ctx, tc_resolve(ctx, want->as.func.params[0].type));
                splat = p0->kind == TC_TY_TUPLE && p0->as.tuple.count == arity;
            }
            if (!splat) continue;
        }
        /* A function of any number of values is none of one value. */
        bool fixed = true;
        for (uint32_t k = 0; k < arity && !curried && !applied; ++k)
            fixed &= !c->params[k].is_variadic || (!splat && want->as.func.params[k].is_variadic);
        if (!fixed) continue;
        if (applied && arity) {
            TcFuncParamInfo *ps = tc_alloc_params(ctx, arity);
            for (uint32_t k = 0; k < arity; ++k) {
                ps[k] = c->params[k];
                ps[k].type = argument_context(ctx, c, k, ps[k].type);
                ps[k].facts.autoclosure = ps[k].is_inout = false;
            }
            c->params = ps;
        }
        uint32_t *map = arity ? TC_SCRATCH_N(ctx, uint32_t, arity) : NULL;
        for (uint32_t k = 0; k < arity; ++k) map[k] = k;
        c->mapping = map;
        c->is_ranked = ctx->opts.image != NULL;
        c->cost = (c->is_disfavored ? 5 : 0) + (splat ? 1 : 0);
        uint32_t cmp_arity = curried || (best != TC_NO_INDEX && c->param_count != cands[best].param_count) ? 0u : arity;
        TcType *want_ret = tc_unwrap_alias(ctx, tc_resolve(ctx, want->as.func.ret));
        const bool open_ret = want_ret->kind == TC_TY_VAR;
        c->fits = reference_type(ctx, c, curried, want, &c->cost) != NULL;
        if (c->fits && open_ret && c->is_failable_init && !c->is_forced_init) c->cost += 1;
        if (c->fits && (best == TC_NO_INDEX || compare_candidates(ctx, c, &cands[best], cmp_arity) < 0)) best = i;
        tc_trail_rollback(ctx, mark);
        tc_drop_tvars(ctx, vars);
    }
    ctx->silent = silent;
    ctx->spec_had_error = failed;
    ctx->spec_cost = spent;
    return best;
}

/* Among overloads referenced without a contextual function type, filter out those whose constraints,
 * availability, or disfavoring exclude them, and pick the unique winner when one exists.
 * Sets *ambiguous when multiple incompatible overloads survive. */
static uint32_t pick_untyped_function(TcContext *ctx, const AstExpr *expr, TcSpecCand *cands, uint32_t count,
                                      bool curried, bool *ambiguous) {
    *ambiguous = false;
    mark_function_presence(ctx, cands, count, expr ? expr->loc : (SrcLoc){0});
    bool silent = ctx->silent, failed = ctx->spec_had_error;
    int32_t spent = ctx->spec_cost;
    ctx->silent = true;
    uint32_t applicable = 0;
    bool has_unknown = false, has_available = false;
    for (uint32_t i = 0; i < count; ++i) {
        cands[i].fits = false;
        if (cands[i].not_known) {
            has_unknown = true;
            continue;
        }
        uint32_t mark = tc_trail_mark(ctx), vars = ctx->tvar_count;
        int32_t none = 0;
        cands[i].is_ranked = ctx->opts.image != NULL;
        cands[i].cost = cands[i].is_disfavored ? 5 : 0;
        TcType *t = reference_type(ctx, &cands[i], curried, NULL, &none);
        tc_trail_rollback(ctx, mark);
        tc_drop_tvars(ctx, vars);
        if (!t) continue;
        cands[i].fits = true;
        ++applicable;
        has_available |= !cands[i].may_be_missing;
    }
    if (applicable && has_available) {
        for (uint32_t i = 0; i < count; ++i)
            if (cands[i].fits && cands[i].may_be_missing) cands[i].fits = false, --applicable;
    }
    if (applicable > 1u) {
        uint32_t min_wish = UINT32_MAX;
        for (uint32_t i = 0; i < count; ++i) {
            if (!cands[i].fits) continue;
            uint32_t wish = tc_disfavor(ctx, &cands[i]);
            if (wish < min_wish) min_wish = wish;
        }
        for (uint32_t i = 0; i < count; ++i)
            if (cands[i].fits && tc_disfavor(ctx, &cands[i]) > min_wish) cands[i].fits = false, --applicable;
    }
    uint32_t best = TC_NO_INDEX;
    for (uint32_t i = 0; i < count; ++i) {
        if (!cands[i].fits) continue;
        if (best == TC_NO_INDEX || compare_candidates(ctx, &cands[i], &cands[best], 0) < 0) best = i;
    }
    if (best != TC_NO_INDEX && (applicable > 1u || has_unknown)) {
        if (has_unknown) {
            *ambiguous = true;
        } else {
            for (uint32_t i = 0; i < count && !*ambiguous; ++i) {
                if (i == best || !cands[i].fits) continue;
                int order = compare_candidates(ctx, &cands[best], &cands[i], 0);
                if (same_protocol_requirement(ctx, &cands[best], &cands[i])) continue;
                if (order < 0 &&
                    ((!cands[best].is_generic && cands[i].is_generic) ||
                     tc_compare_presence(&cands[best], &cands[i]) < 0 ||
                     (cands[best].param_count == cands[i].param_count &&
                      (compare_owner_demands(ctx, &cands[best], &cands[i]) < 0 ||
                       (cands[best].constrained && !cands[i].constrained &&
                        cands[best].default_protocol == cands[i].default_protocol)))))
                    continue;
                uint32_t mark = tc_trail_mark(ctx), vars = ctx->tvar_count;
                int32_t none = 0;
                TcType *a = reference_type(ctx, &cands[best], curried, NULL, &none);
                TcType *b = reference_type(ctx, &cands[i], curried, NULL, &none);
                if (!a || !b || !tc_type_same(ctx, a, b) || order >= 0)
                    *ambiguous = true;
                tc_trail_rollback(ctx, mark);
                tc_drop_tvars(ctx, vars);
            }
        }
    }
    ctx->silent = silent;
    ctx->spec_had_error = failed;
    ctx->spec_cost = spent;
    return best;
}

/* A function used as a value. The context picks among the overloads. */
TcType *tc_function_value(TcContext *ctx, const AstExpr *expr, TcSpecCand *cands, uint32_t count,
                          bool curried, TcType *expected) {
    TcType *want = expected ? tc_unwrap_alias(ctx, tc_resolve(ctx, expected)) : NULL;
    while (want && want->kind == TC_TY_OPTIONAL) want = tc_unwrap_alias(ctx, tc_resolve(ctx, want->as.inner));
    if (want && want->kind != TC_TY_FUNC) want = NULL;
    uint32_t best = want ? tc_pick_function(ctx, cands, count, curried, false, want) : TC_NO_INDEX;
    bool fits = best != TC_NO_INDEX;
    /* Two distinct generic declarations can both instantiate to the context. */
    if (fits && cands[best].is_generic && cands[best].ref.origin == TC_ORIGIN_SOURCE) {
        const TcSpecCand *b = &cands[best];
        for (uint32_t i = 0; i < count; ++i) {
            const TcSpecCand *c = &cands[i];
            if (!c->fits || !c->is_generic || c->ref.origin != TC_ORIGIN_SOURCE || c->declaration == b->declaration ||
                same_protocol_requirement(ctx, b, c)) continue;
            uint32_t arity = curried || b->param_count != c->param_count ? 0u : b->param_count;
            if (compare_candidates(ctx, b, c, arity) != 0) continue;
            tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc, "ambiguous use of '%.*s'", (int)b->ref.name.len, b->ref.name.ptr);
            return tc_mk_error(ctx);
        }
    }
    for (uint32_t i = 0; want && !fits && i < count; ++i)
        if (approximate_signature(ctx, &cands[i])) return tc_mk_unknown(ctx);
    if (!want && count > 1) {
        bool ambiguous = false;
        best = pick_untyped_function(ctx, expr, cands, count, curried, &ambiguous);
        if (ambiguous) return tc_mk_unknown(ctx);
    }
    int32_t cost = 0;
    TcSpecCand *c = &cands[best != TC_NO_INDEX ? best : 0];
    TcType *fn = reference_type(ctx, c, curried, fits ? want : NULL, &cost);
    ctx->spec_cost += cost;
    if (!fn) return tc_mk_unknown(ctx);
    if (c->is_member && expr->kind == EXPR_MEMBER) tc_name_receiver(ctx, expr->as.member.base, c->self_type);
    tc_record_decl(ctx, expr, c->ref);
    /* A type need not have an optional requirement, so its value is optional too. */
    return !ctx->opts.image && c->declaration && (c->declaration->mods & MOD_OPTIONAL) ? tc_mk_opt(ctx, fn) : fn;
}
