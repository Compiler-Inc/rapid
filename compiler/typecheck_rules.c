#define _POSIX_C_SOURCE 200809L

#include "typecheck_internal.h"
#include "typecheck_image.h"

/* Rules that declarations alone decide. */

/* The superclass when it is declared in the sources. `*open` is set if an
 * ancestor comes from elsewhere and may declare members not seen here. */
static uint32_t written_superclass_idx(TcContext *ctx, const TcTypeDef *td, const AstType *at) {
    while (at && at->kind == TYPE_ATTRIBUTED) at = at->as.attributed.inner;
    if (!at || at->kind != TYPE_NAMED) return TC_NO_INDEX;
    if (!at->as.named.base) return tc_find_typedef_idx(ctx, at->as.named.name.name);
    bool silent = ctx->silent, failed = ctx->spec_had_error;
    uint32_t saved_file = ctx->cur_file;
    ctx->silent = true;
    ctx->cur_file = td->file;
    TcNameRef ref;
    TcType *owner = NULL;
    bool ok = tc_lookup_written_type(ctx, at, &ref, &owner);
    ctx->cur_file = saved_file;
    ctx->silent = silent;
    ctx->spec_had_error = failed;
    return ok ? ref.tid : TC_NO_INDEX;
}

static uint32_t source_superclass(TcContext *ctx, uint32_t tid, bool *open) {
    const TcTypeDef *td = &ctx->typedefs[tid];
    if (td->kind != TC_NOM_CLASS || !td->ast_decl) return TC_NO_INDEX;
    const bool has_ast = td->ast_decl->kind == DECL_CLASS;
    uint32_t count = has_ast ? td->ast_decl->as.type_decl.inherit_count : td->inherit_count;
    for (uint32_t i = 0; i < count; ++i) {
        if (has_ast) {
            const AstType *at = td->ast_decl->as.type_decl.inherits[i];
            while (at && at->kind == TYPE_ATTRIBUTED) at = at->as.attributed.inner;
            if (!at || at->kind != TYPE_NAMED) continue;
        }
        uint32_t idx = has_ast ? written_superclass_idx(ctx, td, td->ast_decl->as.type_decl.inherits[i])
                               : tc_find_typedef_idx(ctx, td->inherits[i]);
        if (idx == TC_NO_INDEX) {
            *open = true;
            continue;
        }
        const TcTypeDef *up = &ctx->typedefs[idx];
        if (up->kind != TC_NOM_CLASS) {
            /* A library superclass can be listed under another kind. */
            if (up->kind == TC_NOM_TYPEALIAS || (up->is_from_sdk && up->kind != TC_NOM_PROTOCOL)) *open = true;
            continue;
        }
        if (up->ast_decl && !up->is_from_sdk && !up->is_from_rmod) return idx;
        *open = true;
    }
    return TC_NO_INDEX;
}

static bool has_plain_attribute_only(const AstAttrList *attrs) {
    static const char *const plain[] = {"objc", "MainActor", "available", "nonobjc", "usableFromInline",
                                        "discardableResult", "inlinable", "objcMembers", "frozen"};
    for (uint32_t i = 0; i < attrs->count; ++i) {
        StrView name = attrs->items[i].name;
        if (name.len && name.ptr[0] == '@') name = sv_make(name.ptr + 1, name.len - 1);
        bool known = false;
        for (size_t k = 0; k < sizeof(plain) / sizeof(plain[0]); ++k)
            known = known || sv_eq_cstr(name, plain[k]);
        if (!known) return false;
    }
    return true;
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

/* A class whose stored properties lack initial values needs an initializer. */
static void check_class_has_initializer(TcContext *ctx, uint32_t tid) {
    const TcTypeDef *td = &ctx->typedefs[tid];
    const AstDecl *d = td->ast_decl;
    if ((td->kind != TC_NOM_CLASS && td->kind != TC_NOM_ACTOR) || !d ||
        (d->kind != DECL_CLASS && d->kind != DECL_ACTOR) ||
        !has_plain_attribute_only(&d->attrs)) return;
    for (uint32_t m = 0; m < td->member_count; ++m)
        if (td->members[m].kind == TC_MEM_INIT) return;
    bool missing = false;
    for (uint32_t i = 0; i < d->as.type_decl.member_count; ++i) {
        const AstDecl *m = d->as.type_decl.members[i];
        if (!m) continue;
        if (m->kind == DECL_INIT || m->kind == DECL_IF_CONFIG || m->kind == DECL_POUND_EXPR) return;
        if ((m->kind != DECL_VAR && m->kind != DECL_LET) ||
            (m->mods & (MOD_STATIC | MOD_CLASS | MOD_LAZY | MOD_OVERRIDE)) ||
            !has_plain_attribute_only(&m->attrs)) continue;
        for (uint32_t b = 0; b < m->as.var_decl.binding_count; ++b) {
            const AstPatternBinding *pb = &m->as.var_decl.bindings[b];
            if (pb->init || !pb->type || !pb->pattern || pb->pattern->kind != PAT_IDENT) continue;
            bool observed = true;
            for (uint32_t a = 0; a < pb->accessor_count; ++a)
                observed = observed && (sv_eq_cstr(pb->accessors[a].kind, "willSet") ||
                                        sv_eq_cstr(pb->accessors[a].kind, "didSet"));
            if (pb->has_accessor_block && (!pb->accessor_count || !observed)) continue;
            /* A variable of optional type starts as nil. */
            if (m->kind == DECL_VAR) {
                if (type_starts_as_nil(pb->type)) continue;
                TcType *ty = NULL;
                for (uint32_t k = 0; k < td->member_count; ++k)
                    if (td->members[k].ast_decl == m &&
                        sv_eq(td->members[k].name, pb->pattern->as.ident.name)) ty = td->members[k].type;
                if (!ty) continue;
                ty = tc_unwrap_alias(ctx, tc_resolve(ctx, ty));
                if (ty->kind == TC_TY_OPTIONAL || ty->kind == TC_TY_ERROR) continue;
            }
            missing = true;
        }
    }
    if (missing)
        tc_diag_emit(ctx, TC_DIAG_ERROR, d->loc, "class '%.*s' has no initializers",
                     (int)td->name.len, td->name.ptr);
}

/* Whether no object can be of this type. A type that is not known, or that may be a class, gives false. */
static bool holds_no_object(TcContext *ctx, TcType *ty) {
    if (ty->kind == TC_TY_ERROR || ty->kind == TC_TY_VAR) return false;
    if (ty->kind == TC_TY_NOMINAL && ty->as.nominal.type_def_idx < ctx->typedef_count) {
        const TcTypeDef *td = &ctx->typedefs[ty->as.nominal.type_def_idx];
        if (td->kind != TC_NOM_STRUCT && td->kind != TC_NOM_ENUM && td->kind != TC_NOM_PROTOCOL) return false;
        if (td->only_extended && (!ctx->opts.image || tc_image_id(ctx, ty->as.nominal.type_def_idx) == SDK_NONE)) return false;
    }
    if (ctx->opts.image) return tc_image_class(ctx, ty) == TC_IMAGE_NO;
    if (ty->kind == TC_TY_NOMINAL && ty->as.nominal.type_def_idx < ctx->typedef_count) {
        const TcTypeDef *td = &ctx->typedefs[ty->as.nominal.type_def_idx];
        return tc_is_value_type_def(td) && td->ast_decl && !td->is_from_sdk && !td->is_from_rmod;
    }
    return ty->kind == TC_TY_ARRAY || ty->kind == TC_TY_DICT || ty->kind == TC_TY_SET ||
           ty->kind == TC_TY_TUPLE || ty->kind == TC_TY_FUNC || ty->kind == TC_TY_PRIM ||
           ty->kind == TC_TY_OPTIONAL || ty->kind == TC_TY_METATYPE;
}

/* Weak and unowned references need a class, and weak ones an optional type. A type that is not written comes from the
 * first value, and a weak variable makes it optional. */
void tc_check_reference_ownership(TcContext *ctx, uint64_t mods, const AstType *written, TcType *type, SrcLoc loc) {
    if (!(mods & (MOD_WEAK | MOD_UNOWNED | MOD_UNOWNED_SAFE | MOD_UNOWNED_UNSAFE)) || !type) return;
    const bool weak = (mods & MOD_WEAK) != 0;
    const char *word = weak ? "weak" : mods & MOD_UNOWNED_UNSAFE ? "unowned(unsafe)" : "unowned";
    TcType *ty = tc_unwrap_alias(ctx, tc_resolve(ctx, type));
    if (ty->kind == TC_TY_ERROR || ty->kind == TC_TY_VAR) return;
    const bool optional = ty->kind == TC_TY_OPTIONAL;
    TcType *held = optional ? tc_unwrap_alias(ctx, tc_resolve(ctx, ty->as.inner)) : ty;
    if (holds_no_object(ctx, held)) {
        const bool bound = held->kind == TC_TY_ANY || held->kind == TC_TY_GEN_PARAM ||
                           (held->kind == TC_TY_NOMINAL && ctx->typedefs[held->as.nominal.type_def_idx].kind == TC_NOM_PROTOCOL);
        if (bound)
            tc_diag_emit(ctx, TC_DIAG_ERROR, loc, "'%s' must not be applied to non-class-bound '%s'; consider adding a "
                         "protocol conformance that has a class bound", word, tc_ty_str(ctx, held));
        else
            tc_diag_emit(ctx, TC_DIAG_ERROR, loc, "'%s' may only be applied to class and class-bound protocol types, not '%s'",
                         word, tc_ty_str(ctx, held));
    }
    if (weak && !optional && written && written->kind != TYPE_IUO)
        tc_diag_emit(ctx, TC_DIAG_ERROR, loc, "'weak' variable should have optional type '%s?'", tc_ty_str(ctx, ty));
}

static void check_property_modifiers(TcContext *ctx, const AstDecl *d) {
    if (d->kind != DECL_LET) return;
    for (uint32_t a = 0; a < d->attrs.count; ++a) {
        uint32_t tid;
        if (!tc_attribute_is_wrapper(ctx, &d->attrs.items[a], &tid)) continue;
        tc_diag_emit(ctx, TC_DIAG_ERROR, d->attrs.items[a].loc,
                     "property wrapper can only be applied to a 'var'");
        return;
    }
}

static bool protocol_reaches(TcContext *ctx, uint32_t from, uint32_t target, uint8_t *seen) {
    const TcTypeDef *td = &ctx->typedefs[from];
    for (uint32_t i = 0; i < td->inherit_count; ++i) {
        uint32_t idx = tc_find_typedef_idx(ctx, td->inherits[i]);
        if (idx == TC_NO_INDEX || ctx->typedefs[idx].kind != TC_NOM_PROTOCOL ||
            !ctx->typedefs[idx].ast_decl) continue;
        if (idx == target) return true;
        if (seen[idx]) continue;
        seen[idx] = 1;
        if (protocol_reaches(ctx, idx, target, seen)) return true;
    }
    return false;
}

static bool same_parameters(TcContext *ctx, const TcMemberDef *a, const TcMemberDef *b) {
    if (a->param_count != b->param_count) return false;
    for (uint32_t i = 0; i < a->param_count; ++i) {
        if (!sv_eq(a->params[i].label, b->params[i].label) ||
            a->params[i].is_inout != b->params[i].is_inout ||
            a->params[i].is_variadic != b->params[i].is_variadic ||
            tc_type_has_unknown(ctx, a->params[i].type, 0) || tc_type_has_unknown(ctx, b->params[i].type, 0) ||
            !tc_type_same(ctx, a->params[i].type, b->params[i].type)) return false;
    }
    return true;
}

/* Written types that the model may not tell apart: attributes of function
 * types, opaque and existential spellings, packs, and implicitly unwrapped
 * optionals. Redeclaration needs an exact answer, so these are left alone. */
static bool plain_type(const AstType *t) {
    if (!t) return true;
    switch (t->kind) {
        case TYPE_NAMED:
            for (uint32_t i = 0; i < t->as.named.generic_arg_count; ++i)
                if (!plain_type(t->as.named.generic_args[i])) return false;
            return plain_type(t->as.named.base);
        case TYPE_OPTIONAL:
        case TYPE_ARRAY:
            return plain_type(t->as.unary.inner);
        case TYPE_DICT:
            return plain_type(t->as.dict.key) && plain_type(t->as.dict.value);
        case TYPE_TUPLE:
            for (uint32_t i = 0; i < t->as.tuple.elem_count; ++i)
                if (!plain_type(t->as.tuple.elems[i].type)) return false;
            return true;
        default:
            return false;
    }
}

static bool plain_function(const AstDecl *d) {
    if (!d || (d->kind != DECL_FUNC && d->kind != DECL_INIT) || d->as.func_decl.generics.param_count ||
        d->as.func_decl.where_clause.req_count || d->attrs.count ||
        !plain_type(d->as.func_decl.ret_type)) return false;
    for (uint32_t i = 0; i < d->as.func_decl.param_count; ++i)
        if (!plain_type(d->as.func_decl.params[i].type)) return false;
    return true;
}

static void check_redeclared_members(TcContext *ctx, const TcTypeDef *td) {
    for (uint32_t i = 0; i < td->member_count; ++i) {
        const TcMemberDef *a = &td->members[i];
        if ((a->kind != TC_MEM_FUNC && a->kind != TC_MEM_INIT && a->kind != TC_MEM_VAR &&
             a->kind != TC_MEM_LET) || !a->ast_decl || a->extension_where || lexer_is_operator_name(a->name)) continue;
        bool callable = a->kind == TC_MEM_FUNC || a->kind == TC_MEM_INIT;
        if (callable ? !plain_function(a->ast_decl) : a->ast_decl->attrs.count != 0) continue;
        for (uint32_t k = 0; k < i; ++k) {
            const TcMemberDef *b = &td->members[k];
            if (!sv_eq(a->name, b->name) || a->file != b->file || a->is_static != b->is_static ||
                !b->ast_decl || b->ast_decl == a->ast_decl || b->extension_where ||
                a->is_protocol_default != b->is_protocol_default || tc_is_imported(b->file)) continue;
            if (callable) {
                if (b->kind != a->kind || a->is_async != b->is_async || !plain_function(b->ast_decl) ||
                    !same_parameters(ctx, a, b)) continue;
                if (a->kind == TC_MEM_FUNC &&
                    (tc_type_has_unknown(ctx, a->ret_type, 0) || tc_type_has_unknown(ctx, b->ret_type, 0) ||
                     !tc_type_same(ctx, a->ret_type, b->ret_type))) continue;
            } else if ((b->kind != TC_MEM_VAR && b->kind != TC_MEM_LET) || b->ast_decl->attrs.count) {
                continue;
            }
            ctx->cur_file = a->file;
            tc_diag_emit(ctx, TC_DIAG_ERROR, a->ast_decl->loc, "invalid redeclaration of '%.*s'",
                         (int)a->name.len, a->name.ptr);
            break;
        }
    }
}

/* The effects of a function, or of reading a property. */
static uint64_t declared_effects(const TcMemberDef *m, const AstType **error) {
    const AstDecl *d = m->ast_decl;
    *error = NULL;
    if (d->kind == DECL_FUNC) {
        *error = d->as.func_decl.throws_type;
        return d->mods & (MOD_ASYNC | MOD_THROWS);
    }
    const AstAccessor *get = tc_getter(d, m->name);
    if (!get) return 0;
    *error = get->throws_type;
    return (get->is_async ? MOD_ASYNC : 0) | (get->is_throws ? MOD_THROWS : 0);
}

/* An override may throw less than the overridden member, but not more. */
static void check_override_throws(TcContext *ctx, const TcMemberDef *m, const TcMemberDef *base) {
    const AstType *own, *allowed;
    if (!(declared_effects(m, &own) & MOD_THROWS)) return;
    const char *what = m->kind == TC_MEM_FUNC ? "instance method" : "property";
    if (base->ast_decl->mods & MOD_RETHROWS) {
        tc_diag_emit(ctx, TC_DIAG_ERROR, m->ast_decl->loc, "override of 'rethrows' method should also be 'rethrows'");
        return;
    }
    TcType *error = own ? tc_resolve(ctx, tc_resolve_ast_type(ctx, own)) : tc_error_existential(ctx);
    if (!(declared_effects(base, &allowed) & MOD_THROWS)) {
        bool never = error->kind == TC_TY_PRIM || error->kind == TC_TY_GEN_PARAM || error->kind == TC_TY_ERROR;
        if (!(own && never))
            tc_diag_emit(ctx, TC_DIAG_ERROR, m->ast_decl->loc, "cannot override non-throwing %s with throwing %s",
                         what, what);
        return;
    }
    TcType *limit = allowed ? tc_resolve(ctx, tc_resolve_ast_type(ctx, allowed)) : NULL;
    if (tc_error_cannot_be(ctx, error, limit))
        tc_diag_emit(ctx, TC_DIAG_ERROR, m->ast_decl->loc, "%s that throws '%s' cannot override one that throws '%s'",
                     what, tc_ty_str(ctx, error), tc_ty_str(ctx, limit));
}

/* Whether a superclass has the member without writing it: the compiler derives what a library
 * protocol asks for, and a subclass can override that. */
static bool overrides_derived(TcContext *ctx, uint32_t up, const TcMemberDef *m) {
    TcMemberDef found[8];
    uint32_t n = up == TC_NO_INDEX ? 0 : tc_collect_members_rec(ctx, up, m->name, m->is_static, !m->is_static, found, 8, 0);
    for (uint32_t i = 0; i < n; ++i) {
        if (found[i].not_known) return true;
        bool same = !found[i].ast_decl && found[i].kind == m->kind && found[i].param_count == m->param_count;
        for (uint32_t k = 0; same && k < m->param_count; ++k)
            same = sv_eq(found[i].params[k].label, m->params[k].label);
        if (same) return true;
    }
    return false;
}

/* Compare a member with the same declaration in a superclass. */
static void check_override(TcContext *ctx, uint32_t tid, const TcMemberDef *m) {
    if (!m->ast_decl || m->extension_where) return;
    bool callable = m->kind == TC_MEM_FUNC || m->kind == TC_MEM_INIT;
    if (!callable && m->kind != TC_MEM_VAR) return;
    if (m->is_static && !(m->ast_decl->mods & (MOD_CLASS | MOD_OVERRIDE))) return;
    if (callable && !plain_function(m->ast_decl) && !(m->ast_decl->mods & MOD_OVERRIDE)) return;
    uint64_t mods = m->ast_decl->mods;
    bool open = false, named = false, synchronous = false;
    uint32_t steps = 0;
    for (uint32_t up = source_superclass(ctx, tid, &open); up != TC_NO_INDEX && steps < 32;
         up = source_superclass(ctx, up, &open), ++steps) {
        const TcTypeDef *base = &ctx->typedefs[up];
        for (uint32_t i = 0; i < base->member_count; ++i) {
            const TcMemberDef *b = &base->members[i];
            if (b->kind == TC_MEM_LET && !callable && sv_eq(b->name, m->name)) named = true;
            if (b->kind != m->kind || !sv_eq(b->name, m->name) || b->is_static != m->is_static ||
                !b->ast_decl) continue;
            named = true;
            uint64_t bm = b->ast_decl->mods;
            if ((bm & MOD_PRIVATE) || ((bm & MOD_FILEPRIVATE) && b->file != m->file) || b->extension_where)
                continue;
            if (callable && (!same_parameters(ctx, m, b) || base->gen_param_count)) continue;
            const AstType *unused;
            if ((mods & MOD_OVERRIDE) && m->kind != TC_MEM_INIT &&
                (declared_effects(m, &unused) & ~declared_effects(b, &unused) & MOD_ASYNC)) {
                synchronous = true; /* the one that it overrides may follow */
                continue;
            }
            if (m->kind == TC_MEM_INIT) {
                if ((bm & MOD_REQUIRED) && !(mods & MOD_REQUIRED))
                    tc_diag_emit(ctx, TC_DIAG_ERROR, m->ast_decl->loc,
                                 "'required' modifier must be present on all overrides of a required initializer");
                return;
            }
            if ((mods & MOD_OVERRIDE) && (bm & (MOD_FINAL | (m->is_static ? MOD_STATIC : 0))))
                tc_diag_emit(ctx, TC_DIAG_ERROR, m->ast_decl->loc, "%s overrides a 'final' %s",
                             callable ? "instance method" : "property",
                             callable ? "instance method" : "property");
            else if (!(mods & MOD_OVERRIDE) && callable && m->is_async == b->is_async &&
                     plain_function(b->ast_decl) && !tc_type_has_unknown(ctx, m->ret_type, 0) &&
                     tc_type_same(ctx, m->ret_type, b->ret_type))
                tc_diag_emit(ctx, TC_DIAG_ERROR, m->ast_decl->loc,
                             "overriding declaration requires an 'override' keyword");
            else if (mods & MOD_OVERRIDE)
                check_override_throws(ctx, m, b);
            return;
        }
    }
    if ((mods & MOD_OVERRIDE) && !open && (!named || synchronous) && m->kind != TC_MEM_INIT &&
        !overrides_derived(ctx, source_superclass(ctx, tid, &open), m))
        tc_diag_emit(ctx, TC_DIAG_ERROR, m->ast_decl->loc, "%s does not override any %s from its superclass",
                     callable ? "method" : "property", callable ? "method" : "property");
}

static TcType *error_type(TcContext *ctx, const AstType *written) {
    /* The name of an associated type is not known outside of its protocol. */
    bool silent = ctx->silent, failed = ctx->spec_had_error;
    ctx->silent = true;
    TcType *type = tc_unwrap_alias(ctx, tc_resolve(ctx, tc_resolve_ast_type(ctx, written)));
    ctx->silent = silent;
    ctx->spec_had_error = failed;
    return type;
}

/* Whether every member that could satisfy a requirement waits or throws
 * where the requirement does not. */
static bool exceeds_effects(TcContext *ctx, const TcMemberDef *req, const TcMemberDef *ms, uint32_t n) {
    const AstType *limit, *own;
    uint64_t allowed = declared_effects(req, &limit);
    bool found = false;
    for (uint32_t k = 0; k < n; ++k) {
        const TcMemberDef *m = &ms[k];
        if (m->ast_decl == req->ast_decl) continue;
        if (!m->ast_decl || m->ast_decl->attrs.count || m->kind != req->kind || m->is_protocol_default ||
            m->param_count != req->param_count || (m->ast_decl->mods & MOD_RETHROWS)) return false;
        uint64_t effects = declared_effects(m, &own);
        /* An error type that the requirement leaves to the conforming type can be anything. */
        TcType *most = limit ? error_type(ctx, limit) : NULL;
        TcType *error = own ? error_type(ctx, own) : tc_error_existential(ctx);
        if ((effects & ~allowed & MOD_ASYNC) || (effects & ~allowed && error->kind == TC_TY_NOMINAL)) found = true;
        else if ((effects & allowed & MOD_THROWS) && most && most->kind == TC_TY_NOMINAL &&
                 tc_error_cannot_be(ctx, error, most)) found = true;
        else return false;
    }
    return found;
}

/* A property that can only be read does not satisfy `{ get set }`, and a
 * member with more effects satisfies no requirement. */
static void check_settable_requirements(TcContext *ctx, uint32_t tid) {
    const TcTypeDef *td = &ctx->typedefs[tid];
    if (td->kind == TC_NOM_PROTOCOL || td->kind == TC_NOM_TYPEALIAS || !td->ast_decl) return;
    uint32_t queue[TC_MAX_OVERLOAD_CANDS] = {tid}, count = 1;
    for (uint32_t q = 0; q < count; ++q) {
        const TcTypeDef *p = &ctx->typedefs[queue[q]];
        for (uint32_t i = 0; i < p->inherit_count && count < TC_MAX_OVERLOAD_CANDS; ++i) {
            uint32_t idx = tc_find_typedef_idx(ctx, p->inherits[i]), k = 0;
            if (idx == TC_NO_INDEX || ctx->typedefs[idx].kind != TC_NOM_PROTOCOL ||
                !ctx->typedefs[idx].ast_decl) continue;
            while (k < count && queue[k] != idx) ++k;
            if (k == count) queue[count++] = idx;
        }
        if (!q) continue;
        for (uint32_t i = 0; i < p->member_count; ++i) {
            TcMemberDef req = p->members[i];
            if ((req.kind != TC_MEM_VAR && req.kind != TC_MEM_FUNC) || req.is_protocol_default || !req.ast_decl ||
                (req.ast_decl->kind != DECL_VAR && req.ast_decl->kind != DECL_FUNC)) continue;
            TcMemberDef ms[8];
            uint32_t n = tc_collect_members_rec(ctx, tid, req.name, req.is_static, !req.is_static, ms, 8, 0);
            bool settable = n == 0 || n == 8 || !req.is_mutable || req.kind != TC_MEM_VAR;
            for (uint32_t k = 0; k < n; ++k)
                settable = settable || (ms[k].kind != TC_MEM_VAR && ms[k].kind != TC_MEM_LET) ||
                           (ms[k].kind == TC_MEM_VAR && ms[k].is_mutable) || !ms[k].ast_decl ||
                           ms[k].ast_decl->attrs.count;
            if (settable && (n == 8 || !exceeds_effects(ctx, &req, ms, n))) continue;
            tc_diag_emit(ctx, TC_DIAG_ERROR, ctx->typedefs[tid].ast_decl->loc,
                         "type '%.*s' does not conform to protocol '%.*s'",
                         (int)ctx->typedefs[tid].name.len, ctx->typedefs[tid].name.ptr,
                         (int)ctx->typedefs[queue[q]].name.len, ctx->typedefs[queue[q]].name.ptr);
            return;
        }
        p = &ctx->typedefs[queue[q]];
    }
}

static bool check_alias_requirement(TcContext *ctx, SrcLoc loc, const AstType *bound, TcType *arg, StrView name) {
    TcNameRef ref;
    TcType *owner;
    if (!tc_lookup_written_type(ctx, bound, &ref, &owner) || ref.tid >= ctx->typedef_count) return true;
    StrView want = bound->as.named.name.name;
    /* These standard markers allow an unconstrained alias argument. Respect a local protocol with the same name. */
    if (ctx->typedefs[ref.tid].image_id && (sv_eq_cstr(want, "Sendable") || sv_eq_cstr(want, "SendableMetatype"))) return true;
    if (sv_eq_cstr(want, "AnyObject")) {
        if (tc_image_conforms_to(ctx, arg, want)) return true;
        tc_diag_emit(ctx, TC_DIAG_ERROR, loc, "type '%.*s' must be a class type", (int)name.len, name.ptr);
    } else {
        if (tc_image_conforms_to_def(ctx, arg, ref.tid)) return true;
        bool base = ctx->typedefs[ref.tid].kind == TC_NOM_CLASS;
        tc_diag_emit(ctx, TC_DIAG_ERROR, loc,
                     base ? "type '%.*s' does not inherit from '%.*s'" : "type '%.*s' does not conform to protocol '%.*s'",
                     (int)name.len, name.ptr, (int)want.len, want.ptr);
    }
    return false;
}

/* An alias must justify the requirements of its right-hand side. Collect them on a separate list so the
 * declaration never acquires a bound merely by mentioning a constrained type. */
static void check_alias_bounds(TcContext *ctx, uint32_t tid) {
    const TcTypeDef td = ctx->typedefs[tid];
    const AstDecl *d = td.ast_decl;
    if (!ctx->opts.image || td.image_id || tc_is_imported(td.file) || !td.gen_param_count) return;
    if (!d || d->kind != DECL_TYPEALIAS) return;
    const AstType *rhs = d->as.alias_decl.aliased_type;
    if (!rhs || !td.alias_target || td.alias_target->kind == TC_TY_ERROR) return;
    TcScratchMark mark = tc_scratch_mark(ctx);
    TcGenParamInfo *required = TC_SCRATCH_N(ctx, TcGenParamInfo, td.gen_param_count);
    for (uint32_t i = 0; i < td.gen_param_count; ++i)
        required[i] = (TcGenParamInfo){.id = td.gen_params[i].id, .is_pack = td.gen_params[i].is_pack};
    uint32_t outer = td.parent ? td.parent : td.lexical;
    TcTypeScope previous;
    if (outer) {
        tc_enter_type(ctx, outer - 1u, &previous);
        ctx->in_extension = td.in_extension;
    }
    TcBodyScope scope;
    uint32_t owner = outer ? outer - 1u : tid;
    tc_enter_bounds(ctx, &scope, outer ? ctx->cur_self_type : NULL, &owner, NULL, td.gen_params + td.outer_gens,
                    td.gen_param_count - td.outer_gens, &d->as.alias_decl.where_clause);
    TcType *type = tc_signature_type(ctx, rhs, required, td.gen_param_count);
    tc_imply_bounds(ctx, required, td.gen_param_count, type, 0);
    for (uint32_t i = 0; i < td.gen_param_count; ++i) {
        if (!required[i].constraint) continue;
        const AstType *parts[TC_MAX_SUBSTITUTIONS];
        uint32_t n = tc_bound_parts(ctx, required[i].constraint, parts, 0, TC_MAX_SUBSTITUTIONS);
        StrView name = td.gen_params[i].name;
        TcType *arg = tc_body_type(ctx, tc_mk_gen(ctx, name, required[i].id));
        for (uint32_t j = 0; j < n; ++j)
            if (!check_alias_requirement(ctx, rhs->loc, parts[j], arg, name)) break;
    }
    tc_leave_bounds(ctx, &scope);
    if (outer) tc_leave_type(ctx, &previous);
    tc_scratch_release(ctx, mark);
}

void tc_check_declaration_rules(TcContext *ctx) {
    uint8_t *seen = (uint8_t *)calloc(ctx->typedef_count + 1u, 1);
    if (!seen) return;
    uint32_t type_count = ctx->typedef_count;
    for (uint32_t t = 0; t < type_count; ++t) {
        if (ctx->typedefs[t].is_from_sdk || ctx->typedefs[t].is_from_rmod) continue;
        ctx->cur_file = ctx->typedefs[t].file;
        if (ctx->typedefs[t].ast_decl) {
            if (ctx->typedefs[t].kind == TC_NOM_TYPEALIAS) check_alias_bounds(ctx, t);
            tc_check_raw_values(ctx, &ctx->typedefs[t]);
            tc_check_collects_values(ctx, t);
            check_class_has_initializer(ctx, t);
            check_settable_requirements(ctx, t);
            if (ctx->typedefs[t].kind == TC_NOM_PROTOCOL) {
                memset(seen, 0, type_count);
                if (protocol_reaches(ctx, t, t, seen))
                    tc_diag_emit(ctx, TC_DIAG_ERROR, ctx->typedefs[t].ast_decl->loc,
                                 "protocol '%.*s' refines itself",
                                 (int)ctx->typedefs[t].name.len, ctx->typedefs[t].name.ptr);
            }
        }
        check_redeclared_members(ctx, &ctx->typedefs[t]);
        for (uint32_t i = 0; i < ctx->typedefs[t].member_count; ++i) {
            TcMemberDef m = ctx->typedefs[t].members[i];
            if (!m.ast_decl || m.is_from_sdk || m.is_from_rmod) continue;
            ctx->cur_file = m.file;
            if (ctx->typedefs[t].kind == TC_NOM_CLASS) check_override(ctx, t, &m);
            if (m.ast_decl->kind != DECL_VAR && m.ast_decl->kind != DECL_LET) continue;
            for (uint32_t b = 0; b < m.ast_decl->as.var_decl.binding_count; ++b) {
                const AstPatternBinding *pb = &m.ast_decl->as.var_decl.bindings[b];
                if (!pb->pattern || pb->pattern->kind != PAT_IDENT ||
                    !sv_eq(pb->pattern->as.ident.name, m.name)) continue;
                if (!b) check_property_modifiers(ctx, m.ast_decl);
                tc_check_reference_ownership(ctx, m.ast_decl->mods, pb->type, m.type, m.ast_decl->loc);
            }
        }
    }
    free(seen);
}
