#define _POSIX_C_SOURCE 200809L

#include "typecheck_image.h"
#include "typecheck_internal.h"

/* Can a place be changed here, and if not, what stands in the way? There are five ways to change one: `=`, an operator such as
 * `+=`, `&`, a mutating method and a mutating getter. The stock compiler starts each error with words for the way and ends it
 * with words for the obstacle, so the search for the obstacle does not know the way, except in an init: there a `let` may
 * get its value from `=`, and from nothing else. How often it may is a question for the flow of the function. */

/* What stands in the way. Without `what` it is no storage at all, and only its type can be told. */
typedef struct Obstacle {
    StrView name;                  /* empty: `what` needs none */
    const char *what;
    bool is_function;
} Obstacle;

typedef struct Search {
    TcContext *ctx;
    TcPlaceUse use;
    const AstExpr *target;         /* the whole value being assigned */
    Obstacle found;
    const AstExpr *getter;         /* reads through a mutating getter, and already that cannot be done */
} Search;

static const char LET[] = "is a 'let' constant", GET_ONLY[] = "is a get-only property", IMMUTABLE[] = "is immutable",
                  RETURNS[] = "returns immutable value", HIDDEN[] = "setter is inaccessible";

static bool blocked(Search *s, StrView name, const char *what) {
    s->found = (Obstacle){.name = name, .what = what};
    return false;
}

static bool blocked_by_function(Search *s, StrView name, const char *what) {
    s->found = (Obstacle){.name = name, .what = what, .is_function = true};
    return false;
}

static const AstExpr *bare(const AstExpr *e) {
    while (e->kind == EXPR_TUPLE && e->as.tuple.elem_count == 1 && !e->as.tuple.elems[0].label.len) e = e->as.tuple.elems[0].value;
    return e;
}

static TcType *plain(TcContext *ctx, TcType *type) { return type ? tc_unwrap_alias(ctx, tc_resolve(ctx, type)) : NULL; }

/* The type under the member `name`. Inside `a?.b` it is what the optional holds, and so it is behind a T!, unless Optional
 * itself has the member. */
static TcType *type_under(TcContext *ctx, const AstExpr *base, StrView name) {
    TcType *type = plain(ctx, tc_expr_type(ctx, base));
    if (!type || type->kind != TC_TY_OPTIONAL) return type;
    if (tc_expr_has_optional_chain(ctx, base)) return plain(ctx, type->as.inner);
    if (!type->implicit_unwrap) return type;
    TcMemberDef member;
    const bool has = ctx->opts.image && tc_collect_members_rec(ctx, tc_get_type_def_for_type(ctx, type), name, false, true, &member, 1, 0);
    return has ? type : plain(ctx, type->as.inner);
}

static uint32_t owner_of(const TcDeclRef *ref) { return ref && ref->owner_type ? ref->owner_type - 1u : TC_NO_INDEX; }

/* A member that `owner` declares belongs to an object, so that the variable with the object stays as it is. What is not known
 * counts as one, since it proves nothing. A protocol that values can have too changes the variable even if it holds an object. */
static bool of_object(TcContext *ctx, uint32_t owner, const TcType *base) {
    if (owner >= ctx->typedef_count) {
        if (!base) return true;
        if (base->kind != TC_TY_NOMINAL) return base->kind == TC_TY_METATYPE || base->kind == TC_TY_ERROR || base->kind == TC_TY_VAR ||
                                                base->kind == TC_TY_GEN_PARAM;
        owner = base->as.nominal.type_def_idx;
        if (owner >= ctx->typedef_count) return true;
    }
    const TcNomKind kind = ctx->typedefs[owner].kind;
    if (kind == TC_NOM_STRUCT || kind == TC_NOM_ENUM) return false;
    if (kind != TC_NOM_PROTOCOL) return true;
    if (!ctx->opts.image) return tc_sets_object(ctx, owner + 1u);
    return tc_image_is_object(ctx, owner) != TC_IMAGE_NO;
}

/* ---- Properties ---- */

/* A place that is changed names the requirement that has a setter. */
static void use_setter(TcContext *ctx, const AstExpr *expr, TcMemberDef *m) {
    if (!m->settable_twin) return;
    TcMemberDef twin = *m->settable_twin;
    *m = twin;
    if (ctx->silent) return;
    tc_record_decl(ctx, expr, tc_member_ref(ctx, m));
    TcCallResolution *call = tc_ensure_expr_slot(ctx, expr)->call;
    if (call) call->declaration = m->ast_decl;
}

/* The property that `name` means in the type `tid`, as far as its reference tells; of several the one that allows most. */
static bool find_property(TcContext *ctx, const AstExpr *expr, uint32_t tid, StrView name, bool on_type, TcMemberDef *out) {
    const TcDeclRef *ref = tc_expr_decl(ctx, expr);
    const AstDecl *decl = ref && ref->kind == TC_REF_PROPERTY ? ref->declaration : NULL;
    TcMemberDef ms[TC_MAX_OVERLOAD_CANDS];
    const uint32_t n = tc_collect_members_rec(ctx, tid, name, on_type, !on_type, ms, TC_MAX_OVERLOAD_CANDS, 0);
    bool found = false;
    TcIndexAccess best = TC_INDEX_GET;
    for (uint32_t i = 0; i < n; ++i) {
        const bool is_it = decl && ms[i].ast_decl == decl;
        if (ms[i].may_be_property) { *out = ms[i]; return true; }
        if (ms[i].kind != TC_MEM_VAR && ms[i].kind != TC_MEM_LET) continue;
        use_setter(ctx, expr, &ms[i]);
        const TcIndexAccess access = ms[i].kind == TC_MEM_LET ? TC_INDEX_GET : tc_property_access(ctx, &ms[i], tid);
        if (!found || is_it || access > best) { *out = ms[i]; best = access; }
        found = true;
        if (is_it) break;
    }
    return found;
}

/* `private(set)` reaches as far as the type, what is nested in it, and its extensions in the same file. */
static bool setter_is_hidden(const TcContext *ctx, const TcMemberDef *m) {
    const AstDecl *d = m->ast_decl;
    if (!d || d->kind != DECL_VAR || !(d->mods & (MOD_PRIVATE_SET | MOD_FILEPRIV_SET)) || m->owner_type_idx >= ctx->typedef_count) return false;
    if (m->file != ctx->cur_file) return true;
    if (d->mods & MOD_FILEPRIV_SET) return false;
    if (ctx->cur_owner_idx >= ctx->typedef_count) return true;
    const StrView owner = ctx->typedefs[m->owner_type_idx].name, here = ctx->typedefs[ctx->cur_owner_idx].name;
    return here.len < owner.len || memcmp(here.ptr, owner.ptr, owner.len) != 0 || (here.len > owner.len && here.ptr[owner.len] != '.');
}

static bool getter_mutates(const AstDecl *d, StrView name) {
    if (d->mods & MOD_LAZY) return true;
    const AstAccessor *accessors = d->kind == DECL_SUBSCRIPT ? d->as.func_decl.accessors : NULL;
    uint32_t count = d->kind == DECL_SUBSCRIPT ? d->as.func_decl.accessor_count : 0;
    for (uint32_t b = 0; d->kind == DECL_VAR && b < d->as.var_decl.binding_count; ++b) {
        const AstPatternBinding *pb = &d->as.var_decl.bindings[b];
        if (!pb->pattern || pb->pattern->kind != PAT_IDENT || !sv_eq(pb->pattern->as.ident.name, name)) continue;
        accessors = pb->accessors;
        count = pb->accessor_count;
    }
    for (uint32_t i = 0; i < count; ++i)
        if (tc_accessor_reads(&accessors[i]) && tc_accessor_mutates(&accessors[i])) return true;
    return false;
}

/* A `let` of the type whose init this is, reached through self. */
static bool may_get_value(const Search *s, const AstExpr *property, const TcMemberDef *m, bool direct) {
    const TcContext *ctx = s->ctx;
    if (s->use != TC_PLACE_SET || !direct || !ctx->in_init || ctx->in_closure || m->is_static ||
        m->owner_type_idx != ctx->cur_owner_idx) return false;
    if (ctx->opts.flow_elsewhere) return true;
    /* A tuple element has its own initialization. A setter or subscript of a
     * stored value needs to mutate the already initialized property. */
    if (m->has_init_expr) return false;
    const AstExpr *target = s->target;
    while (target != property) {
        const TcDeclRef *part = tc_expr_decl(ctx, target);
        if (!part || part->kind != TC_REF_TUPLE_ELEMENT || target->kind != EXPR_MEMBER) return false;
        target = bare(target->as.member.base);
    }
    return true;
}

static bool can_change(Search *s, const AstExpr *e, bool direct);

/* `self`, written or left out, is what changes. In a class it never can: a variable holds the object. */
static bool can_change_self(Search *s) {
    const TcContext *ctx = s->ctx;
    const bool typed = ctx->cur_owner_idx < ctx->typedef_count && ctx->cur_self_type;
    if (!typed) return true;
    const TcNomKind kind = ctx->typedefs[ctx->cur_owner_idx].kind;
    const bool is_object = kind == TC_NOM_CLASS || kind == TC_NOM_ACTOR || ctx->cur_self_type->kind == TC_TY_METATYPE;
    return (!is_object && (ctx->in_mutating || ctx->in_init)) || blocked(s, sv_from_cstr("self"), IMMUTABLE);
}

/* The property `m` that `e` names in the type `tid`. `base`: NULL if self is left out. */
static bool property(Search *s, const AstExpr *e, const TcMemberDef *m, uint32_t tid, const AstExpr *base, const TcType *type, bool direct) {
    TcContext *ctx = s->ctx;
    const StrView name = base ? e->as.member.member.name : e->as.ident.name;
    if (m->may_be_property) return true;
    if (m->kind == TC_MEM_LET) return ((!base || bare(base)->kind == EXPR_SELF) && may_get_value(s, e, m, direct)) || blocked(s, name, LET);
    const TcIndexAccess access = tc_property_access(ctx, m, tid);
    if (access == TC_INDEX_GET) return blocked(s, name, GET_ONLY);
    if (setter_is_hidden(ctx, m)) return blocked(s, name, HIDDEN);
    if (access == TC_INDEX_REF_SET || of_object(ctx, m->owner_type_idx, type)) return true;
    if (base ? can_change(s, base, direct) : can_change_self(s)) return true;
    if (!s->getter && m->ast_decl && getter_mutates(m->ast_decl, name)) s->getter = e;
    return false;
}

/* `x = ...` where x is a member of the type around. */
static bool own_member(Search *s, const AstExpr *e, bool direct) {
    TcContext *ctx = s->ctx;
    const uint32_t tid = ctx->cur_owner_idx;
    if (tid >= ctx->typedef_count || !ctx->cur_self_type) return true;
    TcMemberDef m;
    if (find_property(ctx, e, tid, e->as.ident.name, ctx->cur_self_type->kind == TC_TY_METATYPE, &m)) return property(s, e, &m, tid, NULL, NULL, direct);
    const TcDeclRef *ref = tc_expr_decl(ctx, e);
    if (ref && ref->kind == TC_REF_METHOD) return blocked_by_function(s, e->as.ident.name, "is a method");
    return true;                                             /* already diagnosed as undeclared, or a type around has it */
}

/* Found through subscript(dynamicMember:). The stock compiler names the variable in front, also when that is not to blame. */
static bool dynamic_member(Search *s, const AstExpr *base, const TcDeclRef *ref, TcType *type, bool direct) {
    TcContext *ctx = s->ctx;
    const TcIndexAccess access = ref->declaration ? tc_subscript_access(ctx, type, ref->declaration, ref->owner_type) : TC_INDEX_REF_SET;
    if (access == TC_INDEX_REF_SET || (access == TC_INDEX_SET && of_object(ctx, owner_of(ref), type))) return true;
    if (!can_change(s, base, direct)) return false;
    if (access == TC_INDEX_SET) return true;
    const AstExpr *variable = bare(base);
    return variable->kind == EXPR_IDENT ? blocked(s, variable->as.ident.name, IMMUTABLE) : blocked(s, sv_empty(), "subscript is get-only");
}

static bool member(Search *s, const AstExpr *e, bool direct) {
    TcContext *ctx = s->ctx;
    const AstExpr *base = e->as.member.base;
    const StrView name = e->as.member.member.name;
    TcType *type = base ? type_under(ctx, base, name) : NULL;
    if (!type) return true;
    if (type->kind == TC_TY_TUPLE) return can_change(s, base, direct);
    const TcDeclRef *ref = tc_expr_decl(ctx, e);
    if (ref && ref->kind == TC_REF_SUBSCRIPT) return dynamic_member(s, base, ref, type, direct);
    if (ref && ref->kind == TC_REF_METHOD) return blocked_by_function(s, name, "is a method");
    const bool on_type = type->kind == TC_TY_METATYPE;
    TcType *owner = on_type ? plain(ctx, type->as.inner) : type;
    const uint32_t tid = tc_get_type_def_for_type(ctx, owner);
    TcMemberDef m;
    if (tid != TC_NO_INDEX && find_property(ctx, e, tid, name, on_type, &m)) {
        if (!m.may_be_property && tc_type_is_boxed(ctx, owner, &m)) return blocked(s, name, IMMUTABLE);
        return property(s, e, &m, tid, base, type, direct);
    }
    /* The members of a generic parameter are found through its protocols, which the reference tells. */
    if (type->kind != TC_TY_GEN_PARAM || !ref || ref->kind != TC_REF_PROPERTY || ref->is_static) return true;
    if (!ref->is_settable) return blocked(s, name, GET_ONLY);
    return of_object(ctx, owner_of(ref), type) || can_change(s, base, direct);
}

/* ---- Subscripts ---- */

static const AstDecl *settable_subscript(TcContext *ctx, const AstExpr *expr, TcType *base, const AstDecl *decl) {
    TcMemberDef ms[TC_MAX_OVERLOAD_CANDS];
    uint32_t tid = decl && ctx->opts.image ? tc_get_type_def_for_type(ctx, base) : TC_NO_INDEX;
    uint32_t n = tc_collect_members_rec(ctx, tid, sv_from_cstr("subscript"), false, true, ms, TC_MAX_OVERLOAD_CANDS, 0);
    for (uint32_t i = 0; i < n; ++i) {
        if (ms[i].ast_decl != decl) continue;
        use_setter(ctx, expr, &ms[i]);
        return ms[i].ast_decl;
    }
    return decl;
}

static bool through_key_path(Search *s, const AstExpr *e, bool direct) {
    TcContext *ctx = s->ctx;
    const AstExpr *path = bare(e->as.call.args[0].value), *base = bare(e->as.call.callee);
    TcType *type = plain(ctx, tc_expr_type(ctx, path));
    if (!type && ctx->silent) return true;                   /* silent checks do not record the key path's type */
    if (type) type = tc_keypath_class(ctx, type);
    if (type && type->kind == TC_TY_ERROR) return true;
    const int rank = type ? tc_keypath_rank(ctx, type) : -1;
    if (rank == 4) return true;                              /* ReferenceWritableKeyPath changes the object, not the place */
    if (rank >= 0 && rank < 3) {
        if (path->kind == EXPR_IDENT) return blocked(s, path->as.ident.name, "is a read-only key path");
        if (base->kind == EXPR_IDENT) return blocked(s, base->as.ident.name, IMMUTABLE);
        return blocked(s, sv_empty(), "key path is read-only");
    }
    /* WritableKeyPath needs a variable even when the root happens to be a class. */
    return can_change(s, base, direct);
}

static bool subscript(Search *s, const AstExpr *e, bool direct) {
    TcContext *ctx = s->ctx;
    const AstDecl *decl = tc_resolved_overload(ctx, e);
    if (!decl && e->as.call.arg_count == 1 && sv_eq_cstr(e->as.call.args[0].label, "keyPath")) return through_key_path(s, e, direct);
    TcType *type = plain(ctx, tc_expr_type(ctx, e->as.call.callee));
    if (!type) return true;
    if (type->kind == TC_TY_OPTIONAL) type = plain(ctx, type->as.inner);
    decl = settable_subscript(ctx, e, type, decl);
    if (!(decl && decl->kind == DECL_SUBSCRIPT) && type->kind != TC_TY_DICT && !tc_indexed_collection(ctx, type, "Collection")) return true;
    const TcDeclRef *used = tc_expr_decl(ctx, e);
    const TcIndexAccess access = tc_subscript_access(ctx, type, decl, used ? used->owner_type : 0);
    if (access == TC_INDEX_GET) {
        /* With an index of unknown type it is not known which subscript this is. */
        for (uint32_t i = 0; i < e->as.call.arg_count; ++i) {
            TcType *index = tc_expr_type(ctx, e->as.call.args[i].value);
            if (!index || tc_type_has_unknown(ctx, index, 0)) return true;
        }
        return blocked(s, sv_empty(), "subscript is get-only");
    }
    /* A static subscript changes no value that is written before it. */
    return access == TC_INDEX_REF_SET || type->kind == TC_TY_METATYPE ||
           (decl && decl->kind == DECL_SUBSCRIPT && of_object(ctx, owner_of(used), type)) ||
           can_change(s, e->as.call.callee, direct);
}

/* ---- Names ---- */

static const char *why_fixed(const TcSymbol *v) {
    switch (v->fixed) {
        case TC_FIXED_GET_ONLY: return GET_ONLY;
        case TC_FIXED_IMPLICIT: return IMMUTABLE;
        case TC_FIXED_CAPTURE: return "is an immutable capture";
        default: return LET;
    }
}

static bool named(Search *s, const AstExpr *e, bool direct) {
    TcContext *ctx = s->ctx;
    const StrView name = e->as.ident.name;
    const TcDeclRef *ref = tc_expr_decl(ctx, e);
    if (ref && ref->kind == TC_REF_FUNC) return blocked_by_function(s, name, "is a function");
    if (ref && ref->kind == TC_REF_TYPE) return blocked(s, name, NULL);
    bool is_global = false;
    const TcSymbol *v = tc_lookup_var_with_scope(ctx, name, &is_global);
    if (!v) return own_member(s, e, direct);
    /* A member of the enclosing type shadows a global. */
    TcMemberDef own;
    const bool on_type = ctx->cur_self_type && ctx->cur_self_type->kind == TC_TY_METATYPE;
    if (is_global && ctx->cur_owner_idx != TC_NO_INDEX && ctx->cur_self_type &&
        tc_collect_members_rec(ctx, ctx->cur_owner_idx, name, on_type, !on_type, &own, 1, 0) &&
        (own.kind == TC_MEM_VAR || own.kind == TC_MEM_LET) && !tc_hidden_member(ctx, &own)) return own_member(s, e, direct);
    if (v->is_mutable) return true;
    /* An assignment can initialize a delayed let. The flow pass tracks individual
     * tuple elements too. Without that pass a write through an initialized
     * binding is a mutation, not another chance to initialize it. */
    if (v->init_state != TC_INIT_UNKNOWN && v->init_owner == ctx->init_flow.owner && s->use == TC_PLACE_SET && direct &&
        (ctx->opts.flow_elsewhere || s->target == e || v->init_state == TC_INIT_UNINITIALIZED)) return true;
    return blocked(s, name, why_fixed(v));
}

/* ---- All of it ---- */

/* A call gives a value and no place. The name of what is called is told if it stands there alone. */
static bool result_of_call(Search *s, const AstExpr *e) {
    const AstExpr *callee = bare(e->as.call.callee);
    const TcDeclRef *ref = callee->kind == EXPR_IDENT ? tc_expr_decl(s->ctx, callee) : NULL;
    if (ref && (ref->kind == TC_REF_FUNC || ref->kind == TC_REF_VAR)) return blocked(s, callee->as.ident.name, RETURNS);
    return blocked(s, sv_empty(), "function call returns immutable value");
}

/* `direct`: between the place and `e` there are only members and subscripts, so a `let` that `e` names gets its value here. */
static bool can_change(Search *s, const AstExpr *e, bool direct) {
    e = bare(e);
    switch (e->kind) {
        case EXPR_WILDCARD: case EXPR_SUPER: return true;
        case EXPR_IDENT: return named(s, e, direct);
        case EXPR_SELF: return can_change_self(s);
        case EXPR_MEMBER: return member(s, e, direct);
        case EXPR_SUBSCRIPT: return subscript(s, e, direct);
        case EXPR_CALL: return result_of_call(s, e);
        case EXPR_FORCE_UNWRAP: case EXPR_OPTIONAL_CHAIN: return can_change(s, e->as.unary.inner, false);
        case EXPR_TRY: return can_change(s, e->as.try_expr.expr, false);
        case EXPR_AWAIT: case EXPR_UNSAFE: return can_change(s, e->as.unary.inner, false);
        case EXPR_INT: case EXPR_FLOAT: case EXPR_STRING: case EXPR_STRING_INTERP: case EXPR_BOOL: case EXPR_NIL:
        case EXPR_REGEX: return blocked(s, sv_empty(), "literals are not mutable");
        case EXPR_BINARY: return blocked(s, sv_empty(), "binary operator returns immutable value");
        case EXPR_PREFIX: case EXPR_POSTFIX: return blocked(s, sv_empty(), "unary operator returns immutable value");
        case EXPR_TERNARY: return blocked(s, sv_empty(), "result of conditional operator '? :' is never mutable");
        case EXPR_ARRAY: case EXPR_DICT: case EXPR_CAST: case EXPR_TUPLE: case EXPR_CLOSURE: case EXPR_IF: case EXPR_SWITCH:
        case EXPR_DO: case EXPR_TYPE: case EXPR_CONSUME: case EXPR_COPY: return blocked(s, sv_empty(), NULL);
        default: return true;                                /* what is not known here is refused by whoever needs the place */
    }
}

/* ---- What is said ---- */

/* With words for the obstacle, and with the type alone. */
typedef struct Words { const char *named, *typed; } Words;

static Words words_for(const Search *s, const AstExpr *place) {
    switch (s->use) {
        case TC_PLACE_COMPOUND: return (Words){"left side of mutating operator isn't mutable: ", "left side of mutating operator has immutable type '%s'"};
        case TC_PLACE_INOUT: return (Words){"cannot pass immutable value as inout argument: ", "cannot pass immutable value of type '%s' as inout argument"};
        case TC_PLACE_METHOD: return (Words){"cannot use mutating member on immutable value: ", "cannot use mutating member on immutable value of type '%s'"};
        case TC_PLACE_GETTER: return (Words){"cannot use mutating getter on immutable value: ", "cannot use mutating getter on immutable value of type '%s'"};
        case TC_PLACE_SET: break;
    }
    const char *typed = "cannot assign to immutable expression of type '%s'";
    const TcDeclRef *ref = tc_expr_decl(s->ctx, place);
    if (s->found.is_function) return (Words){"cannot assign to value: ", typed};
    switch (place->kind) {
        case EXPR_SUBSCRIPT: return (Words){"cannot assign through subscript: ", typed};
        case EXPR_FORCE_UNWRAP: return (Words){"cannot assign through '!': ", typed};
        case EXPR_CALL: case EXPR_PREFIX: case EXPR_POSTFIX: return (Words){"expression is not assignable: ", typed};
        case EXPR_MEMBER:
            return (Words){ref && ref->kind == TC_REF_SUBSCRIPT ? "cannot assign through dynamic lookup property: " : "cannot assign to property: ", typed};
        default: return (Words){ref && ref->kind == TC_REF_PROPERTY ? "cannot assign to property: " : "cannot assign to value: ", typed};
    }
}

static SrcLoc place_of(const AstExpr *e) {
    return e->kind == EXPR_MEMBER && e->as.member.member.loc.line ? e->as.member.member.loc : e->loc;
}

static void say(const Search *s, const AstExpr *place, SrcLoc at) {
    const Words words = words_for(s, place);
    const Obstacle *o = &s->found;
    TcType *type = o->what ? NULL : tc_expr_type(s->ctx, place);
    if (type) tc_diag_emit(s->ctx, TC_DIAG_ERROR, at, words.typed, tc_ty_str(s->ctx, type));
    else if (o->name.len && o->what) tc_diag_emit(s->ctx, TC_DIAG_ERROR, at, "%s'%.*s' %s", words.named, (int)o->name.len, o->name.ptr, o->what);
    else tc_diag_emit(s->ctx, TC_DIAG_ERROR, at, "%s%s", words.named, o->what ? o->what : "it is no variable");
}

static bool require_place(TcContext *ctx, const AstExpr *place, TcPlaceUse use, SrcLoc at) {
    if (!place) return false;
    place = bare(place);
    if (use == TC_PLACE_SET && place->kind == EXPR_TUPLE) {
        bool all = true;
        for (uint32_t i = 0; i < place->as.tuple.elem_count; ++i) all = require_place(ctx, place->as.tuple.elems[i].value, use, at) && all;
        return all;
    }
    Search s = {.ctx = ctx, .use = use, .target = place};
    if (can_change(&s, place, true)) return true;
    if (s.getter && s.getter != place && !ctx->silent) return false;       /* tc_check_getter has said it */
    if (s.getter) s.use = TC_PLACE_GETTER;
    say(&s, place, use == TC_PLACE_SET || s.getter ? place_of(place) : at);
    return false;
}

bool tc_check_place(TcContext *ctx, const AstExpr *place, TcPlaceUse use, SrcLoc at) {
    /* An operator such as += can take its first operand by value. The image
     * solver calls tc_check_compound_place once it knows the overload. */
    if (use == TC_PLACE_COMPOUND && tc_image(ctx)) return true;
    return require_place(ctx, place, use, at);
}

void tc_check_compound_place(TcContext *ctx, const AstExpr *assign) {
    (void)require_place(ctx, assign->as.op_expr.lhs, TC_PLACE_COMPOUND, assign->loc);
}

/* ---- Mutating methods and getters ---- */

/* `name` is a member that changes self, which is left out in front of it. */
static void change_own_self(TcContext *ctx, const AstExpr *name, TcPlaceUse use) {
    Search s = {.ctx = ctx, .use = use};
    if (!can_change_self(&s)) say(&s, name, name->loc);
}

/* `call` has been given its function: a mutating method needs a variable to be called on. */
void tc_check_receiver(TcContext *ctx, const AstExpr *call) {
    if (ctx->silent || call->kind != EXPR_CALL) return;
    const AstExpr *callee = bare(call->as.call.callee);
    const AstExpr *base = callee->kind == EXPR_MEMBER ? callee->as.member.base : NULL;
    if (!base && callee->kind != EXPR_IDENT) return;
    const TcDeclRef *ref = tc_expr_decl(ctx, callee);
    if (!ref) ref = tc_expr_decl(ctx, call);
    if (!ref || ref->kind != TC_REF_METHOD || !ref->is_mutating || ref->is_static) return;
    if (of_object(ctx, owner_of(ref), base ? type_under(ctx, base, ref->name) : NULL)) return;
    if (base) (void)tc_check_place(ctx, base, TC_PLACE_METHOD, place_of(callee));
    else change_own_self(ctx, callee, TC_PLACE_METHOD);
}

/* `e` reads a property or a subscript. Some getters change the value that they read from, so that has to be a variable. */
void tc_check_getter(TcContext *ctx, const AstExpr *e) {
    if (ctx->silent || (e->kind != EXPR_MEMBER && e->kind != EXPR_IDENT && e->kind != EXPR_SUBSCRIPT)) return;
    const TcDeclRef *ref = tc_expr_decl(ctx, e);
    if (!ref || ref->is_static || !ref->declaration || (ref->kind != TC_REF_PROPERTY && ref->kind != TC_REF_SUBSCRIPT)) return;
    const AstDecl *d = ref->declaration;
    if ((d->kind != DECL_VAR && d->kind != DECL_SUBSCRIPT) || !getter_mutates(d, ref->name)) return;
    const AstExpr *base = e->kind == EXPR_MEMBER ? e->as.member.base : e->kind == EXPR_SUBSCRIPT ? e->as.call.callee : NULL;
    if (of_object(ctx, owner_of(ref), base ? type_under(ctx, base, ref->name) : NULL)) return;
    if (base) (void)tc_check_place(ctx, base, TC_PLACE_GETTER, place_of(e));
    else change_own_self(ctx, e, TC_PLACE_GETTER);
}
