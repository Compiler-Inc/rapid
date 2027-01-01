#define _POSIX_C_SOURCE 200809L

#include "typecheck_image.h"

/* Result builders. A body is lowered as the language describes: every
 * statement yields a component, and the components are combined by calls to
 * static methods of the builder. The calls have no syntax of their own, so
 * their arguments are names bound to the component types. */

typedef struct TcBuildArm {
    AstStmt *const *body;
    uint32_t count;
    TcType *type;
} TcBuildArm;

/* The bodies of the statement being lowered. The ordinary statement rules
 * check its conditions and patterns and hand each body back to the builder. */
struct TcBuild {
    TcType *builder;
    TcBuildArm *arms;
    uint32_t arm_count;
    SrcLoc loc;
};

static TcType *build_block(TcContext *ctx, TcType *builder, AstStmt *const *body, uint32_t count,
                           SrcLoc loc);

/* Interfaces still write the old name. */
static bool marks_builder(const AstDecl *d) {
    for (uint32_t i = 0; i < d->attrs.count; ++i) {
        StrView n = d->attrs.items[i].name;
        if (n.len && n.ptr[0] == '@') n = sv_make(n.ptr + 1, n.len - 1u);
        if (sv_eq_cstr(n, "resultBuilder") || sv_eq_cstr(n, "_functionBuilder")) return true;
    }
    return false;
}

bool tc_declares_builder(TcContext *ctx, uint32_t tid) {
    if (tid >= ctx->typedef_count) return false;
    if (ctx->typedefs[tid].kind == TC_NOM_TYPEALIAS) {
        TcType *target = tc_alias_target(ctx, tid);
        tid = target ? tc_get_type_def_for_type(ctx, target) : TC_NO_INDEX;
        if (tid == TC_NO_INDEX) return false;
    }
    const AstDecl *d = ctx->typedefs[tid].ast_decl;
    if (!d && ctx->opts.image && tc_image_id(ctx, tid) != SDK_NONE) d = sdk_ast(ctx->opts.image, tc_image_id(ctx, tid));
    return d && marks_builder(d);
}

/* Resolve the type where the attribute is written. A parameter can be called
 * under another declaration of the same name, or outside its generic owner. */
static TcType *builder_type(TcContext *ctx, const AstAttr *attr) {
    const AstType *at = parse_attribute_type(&ctx->arena, attr);
    TcNameRef ref;
    TcType *owner;
    if (!at || !tc_lookup_written_type(ctx, at, &ref, &owner)) return NULL;
    uint32_t tid = ref.tid;
    if (ref.alias) tid = tc_get_type_def_for_type(ctx, tc_unwrap_alias(ctx, tc_resolve(ctx, ref.alias)));
    if (!tc_declares_builder(ctx, tid)) return NULL;
    /* A missing specialization on a qualified owner cannot be inferred from
     * a use of the builder. */
    const AstType *base = at->as.named.base;
    if (!owner && base && base->kind == TYPE_NAMED && (base->as.named.generic_arg_count || ctx->typedefs[tid].outer_gens)) {
        tc_diag_emit(ctx, TC_DIAG_ERROR, attr->loc, "invalid generic arguments for result builder owner");
        return tc_mk_error(ctx);
    }
    const bool open = ctx->open_type_args;
    ctx->open_type_args = false;
    TcType *type = tc_resolve_ast_type(ctx, at);
    ctx->open_type_args = open;
    type = tc_unwrap_alias(ctx, tc_resolve(ctx, type));
    return type->kind == TC_TY_NOMINAL ? type : tc_mk_error(ctx);
}

TcType *tc_bind_builder(TcContext *ctx, const AstAttrList *attrs) {
    if (!attrs || !attrs->count) return NULL;
    /* An image signature has already resolved this parameter by declaration id. */
    if (ctx->opts.image && ctx->typed_decl && sdk_decl_of_ast(ctx->opts.image, ctx->typed_decl) != SDK_NONE) return NULL;
    return tc_builder_from_attrs(ctx, attrs);
}

static TcType *builder_named(TcContext *ctx, StrView name) {
    return builder_type(ctx, &(AstAttr){.name = name});
}

/* `Module::Name` as `Module.Name`, the way types are kept. An interface of the SDK can have either. */
static StrView with_dots(TcContext *ctx, StrView name) {
    char *text = ARENA_ALLOC_N(&ctx->arena, char, name.len + 1u);
    uint32_t n = 0;
    for (uint32_t i = 0; i < name.len; ++i) {
        if (name.ptr[i] == ':') {
            if (i + 1u < name.len && name.ptr[i + 1u] == ':') text[n++] = '.', ++i;
            continue;
        }
        text[n++] = name.ptr[i];
    }
    return sv_make(text, n);
}

/* `@Module.Name<A, B>` where the image says which type that is: a file need not see the module to use a member that names
 * it. NULL: another attribute. An error type: the arguments cannot be read. */
static TcType *builder_with_arguments(TcContext *ctx, StrView name, uint32_t tid) {
    const TcTypeDef *td = &ctx->typedefs[tid];
    const uint32_t count = td->gen_param_count;
    uint32_t open = 0, end = td->name.len;
    while (open < name.len && name.ptr[open] != '<') ++open;
    while (end && td->name.ptr[end - 1u] != '.') --end;
    const StrView last = sv_make(td->name.ptr + end, td->name.len - end);
    if (open == name.len || open <= last.len || name.ptr[name.len - 1u] != '>' ||
        memcmp(name.ptr + open - last.len, last.ptr, last.len) || (name.ptr[open - last.len - 1u] != '.' && name.ptr[open - last.len - 1u] != '@'))
        return NULL;
    TcType **args = ARENA_ALLOC_N(&ctx->arena, TcType *, count);
    uint32_t n = 0, depth = 0, start = open + 1u;
    for (uint32_t i = start; i < name.len; ++i) {
        const char c = name.ptr[i];
        if (depth || (c != ',' && c != '>')) {
            depth += c == '<' || c == '(' || c == '[';
            depth -= (c == '>' && name.ptr[i - 1u] != '-') || c == ')' || c == ']';
            continue;
        }
        if (n == count || (c == '>' && i + 1u != name.len)) return tc_mk_error(ctx);
        ctx->source_names = true;
        args[n] = tc_parse_sdk_type_sv(ctx, tc_sv_trim(sv_make(name.ptr + start, i - start)), ctx->active_gens, ctx->active_gen_count);
        ctx->source_names = false;
        if (args[n++]->kind == TC_TY_ERROR) return tc_mk_error(ctx);
        start = i + 1u;
    }
    td = &ctx->typedefs[tid];
    return n == count ? tc_mk_nominal(ctx, td->module, td->name, args, n, tid) : tc_mk_error(ctx);
}

/* The image says which declaration it is. The attribute has its arguments. */
static TcType *image_builder(TcContext *ctx, SdkDeclId id, const AstAttrList *attrs) {
    const uint32_t tid = tc_image_typedef(ctx, id);
    if (tid == TC_NO_INDEX) return tc_mk_error(ctx);
    const TcTypeDef *td = &ctx->typedefs[tid];
    if (!td->gen_param_count) return tc_mk_nominal(ctx, td->module, td->name, NULL, 0, tid);
    for (uint32_t i = 0; attrs && i < attrs->count; ++i) {
        const StrView name = with_dots(ctx, attrs->items[i].name);
        TcType *named = builder_with_arguments(ctx, name, tid);
        if (!named) named = builder_named(ctx, name);
        if (named && named->kind == TC_TY_NOMINAL && named->as.nominal.type_def_idx == tid) return named;
    }
    return tc_mk_error(ctx);
}

/* Of a macro the image has only the text. Interfaces write each name with its module, some of them as `Module::Name`. */
static TcType *macro_builder(TcContext *ctx, const AstAttrList *attrs) {
    for (uint32_t i = 0; attrs && i < attrs->count; ++i) {
        const StrView name = attrs->items[i].name;
        char *text = ARENA_ALLOC_N(&ctx->arena, char, name.len + 1u);
        uint32_t n = 0;
        for (uint32_t k = 0; k < name.len; ++k) {
            const bool pair = name.ptr[k] == ':' && k + 1u < name.len && name.ptr[k + 1u] == ':';
            text[n++] = pair ? '.' : name.ptr[k];
            k += pair;
        }
        TcType *builder = builder_named(ctx, sv_make(text, n));
        uint32_t dot = 1;
        while (dot < n && text[dot] != '.') ++dot;
        if (!builder && dot + 1u < n && !memchr(text, '<', n)) {               /* the program need not see that module by name */
            uint32_t tid = tc_image_type_in(ctx, sv_make(text + 1, dot - 1u), sv_make(text + dot + 1u, n - dot - 1u));
            TcType *target = tid != TC_NO_INDEX && ctx->typedefs[tid].kind == TC_NOM_TYPEALIAS ? tc_image_alias_target(ctx, tid) : NULL;
            if (target) tid = tc_get_type_def_for_type(ctx, tc_unwrap_alias(ctx, tc_resolve(ctx, target)));
            if (tid != TC_NO_INDEX && !ctx->typedefs[tid].gen_param_count && tc_declares_builder(ctx, tid))
                builder = tc_mk_nominal(ctx, ctx->typedefs[tid].module, ctx->typedefs[tid].name, NULL, 0, tid);
        }
        if (builder) return builder;
    }
    return NULL;
}

/* The builder of a parameter of a declaration of the image; NULL: none. */
TcType *tc_image_param_builder(TcContext *ctx, uint32_t id, uint32_t param, uint32_t count, const AstAttrList *attrs) {
    SdkSignature sig;
    SdkDecl d;
    if (!sdk_signature(ctx->opts.image, id, &sig)) {
        return sdk_decl(ctx->opts.image, id, &d) && d.kind == DECL_MACRO ? macro_builder(ctx, attrs) : NULL;
    }
    if (sig.param_count == count) {
        const SdkDeclId builder = sig.params[param].builder;
        return builder != SDK_NONE ? image_builder(ctx, builder, attrs) : NULL;
    }
    for (uint32_t i = 0; i < sig.param_count; ++i)
        if (sig.params[i].builder != SDK_NONE) return tc_mk_error(ctx);
    return NULL;
}

TcType *tc_builder_from_attrs(TcContext *ctx, const AstAttrList *attrs) {
    for (uint32_t i = 0; attrs && i < attrs->count; ++i) {
        TcType *builder = builder_type(ctx, &attrs->items[i]);
        if (builder) return builder;
    }
    return NULL;
}

/* A witness can have a different type of the same name in scope. Read the
 * attribute in the requirement's file and scope, then specialize Self. */
static TcType *requirement_builder(TcContext *ctx, uint32_t proto, const TcMemberDef *req, uint32_t tid) {
    if (!req->ast_decl->attrs.count) return NULL;
    TcAside aside;
    tc_step_aside(ctx, &aside);
    ctx->cur_file = req->file;
    tc_enter_type(ctx, proto, &(TcTypeScope){0});
    tc_push_gen_params(ctx, req->gen_params, req->gen_param_count);
    TcType *builder = tc_builder_from_attrs(ctx, &req->ast_decl->attrs);
    tc_step_back(ctx, &aside);
    if (!builder) return NULL;
    TcSubst sub = {.self_type = tc_build_owner_self_type(ctx, &ctx->typedefs[tid], tid)};
    return tc_subst(ctx, builder, &sub, 0);
}

static StrView label_of(const AstParam *p) { return p->label.len ? p->label : p->name.name; }

static bool same_labels(const AstDecl *a, const AstDecl *b) {
    if (a->kind != DECL_FUNC && a->kind != DECL_SUBSCRIPT) return true;
    if (a->as.func_decl.param_count != b->as.func_decl.param_count) return false;
    for (uint32_t i = 0; a->kind == DECL_FUNC && i < a->as.func_decl.param_count; ++i) {
        if (!sv_eq(label_of(&a->as.func_decl.params[i]), label_of(&b->as.func_decl.params[i]))) return false;
    }
    return true;
}

/* Of overloads with the same labels the types say which one it is. */
static bool may_witness(TcContext *ctx, const TcMemberDef *have, const AstDecl *requirement, const TcMemberDef *want) {
    const AstDecl *member = have->ast_decl;
    const uint64_t of_type = MOD_STATIC | MOD_CLASS;
    const bool func = member->kind == DECL_FUNC;
    return (requirement->kind == DECL_FUNC) == func && (requirement->kind == DECL_SUBSCRIPT) == (member->kind == DECL_SUBSCRIPT) &&
           !(member->mods & of_type) == !(requirement->mods & of_type) && same_labels(member, requirement) &&
           (!want || want->not_known || have->not_known || tc_may_satisfy(ctx, want, have));
}

/* 1: `decl` is what satisfies the requirement, 0: it is not, -1: not known. */
static int satisfies(TcContext *ctx, uint32_t tid, StrView name, const AstDecl *decl, const AstDecl *req, const TcMemberDef *want) {
    const int told = ctx->opts.satisfies ? ctx->opts.satisfies(ctx->opts.satisfies_data, decl, req, name) : -1;
    if (told >= 0) return told;
    for (uint32_t i = 0; i < ctx->typedefs[tid].member_count; ++i) {
        const TcMemberDef *m = &ctx->typedefs[tid].members[i];
        if (m->ast_decl && m->ast_decl != decl && sv_eq(m->name, name) && may_witness(ctx, m, req, want)) return -1;
    }
    return 1;
}

/* The builder of the requirement that `decl` satisfies, by the protocols that the type or extension around it states.
 * An error type: there is one, but which is not known. */
static TcType *stated_builder(TcContext *ctx, uint32_t tid, StrView name, const TcMemberDef *have) {
    const AstDecl *decl = have->ast_decl;
    const uint32_t *protos = NULL;
    uint32_t count = 0;
    const bool known = tc_image_stated_beside(ctx, tid, decl, &protos, &count);
    /* A standalone check without library declarations can still check the
     * ordinary body. Emission must refuse an unknown transformation. */
    TcType *found = !known && (ctx->opts.image || ctx->opts.build) ? tc_mk_error(ctx) : NULL;
    for (uint32_t i = 0; i < count; ++i) {
        const SdkDeclId id = tc_image_id(ctx, protos[i]);
        const SdkIds ids = id != SDK_NONE ? sdk_members(ctx->opts.image, id, name) : (SdkIds){0};
        for (uint32_t k = 0; k < ids.count; ++k) {
            SdkDecl d;
            const AstDecl *req = sdk_ast(ctx->opts.image, ids.ids[k]);
            if (!req || !sdk_decl(ctx->opts.image, ids.ids[k], &d) || d.parent != id) continue;
            const TcMemberDef *want = tc_image_member(ctx, ids.ids[k]);
            if (!may_witness(ctx, have, req, want)) continue;
            const SdkIds named = sdk_attribute_types(ctx->opts.image, ids.ids[k]);
            for (uint32_t a = 0; a < named.count; ++a) {
                const AstDecl *type = sdk_ast(ctx->opts.image, named.ids[a]);
                if (!type || !marks_builder(type)) continue;
                TcType *outer = ctx->sdk_self;
                ctx->sdk_self = tc_build_owner_self_type(ctx, &ctx->typedefs[tid], tid);
                TcType *builder = image_builder(ctx, named.ids[a], &req->attrs);
                ctx->sdk_self = outer;
                const int held = satisfies(ctx, tid, name, decl, req, want);
                if (!held) continue;
                if (held < 0) return tc_mk_error(ctx);
                if (found && !tc_type_same(ctx, found, builder)) return tc_mk_error(ctx);
                found = builder;
            }
        }
        for (uint32_t m = 0; id == SDK_NONE && m < ctx->typedefs[protos[i]].member_count; ++m) {
            const TcMemberDef *req = &ctx->typedefs[protos[i]].members[m];
            if (!req->ast_decl || req->is_protocol_default || !sv_eq(req->name, name) ||
                !may_witness(ctx, have, req->ast_decl, req)) continue;
            TcType *builder = requirement_builder(ctx, protos[i], req, tid);
            const int held = builder ? satisfies(ctx, tid, name, decl, req->ast_decl, req) : 0;
            if (!held) continue;
            if (held < 0) return tc_mk_error(ctx);
            if (found && !tc_type_same(ctx, found, builder)) return tc_mk_error(ctx);
            found = builder;
        }
    }
    return found;
}

/* A member without its own builder takes the one of the protocol
 * requirement it satisfies. A default inside a protocol does not. */
TcType *tc_member_builder(TcContext *ctx, const AstDecl *decl, const AstAccessor *acc, StrView name) {
    TcType *builder = acc ? tc_builder_from_attrs(ctx, &acc->attrs) : NULL;
    if (!builder) builder = tc_builder_from_attrs(ctx, &decl->attrs);
    uint32_t tid = ctx->cur_owner_idx;
    if (builder || !name.len || tid >= ctx->typedef_count || ctx->typedefs[tid].kind == TC_NOM_PROTOCOL)
        return builder;
    uint32_t own = 0;
    while (own < ctx->typedefs[tid].member_count && ctx->typedefs[tid].members[own].ast_decl != decl) ++own;
    if (own == ctx->typedefs[tid].member_count) return NULL;
    const TcMemberDef have = ctx->typedefs[tid].members[own];
    return stated_builder(ctx, tid, name, &have);
}

static bool find_return(void *found, const AstStmt *s) {
    if (s->kind == STMT_RETURN) *(bool *)found = true;
    return !*(bool *)found;
}

static bool outside_closure(void *data, const AstExpr *e) {
    (void)data;
    return e->kind != EXPR_CLOSURE;
}

/* A return in a declaration further in, as in the getter of a local variable, leaves that one. */
static bool outside_declaration(void *data, const AstDecl *d) {
    (void)data, (void)d;
    return false;
}

/* An explicit return turns the transformation off. */
bool tc_body_returns(AstStmt *const *body, uint32_t count) {
    bool found = false;
    TcWalker w = {.data = &found, .enter_expr = outside_closure, .enter_stmt = find_return,
                  .enter_decl = outside_declaration};
    for (uint32_t i = 0; i < count && !found; ++i) tc_walk_stmt(&w, body[i]);
    return found;
}

/* A component is a finished value: its literals take their default types
 * without looking at the other statements. */
static TcType *settle(TcContext *ctx, TcType *ty, SrcLoc loc, unsigned depth) {
    ty = tc_resolve(ctx, ty);
    if (depth > 16u) return ty;
    switch (ty->kind) {
        case TC_TY_VAR:
            if (ctx->tvars[ty->as.var.id].lit_kind == TC_LIT_NONE) return ty;
            tc_default_literal(ctx, ty->as.var.id, loc);
            return tc_resolve(ctx, ty);
        case TC_TY_OPTIONAL: case TC_TY_ARRAY: case TC_TY_SET:
            (void)settle(ctx, ty->as.inner, loc, depth + 1u);
            break;
        case TC_TY_DICT:
            (void)settle(ctx, ty->as.dict.key, loc, depth + 1u);
            (void)settle(ctx, ty->as.dict.val, loc, depth + 1u);
            break;
        case TC_TY_TUPLE:
            for (uint32_t i = 0; i < ty->as.tuple.count; ++i)
                (void)settle(ctx, ty->as.tuple.elems[i].type, loc, depth + 1u);
            break;
        case TC_TY_NOMINAL:
            for (uint32_t i = 0; i < ty->as.nominal.type_arg_count; ++i)
                (void)settle(ctx, ty->as.nominal.type_args[i], loc, depth + 1u);
            break;
        default: break;
    }
    return tc_plain_optional(ctx, ty);
}

static bool unknown_builder(const TcType *builder) {
    return builder->kind == TC_TY_ERROR;
}

/* Does the builder declare this method, with that first label if given? */
static bool supports(TcContext *ctx, TcType *builder, const char *name, const char *label) {
    if (unknown_builder(builder)) return true;
    uint32_t tid = builder->as.nominal.type_def_idx;
    TcMemberDef ms[16];
    /* A library builder can have dozens of overloads, and the last one can be the one with this label. */
    const TcImageMembers *all = ctx->opts.image ? tc_image_members(ctx, tid, sv_from_cstr(name)) : NULL;
    uint32_t n = all ? all->count : tc_collect_members_rec(ctx, tid, sv_from_cstr(name), true, false, ms, 16, 0);
    for (uint32_t i = 0; i < n; ++i) {
        const TcMemberDef *m = all ? all->items[i] : &ms[i];
        if (m->kind == TC_MEM_FUNC && m->is_static &&
            (!label || (m->param_count && sv_eq_cstr(m->params[0].label, label)))) return true;
    }
    return false;
}

static void unsupported(TcContext *ctx, TcType *builder, SrcLoc loc) {
    if (unknown_builder(builder)) return;
    tc_diag_emit(ctx, TC_DIAG_ERROR, loc,
                 "closure containing control flow statement cannot be used with result builder '%s'",
                 tc_ty_str(ctx, builder));
}

/* The part of a table signature that repeats once per component. */
static const char *table_pack(TcContext *ctx, const TcMemberDef *m) {
    if (m->origin != TC_ORIGIN_SDK || !m->library || !ctx->opts.sdk_v2) return NULL;
    const char *types = sdk_v2_str(ctx->opts.sdk_v2, ((const SdkV2Member *)m->library)->param_types_off);
    if (!types || strncmp(types, "repeat each ", 12)) return NULL;
    for (const char *p = types + 12; *p; ++p) if (!isalnum((unsigned char)*p) && *p != '_') return NULL;
    return types;
}

/* Swift packs are written out for the number of components at hand. */
static void expand_table_pack(TcContext *ctx, TcMemberDef *m, const char *pack, uint32_t n) {
    const SdkV2Member *sm = m->library;
    const char *ret = sdk_v2_str(ctx->opts.sdk_v2, sm->return_type_off);
    size_t plen = strlen(pack), cap = strlen(ret) + 1u;
    for (const char *p = ret; (p = strstr(p, pack)); p += plen) cap += (size_t)n * 8u;
    char *text = (char *)arena_alloc(&ctx->arena, cap, 1);
    size_t len = 0;
    while (*ret) {
        if (strncmp(ret, pack, plen)) { text[len++] = *ret++; continue; }
        for (uint32_t i = 0; i < n; ++i)
            len += (size_t)snprintf(text + len, cap - len, i ? ", $%u" : "$%u", i);
        ret += plen;
    }
    text[len] = '\0';
    m->gen_params = ARENA_ALLOC_N(&ctx->arena, TcGenParamInfo, n);
    m->gen_param_count = m->param_count = n;
    m->params = tc_alloc_params(ctx, n);
    for (uint32_t i = 0; i < n; ++i) {
        m->gen_params[i].name = sv_from_cstr(tc_arena_printf(&ctx->arena, "$%u", i));
        m->gen_params[i].id = ctx->next_gen_id++;
        m->params[i] = tc_mk_p(ctx, "_", tc_mk_gen(ctx, m->gen_params[i].name, m->gen_params[i].id), false);
    }
    m->ret_type = tc_parse_sdk_type_sv(ctx, sv_make(text, (uint32_t)len), m->gen_params, n);
}

static const AstType *pack_pattern(const AstType *at) {
    while (at && at->kind == TYPE_TUPLE && at->as.tuple.elem_count == 1 && !at->as.tuple.elems[0].label.len)
        at = at->as.tuple.elems[0].type;
    return at && at->kind == TYPE_PACK_EXPANSION ? at->as.unary.inner : NULL;
}

bool tc_takes_pack(TcContext *ctx, const TcMemberDef *m) {
    if (table_pack(ctx, m)) return true;
    const AstDecl *d = m->ast_decl;
    if (!d || d->kind != DECL_FUNC) return false;
    for (uint32_t i = 0; i < d->as.func_decl.param_count; ++i)
        if (pack_pattern(d->as.func_decl.params[i].type)) return true;
    return false;
}

/* `each T` means one element here, whose parameter shares the name T. */
static AstType *without_each(TcContext *ctx, const AstType *at) {
    AstType *copy = ARENA_ALLOC(&ctx->arena, AstType);
    *copy = *at;
    if (at->kind == TYPE_PACK_ELEMENT) return without_each(ctx, at->as.unary.inner);
    if (at->kind == TYPE_OPTIONAL || at->kind == TYPE_ARRAY || at->kind == TYPE_IUO) {
        copy->as.unary.inner = without_each(ctx, at->as.unary.inner);
    } else if (at->kind == TYPE_NAMED && at->as.named.generic_arg_count) {
        copy->as.named.generic_args = ARENA_ALLOC_N(&ctx->arena, AstType *, at->as.named.generic_arg_count);
        for (uint32_t i = 0; i < at->as.named.generic_arg_count; ++i)
            copy->as.named.generic_args[i] = without_each(ctx, at->as.named.generic_args[i]);
    }
    return copy;
}

static TcType *pack_element(TcContext *ctx, const AstType *pattern, StrView pack, uint32_t id) {
    TcGenParamInfo one = {.name = pack, .id = id};
    uint32_t saved = tc_push_gen_params(ctx, &one, 1);
    TcType *ty = tc_resolve_ast_type(ctx, without_each(ctx, pattern));
    tc_pop_gen_params(ctx, saved);
    return ty;
}

static bool expand_source_pack(TcContext *ctx, TcMemberDef *m, uint32_t n) {
    const AstDecl *d = m->ast_decl;
    if (!d || d->kind != DECL_FUNC || d->as.func_decl.param_count != 1) return false;
    const AstType *pattern = pack_pattern(d->as.func_decl.params[0].type);
    if (!pattern) return false;
    m->ret_type = tc_mk_error(ctx);
    TcGenParamInfo *gens = ARENA_ALLOC_N(&ctx->arena, TcGenParamInfo, n + 1u);
    const AstGenericClause *g = &d->as.func_decl.generics;
    StrView pack = g->param_count == 1 && g->params[0].is_pack ? g->params[0].name.name : sv_empty();
    m->params = tc_alloc_params(ctx, n);
    m->from_pack = true;
    m->param_count = n;
    for (uint32_t i = 0; i < n; ++i) {
        gens[i] = (TcGenParamInfo){.name = pack, .id = ctx->next_gen_id++,
                                   .constraint = pack.len ? g->params[0].constraint : NULL};
        m->params[i] = tc_mk_p(ctx, "_", pack.len ? pack_element(ctx, pattern, pack, gens[i].id)
                                                  : tc_mk_error(ctx), false);
    }
    m->ast_decl = NULL;
    if (!pack.len) return true;
    m->gen_params = gens;
    m->gen_param_count = n;
    const AstType *ret = d->as.func_decl.ret_type, *each = pack_pattern(ret);
    TcTupleElem *elems = ARENA_ALLOC_N(&ctx->arena, TcTupleElem, n + 1u);
    if (each) {
        for (uint32_t i = 0; i < n; ++i) elems[i].type = pack_element(ctx, each, pack, gens[i].id);
        m->ret_type = n == 0 ? tc_mk_void(ctx) : n == 1 ? elems[0].type : tc_mk_tuple(ctx, elems, n);
    } else if (ret && ret->kind == TYPE_ARRAY) {
        m->ret_type = tc_resolve_ast_type(ctx, ret);
    }
    return true;
}

/* Two overloads that differ only in when they were introduced: the older
 * one, since a program is not known to require the newest system. */
static unsigned introduced(TcContext *ctx, const TcMemberDef *m) {
    const char *v = sdk_v2_str(ctx->opts.sdk_v2, ((const SdkV2Member *)m->library)->avail_ios_off);
    return v ? (unsigned)strtoul(v, NULL, 10) : 0;
}

static TcType *call_builder(TcContext *ctx, TcType *builder, const char *name, const AstCallArg *args,
                            uint32_t n, TcType *expected, SrcLoc loc) {
    if (unknown_builder(builder)) return tc_mk_error(ctx);
    uint32_t tid = builder->as.nominal.type_def_idx, count = 0, nm;
    TcMemberDef *ms = tc_all_members(ctx, tid, sv_from_cstr(name), true, false, &nm);
    TcSpecCand *cands = TC_SCRATCH_N(ctx, TcSpecCand, nm + 1u);
    unsigned oldest = UINT32_MAX;
    for (uint32_t i = 0; i < nm; ++i)
        if (table_pack(ctx, &ms[i]) && introduced(ctx, &ms[i]) < oldest) oldest = introduced(ctx, &ms[i]);
    for (uint32_t i = 0; i < nm; ++i) {
        if (ms[i].kind != TC_MEM_FUNC) continue;
        const char *pack = table_pack(ctx, &ms[i]);
        if (pack) {
            if (n > 16u) return tc_mk_unknown(ctx);
            if (!n || introduced(ctx, &ms[i]) != oldest) continue;
            expand_table_pack(ctx, &ms[i], pack, n);
        } else {
            (void)expand_source_pack(ctx, &ms[i], n);
        }
        cands[count] = tc_member_to_cand(ctx, &ms[i], builder, tid, name);
        cands[count++].keep_open = true;
    }
    if (!count) {
        tc_diag_emit(ctx, TC_DIAG_ERROR, loc, "result builder '%s' has no static method '%s'",
                     tc_ty_str(ctx, builder), name);
        return tc_mk_error(ctx);
    }
    const AstExpr *current = ctx->current_expr;
    ctx->current_expr = NULL;
    TcType *result = tc_resolve_overload_call(ctx, name, cands, count, args, n, NULL, 0, expected, loc);
    ctx->current_expr = current;
    return tc_resolve(ctx, result);
}

/* Call the method with values of these types. */
static TcType *combine(TcContext *ctx, TcType *builder, const char *name, const char *const *labels,
                       TcType *const *types, const SrcLoc *locs, uint32_t n, TcType *expected,
                       SrcLoc loc) {
    if (unknown_builder(builder)) return tc_mk_error(ctx);
    AstCallArg *args = n ? ARENA_ALLOC_N(&ctx->arena, AstCallArg, n) : NULL;
    tc_push_scope(ctx);
    for (uint32_t i = 0; i < n; ++i) {
        AstExpr *value = ARENA_ALLOC(&ctx->arena, AstExpr);
        value->kind = EXPR_IDENT;
        value->loc = locs ? locs[i] : loc;
        value->as.ident.name = sv_from_cstr(tc_arena_printf(&ctx->arena, "$__component%u", i));
        tc_scope_add_var(ctx, value->as.ident.name, types[i], false);
        args[i].value = value;
        args[i].loc = value->loc;
        if (labels) args[i].label = sv_from_cstr(labels[i]);
    }
    TcType *result = call_builder(ctx, builder, name, args, n, expected, loc);
    tc_pop_scope(ctx);
    return result;
}

static TcType *combine_one(TcContext *ctx, TcType *builder, const char *name, const char *label,
                           TcType *type, SrcLoc loc) {
    return combine(ctx, builder, name, label ? &label : NULL, &type, NULL, 1, NULL, loc);
}

static TcType *build_components(TcContext *ctx, TcType *builder, TcType *const *parts,
                                const SrcLoc *locs, uint32_t n, SrcLoc loc) {
    static const char *const next[] = {"accumulated", "next"};
    if (!n || !supports(ctx, builder, "buildPartialBlock", "first") ||
        !supports(ctx, builder, "buildPartialBlock", "accumulated"))
        return combine(ctx, builder, "buildBlock", NULL, parts, locs, n, NULL, loc);
    TcType *all = combine_one(ctx, builder, "buildPartialBlock", "first", parts[0], locs[0]);
    for (uint32_t i = 1; i < n; ++i) {
        TcType *pair[2] = {all, parts[i]};
        all = combine(ctx, builder, "buildPartialBlock", next, pair, NULL, 2, NULL, locs[i]);
    }
    return all;
}

static TcType *build_expression(TcContext *ctx, TcType *builder, const AstExpr *e) {
    uint32_t first = ctx->deferred_count;
    TcType *ty;
    if (!unknown_builder(builder) && supports(ctx, builder, "buildExpression", NULL)) {
        AstCallArg arg = {.value = (AstExpr *)e, .loc = e->loc};
        ty = call_builder(ctx, builder, "buildExpression", &arg, 1, NULL, e->loc);
    } else {
        ty = tc_check_expr(ctx, e, unknown_builder(builder) ? tc_mk_error(ctx) : NULL, false);
    }
    tc_finish_literals(ctx, first);
    ty = settle(ctx, ty, e->loc, 0);
    TcType *own = ctx->silent ? ty : tc_expr_type(ctx, e);
    if (own && own->kind == TC_TY_PRIM && own->as.prim == TC_PRIM_NEVER) ctx->init_flow.dead = true;
    return ty;
}

/* Called for every statement list while a control statement is checked. */
bool tc_build_arm(TcContext *ctx, AstStmt *const *body, uint32_t count) {
    struct TcBuild *b = ctx->building;
    for (uint32_t i = 0; count && i < b->arm_count; ++i) {
        TcBuildArm *arm = &b->arms[i];
        if (arm->body != body || arm->count != count) continue;
        ctx->building = NULL;
        arm->type = build_block(ctx, b->builder, body, count, b->loc);
        ctx->building = b;
        return true;
    }
    return false;
}

static bool checks_availability(const AstStmt *s) {
    for (uint32_t i = 0; i < s->as.if_stmt.cond_count; ++i)
        if (s->as.if_stmt.conds[i].kind == COND_AVAILABILITY) return true;
    return false;
}

/* The arms form the leaves of a balanced tree of two-way choices, and each
 * value is wrapped once for every choice on the way to its leaf. */
static TcType *join_arms(TcContext *ctx, TcType *builder, TcBuildArm *arms, uint32_t n, SrcLoc loc) {
    if (n > 1 && !supports(ctx, builder, "buildEither", "first")) {
        unsupported(ctx, builder, loc);
        return tc_mk_error(ctx);
    }
    TcType *result = NULL;
    for (uint32_t i = 0; i < n; ++i) {
        TcType *ty = arms[i].type;
        for (uint32_t path = i, last = n - 1u; last; path >>= 1, last >>= 1) {
            if (path == last && !(last & 1u)) continue;
            ty = combine_one(ctx, builder, "buildEither", path & 1u ? "second" : "first", ty, loc);
        }
        if (!result) {
            result = ty;
            continue;
        }
        uint32_t mark = tc_trail_mark(ctx);
        if (tc_unify(ctx, ty, result, NULL)) continue;
        tc_trail_rollback(ctx, mark);
        tc_diag_emit(ctx, TC_DIAG_ERROR, loc, "branches have mismatching types '%s' and '%s'",
                     tc_ty_str(ctx, result), tc_ty_str(ctx, ty));
        return tc_mk_error(ctx);
    }
    return result ? tc_resolve(ctx, result) : tc_mk_error(ctx);
}

static TcType *build_control(TcContext *ctx, TcType *builder, const AstStmt *s) {
    struct TcBuild build = {.builder = builder, .loc = s->loc}, *outer = ctx->building;
    bool optional = false, available = false;
    if (s->kind == STMT_IF) {
        const AstStmt *last = s;
        uint32_t n = 1;
        for (; last->as.if_stmt.else_if; last = last->as.if_stmt.else_if) ++n;
        optional = !last->as.if_stmt.else_count;
        if (!optional) ++n;
        build.arms = ARENA_ALLOC_N(&ctx->arena, TcBuildArm, n);
        for (const AstStmt *i = s; i; i = i->as.if_stmt.else_if)
            build.arms[build.arm_count++] = (TcBuildArm){i->as.if_stmt.then_body, i->as.if_stmt.then_count, NULL};
        if (!optional)
            build.arms[build.arm_count++] = (TcBuildArm){last->as.if_stmt.else_body, last->as.if_stmt.else_count, NULL};
        available = supports(ctx, builder, "buildLimitedAvailability", NULL);
    } else if (s->kind == STMT_SWITCH) {
        build.arms = ARENA_ALLOC_N(&ctx->arena, TcBuildArm, s->as.switch_stmt.case_count + 1u);
        for (uint32_t i = 0; i < s->as.switch_stmt.case_count; ++i) {
            const AstSwitchCase *c = &s->as.switch_stmt.cases[i];
            if (c->if_config || c->directive) continue;
            build.arms[build.arm_count++] = (TcBuildArm){c->stmts, c->stmt_count, NULL};
        }
    } else if (s->kind == STMT_FOR_IN) {
        build.arms = ARENA_ALLOC(&ctx->arena, TcBuildArm);
        build.arms[build.arm_count++] = (TcBuildArm){s->as.for_in.body, s->as.for_in.body_count, NULL};
    } else {
        build.arms = ARENA_ALLOC(&ctx->arena, TcBuildArm);
        build.arms[build.arm_count++] = (TcBuildArm){s->as.do_stmt.body, s->as.do_stmt.body_count, NULL};
    }
    ctx->building = &build;
    tc_check_stmt(ctx, s);
    ctx->building = outer;
    /* Empty bodies are not visited. */
    const AstStmt *branch = s->kind == STMT_IF ? s : NULL;
    for (uint32_t i = 0; i < build.arm_count; ++i) {
        TcBuildArm *arm = &build.arms[i];
        if (!arm->type) arm->type = arm->count ? tc_mk_error(ctx) : build_components(ctx, builder, NULL, NULL, 0, s->loc);
        if (branch && available && checks_availability(branch))
            arm->type = combine_one(ctx, builder, "buildLimitedAvailability", NULL, arm->type, s->loc);
        if (branch) branch = branch->as.if_stmt.else_if;
    }
    if (s->kind == STMT_DO) return build.arms[0].type;
    if (s->kind == STMT_FOR_IN) {
        if (!supports(ctx, builder, "buildArray", NULL)) {
            unsupported(ctx, builder, s->loc);
            return tc_mk_error(ctx);
        }
        return combine_one(ctx, builder, "buildArray", NULL, tc_mk_array(ctx, build.arms[0].type), s->loc);
    }
    TcType *value = join_arms(ctx, builder, build.arms, build.arm_count, s->loc);
    if (!optional) return value;
    const char *name = supports(ctx, builder, "buildOptional", NULL) ? "buildOptional" : "buildIf";
    if (!supports(ctx, builder, name, NULL)) {
        unsupported(ctx, builder, s->loc);
        return tc_mk_error(ctx);
    }
    return combine_one(ctx, builder, name, NULL, tc_mk_opt(ctx, value), s->loc);
}

/* The component of a statement, or NULL if it has none. */
static TcType *build_statement(TcContext *ctx, TcType *builder, const AstStmt *s) {
    switch (s->kind) {
        case STMT_EXPR: return build_expression(ctx, builder, s->as.expr);
        case STMT_IF: case STMT_SWITCH: case STMT_FOR_IN: return build_control(ctx, builder, s);
        case STMT_DO:
            if (!s->as.do_stmt.catch_count) return build_control(ctx, builder, s);
            break;
        case STMT_DECL: case STMT_THROW: case STMT_IF_CONFIG:
            tc_check_stmt(ctx, s);
            return NULL;
        default: break;
    }
    unsupported(ctx, builder, s->loc);
    tc_check_stmt(ctx, s);
    return tc_mk_error(ctx);
}

static TcType *build_block(TcContext *ctx, TcType *builder, AstStmt *const *body, uint32_t count,
                           SrcLoc loc) {
    TcType **parts = count ? ARENA_ALLOC_N(&ctx->arena, TcType *, count) : NULL;
    SrcLoc *locs = count ? ARENA_ALLOC_N(&ctx->arena, SrcLoc, count) : NULL;
    TcSymbol *outer = ctx->init_flow.active;
    uint32_t n = 0;
    for (uint32_t i = 0; i < count; ++i) {
        TcType *part = body[i] ? build_statement(ctx, builder, body[i]) : NULL;
        if (!part) continue;
        locs[n] = body[i]->kind == STMT_EXPR ? body[i]->as.expr->loc : body[i]->loc;
        parts[n++] = part;
    }
    ctx->init_flow.active = outer;
    return build_components(ctx, builder, parts, locs, n, loc);
}

TcType *tc_check_builder_body(TcContext *ctx, TcType *builder, AstStmt *const *body,
                              uint32_t count, TcType *expected, SrcLoc loc) {
    struct TcBuild *outer = ctx->building;
    ctx->building = NULL;
    TcType *ty = build_block(ctx, builder, body, count, loc);
    if (!unknown_builder(builder) && supports(ctx, builder, "buildFinalResult", NULL))
        ty = combine(ctx, builder, "buildFinalResult", NULL, &ty, NULL, 1, expected, loc);
    ctx->building = outer;
    return ty;
}
