#define _POSIX_C_SOURCE 200809L

#include "typecheck_internal.h"

/* Whether values of a type can be shared by code that runs at the same time. What the library says
 * about its types is not complete, so there the only answers are yes and not known. */

typedef struct Question {
    TcContext *ctx;
    TcIsolationMap *map;
} Question;

static TcEffect ask(const Question *q, TcType *t, bool written);

/* All parts have to be Sendable. */
static TcEffect both(TcEffect a, TcEffect b) {
    if (a == TC_EFFECT_NO || b == TC_EFFECT_NO) return TC_EFFECT_NO;
    return a == TC_EFFECT_YES ? b : TC_EFFECT_UNKNOWN;
}

/* Attributes that say nothing about sharing. Any other can be a macro that adds a conformance. */
static bool plain_attributes(const AstAttrList *attrs) {
    static const char *const known[] = {"@available", "@frozen", "@objc", "@dynamicMemberLookup", "@propertyWrapper"};
    for (uint32_t i = 0; i < attrs->count; ++i) {
        bool found = false;
        for (size_t k = 0; k < sizeof(known) / sizeof(known[0]); ++k)
            found |= sv_eq_cstr(attrs->items[i].name, known[k]);
        if (!found) return false;
    }
    return true;
}

static bool is_frozen(const AstDecl *d) {
    for (uint32_t i = 0; i < d->attrs.count; ++i)
        if (sv_eq_cstr(d->attrs.items[i].name, "@frozen")) return true;
    return false;
}

/* What the types and protocols say that a declaration names. */
static TcEffect ask_inherited(const Question *q, uint32_t tid) {
    TcContext *ctx = q->ctx;
    /* `extension Box: Sendable where Value: Sendable`, or another protocol that may ask for it. */
    bool open = ctx->typedefs[tid].conditional != NULL;
    for (uint32_t i = 0; i < ctx->typedefs[tid].inherit_count; ++i) {
        StrView name = ctx->typedefs[tid].inherits[i];
        /* A conformance can depend on the generic arguments. */
        if (sv_eq_cstr(name, "Sendable")) return ctx->typedefs[tid].gen_param_count ? TC_EFFECT_UNKNOWN : TC_EFFECT_YES;
        uint32_t next = tc_find_typedef_idx(ctx, name);
        if (next == TC_NO_INDEX) next = tc_sdk_find_and_register_type(ctx, sv_empty(), name);
        if (next == TC_NO_INDEX) {
            open = true;
        } else if (ctx->typedefs[next].kind == TC_NOM_PROTOCOL) {
            if (tc_demands_sendable(ctx, next)) return TC_EFFECT_YES;
        } else if (ctx->typedefs[next].kind == TC_NOM_CLASS && ctx->typedefs[next].ast_decl) {
            TcEffect parent = ask(q, tc_mk_nominal(ctx, sv_empty(), name, NULL, 0, next), true);
            if (parent == TC_EFFECT_YES) return parent;
            open |= parent == TC_EFFECT_UNKNOWN;
        } else if (!(ctx->typedefs[next].kind == TC_NOM_STRUCT && ctx->typedefs[tid].kind == TC_NOM_ENUM)) {
            open = true; /* not the raw type of an enum */
        }
    }
    return open ? TC_EFFECT_UNKNOWN : TC_EFFECT_NO;
}

/* A struct or enum is Sendable without saying so if everything in it is. */
static TcEffect ask_members(const Question *q, uint32_t tid) {
    TcContext *ctx = q->ctx;
    TcEffect all = TC_EFFECT_YES;
    for (uint32_t i = 0; i < ctx->typedefs[tid].member_count && all != TC_EFFECT_NO; ++i) {
        const TcMemberDef m = ctx->typedefs[tid].members[i];
        if (m.kind == TC_MEM_CASE) {
            for (uint32_t p = 0; p < m.param_count && m.params; ++p) all = both(all, ask(q, m.params[p].type, true));
        } else if ((m.kind == TC_MEM_VAR || m.kind == TC_MEM_LET) && !m.is_static) {
            if (!m.ast_decl) return TC_EFFECT_UNKNOWN;
            if (!tc_is_stored(m.ast_decl) || (m.ast_decl->mods & MOD_NONISOLATED)) continue;
            if (m.wrapping || m.ast_decl->attrs.count) all = both(all, TC_EFFECT_UNKNOWN);
            else all = both(all, ask(q, m.type, false));
        }
    }
    return all;
}

static TcEffect ask_nominal(const Question *q, TcType *t) {
    TcContext *ctx = q->ctx;
    uint32_t tid = t->as.nominal.type_def_idx;
    if (tid >= ctx->typedef_count) return TC_EFFECT_UNKNOWN;
    const AstDecl *d = ctx->typedefs[tid].ast_decl;
    TcNomKind kind = ctx->typedefs[tid].kind;
    if (!d || ctx->typedefs[tid].is_from_sdk || ctx->typedefs[tid].is_from_rmod || ctx->typedefs[tid].is_builtin ||
        ctx->typedefs[tid].part_count || kind == TC_NOM_TYPEALIAS) {
        for (uint32_t i = 0; i < t->as.nominal.type_arg_count; ++i)
            if (ask(q, t->as.nominal.type_args[i], true) != TC_EFFECT_YES) return TC_EFFECT_UNKNOWN;
        return tc_check_type_conforms(ctx, t, sv_from_cstr("Sendable"), 0) ? TC_EFFECT_YES : TC_EFFECT_UNKNOWN;
    }
    if (d->kind == DECL_ACTOR) return TC_EFFECT_YES;
    TcIsolation isolation = tc_declared_isolation(ctx, q->map, d);
    if (isolation.kind == TC_ISOLATION_GLOBAL_ACTOR || isolation.kind == TC_ISOLATION_ACTOR) return TC_EFFECT_YES;
    if (isolation.kind != TC_ISOLATION_NONE || !plain_attributes(&d->attrs)) return TC_EFFECT_UNKNOWN;
    uint8_t answer = TC_EFFECT_UNKNOWN;
    const TcOnceState known = tc_once_known(ctx, &ctx->sendable, tid, &answer);
    if (known == TC_ONCE_AROUND) return TC_EFFECT_YES; /* a type inside itself adds nothing */
    if (known == TC_ONCE_KNOWN) return (TcEffect)answer;
    const TcOnceStep step = tc_once_begin(ctx, &ctx->sendable, tid);
    TcEffect said = ask_inherited(q, tid);
    if (said == TC_EFFECT_NO && kind != TC_NOM_CLASS && kind != TC_NOM_PROTOCOL) {
        if (!(d->mods & (MOD_PUBLIC | MOD_OPEN)) || is_frozen(d)) said = ask_members(q, tid);
        else if (ctx->typedefs[tid].parent || ctx->typedefs[tid].is_local) said = TC_EFFECT_UNKNOWN;
    }
    tc_once_end(ctx, &ctx->sendable, &step, (uint8_t)said,
                  said == TC_EFFECT_YES ? TC_ONCE_YES : said == TC_EFFECT_NO ? TC_ONCE_NO : TC_ONCE_UNKNOWN);
    return said;
}

static TcEffect ask(const Question *q, TcType *t, bool written) {
    t = t ? tc_unwrap_alias(q->ctx, tc_resolve(q->ctx, t)) : NULL;
    if (!t) return TC_EFFECT_UNKNOWN;
    if (t->exist & TC_EXIST_SENDABLE) return TC_EFFECT_YES;
    switch (t->kind) {
        case TC_TY_PRIM: return TC_EFFECT_YES;
        case TC_TY_OPTIONAL: case TC_TY_ARRAY: case TC_TY_SET: return ask(q, t->as.inner, written);
        case TC_TY_DICT: return both(ask(q, t->as.dict.key, written), ask(q, t->as.dict.val, written));
        case TC_TY_TUPLE: {
            TcEffect all = TC_EFFECT_YES;
            for (uint32_t i = 0; i < t->as.tuple.count; ++i) all = both(all, ask(q, t->as.tuple.elems[i].type, written));
            return all;
        }
        case TC_TY_FUNC:
            if (t->as.func.is_sendable || t->as.func.is_main_actor || t->as.func.global_actor) return TC_EFFECT_YES;
            /* The inferred type of a function that is named does not keep that it is Sendable. */
            return written ? TC_EFFECT_NO : TC_EFFECT_UNKNOWN;
        case TC_TY_ANY: return t->exist & ~TC_EXIST_ANY_OBJECT ? TC_EFFECT_UNKNOWN : TC_EFFECT_NO;
        case TC_TY_NOMINAL: return ask_nominal(q, t);
        default: return TC_EFFECT_UNKNOWN;
    }
}

/* `written` says that the type is spelled out in the source and not inferred. */
TcEffect tc_sendable(TcContext *ctx, TcIsolationMap *map, TcType *type, bool written) {
    Question q = {ctx, map};
    return ask(&q, type, written);
}

/* Sendable itself, or a protocol of the sources that inherits it. */
static bool asks_for_sendable(TcContext *ctx, StrView name, unsigned depth) {
    if (sv_eq_cstr(name, "Sendable")) return true;
    uint32_t tid = tc_find_typedef_idx(ctx, name);
    if (depth > 8u || tid == TC_NO_INDEX || ctx->typedefs[tid].kind != TC_NOM_PROTOCOL || !ctx->typedefs[tid].ast_decl) return false;
    for (uint32_t i = 0; i < ctx->typedefs[tid].inherit_count; ++i)
        if (asks_for_sendable(ctx, ctx->typedefs[tid].inherits[i], depth + 1u)) return true;
    return false;
}

/* `Sendable` in the declaration of a type is a promise that its storage has to keep. */
void tc_check_sendable_type(TcContext *ctx, TcIsolationMap *map, const AstDecl *d, uint32_t tid) {
    if (tid >= ctx->typedef_count || (d->kind != DECL_STRUCT && d->kind != DECL_ENUM && d->kind != DECL_CLASS)) return;
    bool promised = false, direct = false, unchecked = false;
    for (uint32_t i = 0; i < d->as.type_decl.inherit_count; ++i) {
        const AstType *t = d->as.type_decl.inherits[i];
        bool plain = t && t->kind == TYPE_NAMED && !t->as.named.base;
        direct |= plain && sv_eq_cstr(t->as.named.name.name, "Sendable");
        promised |= plain && asks_for_sendable(ctx, t->as.named.name.name, 0);
        unchecked |= t && t->kind == TYPE_ATTRIBUTED;
    }
    /* An extension can take the promise over with `@unchecked`. */
    for (uint32_t i = 0; !direct && i < ctx->typedefs[tid].inherit_count; ++i)
        unchecked |= sv_eq_cstr(ctx->typedefs[tid].inherits[i], "Sendable");
    if (!promised || unchecked || !plain_attributes(&d->attrs) || tc_declared_isolation(ctx, map, d).kind != TC_ISOLATION_NONE) return;
    Question q = {ctx, map};
    StrView type = ctx->typedefs[tid].name;
    if (d->kind == DECL_CLASS && !(d->mods & MOD_FINAL))
        tc_diag_emit(ctx, TC_DIAG_ERROR, d->loc, "non-final class '%.*s' cannot conform to the 'Sendable' protocol",
                     (int)type.len, type.ptr);
    for (uint32_t i = 0; i < ctx->typedefs[tid].inherit_count && d->kind == DECL_CLASS; ++i) {
        uint32_t next = tc_find_typedef_idx(ctx, ctx->typedefs[tid].inherits[i]);
        if (next == TC_NO_INDEX || ctx->typedefs[next].kind != TC_NOM_CLASS || !ctx->typedefs[next].ast_decl) continue;
        TcType *parent = tc_mk_nominal(ctx, sv_empty(), ctx->typedefs[next].name, NULL, 0, next);
        if (ask(&q, parent, true) == TC_EFFECT_NO)
            tc_diag_emit(ctx, TC_DIAG_ERROR, d->loc, "class '%.*s' cannot conform to the 'Sendable' protocol",
                         (int)type.len, type.ptr);
    }
    for (uint32_t i = 0; i < ctx->typedefs[tid].member_count; ++i) {
        const TcMemberDef m = ctx->typedefs[tid].members[i];
        if (!m.ast_decl || m.is_static) continue;
        if (m.kind == TC_MEM_CASE) {
            for (uint32_t p = 0; p < m.param_count && m.params; ++p)
                if (ask(&q, m.params[p].type, true) == TC_EFFECT_NO)
                    tc_diag_emit(ctx, TC_DIAG_ERROR, m.ast_decl->loc,
                                 "associated value '%.*s' of 'Sendable'-conforming enum has non-Sendable type '%s'",
                                 (int)m.name.len, m.name.ptr, tc_ty_str(ctx, m.params[p].type));
        } else if ((m.kind == TC_MEM_VAR || m.kind == TC_MEM_LET) && tc_is_stored(m.ast_decl) && !m.wrapping &&
                   !m.ast_decl->attrs.count && !(m.ast_decl->mods & MOD_NONISOLATED)) {
            if (d->kind == DECL_CLASS && m.kind == TC_MEM_VAR)
                tc_diag_emit(ctx, TC_DIAG_ERROR, m.ast_decl->loc,
                             "stored property '%.*s' of 'Sendable'-conforming class is mutable", (int)m.name.len, m.name.ptr);
            else if (ask(&q, m.type, m.ast_decl->as.var_decl.bindings[0].type != NULL) == TC_EFFECT_NO)
                tc_diag_emit(ctx, TC_DIAG_ERROR, m.ast_decl->loc,
                             "stored property '%.*s' of a 'Sendable'-conforming type has non-Sendable type '%s'",
                             (int)m.name.len, m.name.ptr, tc_ty_str(ctx, m.type));
        }
    }
}
