#define _POSIX_C_SOURCE 200809L

#include "typecheck_image.h"

/* What later stages ask about an expression beyond its type and declaration: how its storage is
 * used, which type its place wants, and with which types a generic declaration is used. Most of it
 * follows from the recorded solutions, so one walk after the check finds it. */

typedef enum Answer { NO = 0, YES, MAYBE } Answer;

#define MAX_NESTING 64u

typedef struct Facts {
    TcContext *ctx;
    const AstDecl *decls[MAX_NESTING];     /* enclosing declarations, outermost first */
    uint32_t depth;
    const AstDecl *accessor_of;            /* the variable whose accessor is being walked */
    const AstAccessor *accessor;
    const AstDecl *accessor_at;            /* the innermost function around that accessor */
    size_t file_count;
    uint32_t closures;
    uint32_t closures_at[MAX_NESTING];     /* closures that were open when the declaration began */
} Facts;

static TcType *plain(TcContext *ctx, TcType *ty) {
    return ty ? tc_unwrap_alias(ctx, tc_resolve(ctx, ty)) : NULL;
}

static bool is_known(TcContext *ctx, TcType *ty, unsigned depth) {
    if (!ty || depth > 32u) return ty != NULL;
    ty = tc_resolve(ctx, ty);
    switch (ty->kind) {
        case TC_TY_ERROR: case TC_TY_VAR: return false;
        case TC_TY_OPTIONAL: case TC_TY_ARRAY: case TC_TY_SET: case TC_TY_METATYPE:
            return is_known(ctx, ty->as.inner, depth + 1u);
        case TC_TY_DICT:
            return is_known(ctx, ty->as.dict.key, depth + 1u) && is_known(ctx, ty->as.dict.val, depth + 1u);
        case TC_TY_TUPLE:
            for (uint32_t i = 0; i < ty->as.tuple.count; ++i)
                if (!is_known(ctx, ty->as.tuple.elems[i].type, depth + 1u)) return false;
            return true;
        case TC_TY_FUNC:
            for (uint32_t i = 0; i < ty->as.func.param_count; ++i)
                if (!is_known(ctx, ty->as.func.params[i].type, depth + 1u)) return false;
            return is_known(ctx, ty->as.func.ret, depth + 1u);
        case TC_TY_NOMINAL:
            for (uint32_t i = 0; i < ty->as.nominal.type_arg_count; ++i)
                if (!is_known(ctx, ty->as.nominal.type_args[i], depth + 1u)) return false;
            return true;
        default: return true;
    }
}

/* ---- Recorded by the check ---- */

void tc_record_wanted(TcContext *ctx, const AstExpr *expr, TcType *type) {
    if (!ctx->silent && expr && type) tc_ensure_expr_slot(ctx, expr)->wanted = type;
}

static const TcDeclRef *named_method(TcContext *ctx, TcType *base, const char *name, TcType **result) {
    uint32_t tid = tc_get_type_def_for_type(ctx, base);
    if (tid == TC_NO_INDEX) return NULL;
    TcMemberDef ms[8];
    uint32_t n = tc_collect_members_rec(ctx, tid, sv_from_cstr(name), false, true, ms, 8, 0);
    for (uint32_t i = 0; i < n; ++i) {
        if (ms[i].kind != TC_MEM_FUNC || ms[i].param_count) continue;
        TcDeclRef *ref = ARENA_ALLOC(&ctx->arena, TcDeclRef);
        *ref = tc_member_ref(ctx, &ms[i]);
        if (result && ms[i].ret_type && ms[i].owner_type_idx == tid && !ctx->typedefs[tid].gen_param_count &&
            is_known(ctx, ms[i].ret_type, 0)) *result = tc_resolve(ctx, ms[i].ret_type);
        return ref;
    }
    return NULL;
}

void tc_record_for_in(TcContext *ctx, const AstPattern *pattern, TcType *sequence, TcType *element) {
    if (ctx->silent || !pattern) return;
    TcForIn *loop = ARENA_ALLOC(&ctx->arena, TcForIn);
    loop->sequence_type = tc_force_implicit(ctx, sequence);
    loop->element_type = element;
    /* The lookups below serve this answer only and must not count as uses in the program. */
    uint32_t gaps = ctx->gap_count;
    ctx->silent = true;
    TcType *made = NULL;
    loop->make_iterator = named_method(ctx, loop->sequence_type, "makeIterator", &made);
    if (!loop->make_iterator) loop->make_iterator = named_method(ctx, loop->sequence_type, "makeAsyncIterator", &made);
    loop->iterator_type = tc_project_type(ctx, loop->sequence_type, sv_from_cstr("Iterator"));
    if (!loop->iterator_type)
        loop->iterator_type = tc_project_type(ctx, loop->sequence_type, sv_from_cstr("AsyncIterator"));
    if (!loop->iterator_type) loop->iterator_type = made;
    /* A sequence that is its own iterator gets makeIterator from the protocol. */
    if (!loop->iterator_type && named_method(ctx, loop->sequence_type, "next", NULL)) loop->iterator_type = loop->sequence_type;
    if (loop->iterator_type) loop->next = named_method(ctx, loop->iterator_type, "next", NULL);
    ctx->silent = false;
    ctx->gap_count = gaps;
    tc_record_pattern_type(ctx, pattern, element);
    TcPatternSlot *slot = tc_pattern_slot(ctx, pattern);
    if (slot) slot->for_in = loop;
}

/* ---- Queries ---- */

TcStorageUse tc_expr_storage(const TcContext *ctx, const AstExpr *expr) {
    const TcExprMapSlot *slot = tc_expr_slot(ctx, expr);
    return slot ? slot->use : (TcStorageUse){0};
}

TcType *tc_expr_wanted_type(const TcContext *ctx, const AstExpr *expr) {
    const TcExprMapSlot *slot = tc_expr_slot(ctx, expr);
    return slot && slot->wanted ? tc_resolve(ctx, slot->wanted) : NULL;
}

TcImplicitUse tc_expr_implicit_use(const TcContext *ctx, const AstExpr *expr) {
    const TcExprMapSlot *slot = tc_expr_slot(ctx, expr);
    return slot ? slot->implicit : (TcImplicitUse){0};
}

const TcForIn *tc_for_in(const TcContext *ctx, const AstStmt *stmt) {
    if (!stmt || stmt->kind != STMT_FOR_IN) return NULL;
    const TcPatternSlot *slot = tc_pattern_slot(ctx, stmt->as.for_in.pattern);
    return slot ? slot->for_in : NULL;
}

const TcDeclRef *tc_pattern_case(const TcContext *ctx, const AstPattern *pattern) {
    const TcPatternSlot *slot = tc_pattern_slot(ctx, pattern);
    return slot ? slot->decl : NULL;
}

const AstExpr *tc_pattern_value(const TcContext *ctx, const AstPattern *pattern) {
    const TcPatternSlot *slot = tc_pattern_slot(ctx, pattern);
    return slot ? slot->value : NULL;
}

const AstExpr *tc_pattern_match(const TcContext *ctx, const AstExpr *pattern) {
    const TcExprMapSlot *slot = tc_expr_slot(ctx, pattern);
    return slot ? slot->match : NULL;
}

const AstExpr *tc_replaced(const TcContext *ctx, const AstExpr *expr, const char **why) {
    const TcExprMapSlot *slot = tc_expr_slot(ctx, expr);
    if (why) *why = slot && slot->replaced_why ? slot->replaced_why : "the checker did not reach this string";
    return slot ? slot->replaced : NULL;
}

bool tc_literal(TcContext *ctx, const AstExpr *expr, TcLiteral *out) {
    static const struct { AstExprKind kind; const char *protocol, *label; } kinds[] = {
        {EXPR_INT, "ExpressibleByIntegerLiteral", "integerLiteral"},
        {EXPR_FLOAT, "ExpressibleByFloatLiteral", "floatLiteral"},
        {EXPR_STRING, "ExpressibleByStringLiteral", "stringLiteral"},
        {EXPR_STRING_INTERP, "ExpressibleByStringInterpolation", "stringInterpolation"},
        {EXPR_BOOL, "ExpressibleByBooleanLiteral", "booleanLiteral"},
        {EXPR_NIL, "ExpressibleByNilLiteral", "nilLiteral"},
        {EXPR_ARRAY, "ExpressibleByArrayLiteral", "arrayLiteral"},
        {EXPR_DICT, "ExpressibleByDictionaryLiteral", "dictionaryLiteral"},
    };
    *out = (TcLiteral){0};
    TcType *type = plain(ctx, tc_expr_type(ctx, expr));
    if (!expr || !is_known(ctx, type, 0)) return false;
    /* A literal in the place of an optional is a literal of the payload; only nil is not. */
    while (expr->kind != EXPR_NIL && type->kind == TC_TY_OPTIONAL) type = plain(ctx, type->as.inner);
    const char *label = NULL;
    for (size_t i = 0; i < sizeof(kinds) / sizeof(*kinds); ++i)
        if (kinds[i].kind == expr->kind) { out->protocol = kinds[i].protocol; label = kinds[i].label; }
    if (!label || type->kind == TC_TY_ANY || type->kind == TC_TY_GEN_PARAM) return false;
    out->type = type;
    if (type->kind != TC_TY_NOMINAL) {
        out->raw_type = type;
        return true;
    }
    uint32_t tid = tc_get_type_def_for_type(ctx, type);
    if (tid == TC_NO_INDEX) return true;
    bool silent = ctx->silent;
    uint32_t gaps = ctx->gap_count;
    ctx->silent = true;
    TcMemberDef *ms = TC_SCRATCH_N(ctx, TcMemberDef, TC_MAX_OVERLOAD_CANDS);
    uint32_t n = tc_collect_members_rec(ctx, tid, sv_from_cstr("init"), true, true, ms, TC_MAX_OVERLOAD_CANDS, 0);
    ctx->silent = silent;
    ctx->gap_count = gaps;
    for (uint32_t i = 0; i < n; ++i) {
        if (ms[i].kind != TC_MEM_INIT || ms[i].param_count != 1 || !sv_eq_cstr(ms[i].params[0].label, label)) continue;
        /* Two of them, for instance a requirement and its default, need a choice that nobody made. */
        if (out->initializer) { out->initializer = NULL; out->raw_type = NULL; break; }
        TcDeclRef *ref = ARENA_ALLOC(&ctx->arena, TcDeclRef);
        *ref = tc_member_ref(ctx, &ms[i]);
        out->initializer = ref;
        if (is_known(ctx, ms[i].params[0].type, 0)) out->raw_type = tc_resolve(ctx, ms[i].params[0].type);
    }
    return true;
}

typedef struct Gaps {
    TcContext *ctx;
    uint32_t count;
    SrcLoc first;
} Gaps;

static bool needs_declaration(const AstExpr *e) {
    switch (e->kind) {
        case EXPR_IDENT: case EXPR_MEMBER: case EXPR_IMPLICIT_MEMBER: case EXPR_CALL: case EXPR_SUBSCRIPT:
        case EXPR_BINARY: case EXPR_PREFIX: case EXPR_POSTFIX: return true;
        default: return false;
    }
}

static bool count_gap(void *data, const AstExpr *e) {
    Gaps *g = data;
    if (e->kind == EXPR_TYPE) return false;
    if (e->kind == EXPR_WILDCARD) return true;
    if (is_known(g->ctx, tc_expr_type(g->ctx, e), 0) && (!needs_declaration(e) || tc_expr_decl(g->ctx, e))) return true;
    if (!g->count || e->loc.offset < g->first.offset) g->first = e->loc;
    ++g->count;
    return true;
}

uint32_t tc_decl_gaps(TcContext *ctx, const AstDecl *decl, SrcLoc *first) {
    Gaps g = {.ctx = ctx};
    TcWalker w = {.data = &g, .made = ctx, .enter_expr = count_gap};
    tc_walk_decl(&w, decl);
    if (first && g.count) *first = g.first;
    return g.count;
}

/* ---- Declarations ---- */

/* Follow the declarations recorded by tc_set_inherits. Visit each protocol once,
 * even if several paths reach it or the source has an inheritance cycle. */
bool tc_source_class_protocol(TcContext *ctx, uint32_t tid) {
    if (tid >= ctx->typedef_count || ctx->typedefs[tid].kind != TC_NOM_PROTOCOL) return false;
    TcScratchMark mark = tc_scratch_mark(ctx);
    uint32_t *work = TC_SCRATCH_N(ctx, uint32_t, ctx->typedef_count);
    bool *seen = TC_SCRATCH_N(ctx, bool, ctx->typedef_count);
    memset(seen, 0, ctx->typedef_count * sizeof(*seen));
    uint32_t count = 1;
    work[0] = tid;
    seen[tid] = true;
    bool found = false;
    for (uint32_t n = 0; n < count && !found; ++n) {
        const TcTypeDef *td = &ctx->typedefs[work[n]];
        for (uint32_t i = 0; i < td->inherit_count && !found; ++i) {
            StrView name = td->inherits[i];
            uint32_t up = tc_find_typedef_idx(ctx, name);
            if (up == TC_NO_INDEX) {
                /* The language's class constraint and implicit actor isolation
                 * may have no declaration in a standalone check. */
                found = sv_eq_cstr(name, "AnyObject") || tc_is_actor_type(ctx, work[n]);
            } else if (!seen[up]) {
                TcNomKind kind = ctx->typedefs[up].kind;
                found = kind == TC_NOM_CLASS || kind == TC_NOM_ACTOR;
                if (kind == TC_NOM_PROTOCOL) work[count++] = up;
                seen[up] = true;
            }
        }
    }
    tc_scratch_release(ctx, mark);
    return found;
}

static bool bound_is_class(TcContext *ctx, const AstType *bound) {
    if (!bound) return false;
    if (bound->kind == TYPE_COMPOSITION) {
        for (uint32_t i = 0; i < bound->as.comp.type_count; ++i)
            if (bound_is_class(ctx, bound->as.comp.types[i])) return true;
        return false;
    }
    if (bound->kind != TYPE_NAMED) return false;
    TcNameRef ref;
    TcType *owner;
    if (!tc_lookup_written_type(ctx, bound, &ref, &owner))
        return !bound->as.named.base && sv_eq_cstr(bound->as.named.name.name, "AnyObject");
    TcType *alias = ref.alias;
    if (!alias && ref.tid < ctx->typedef_count) alias = tc_alias_target(ctx, ref.tid);
    alias = plain(ctx, alias);
    if (alias && (alias->exist & TC_EXIST_ANY_OBJECT)) return true;
    uint32_t tid = alias ? tc_get_type_def_for_type(ctx, alias) : ref.tid;
    return tid < ctx->typedef_count && tc_sets_object(ctx, tid + 1u);
}

static bool clause_is_class(TcContext *ctx, const AstWhereClause *where, StrView name) {
    for (uint32_t i = 0; i < where->req_count; ++i) {
        const AstGenericReq *r = &where->reqs[i];
        if (r->kind == REQ_CONFORM && r->lhs && r->lhs->kind == TYPE_NAMED && !r->lhs->as.named.base &&
            sv_eq(r->lhs->as.named.name.name, name) && bound_is_class(ctx, r->rhs)) return true;
    }
    return false;
}

/* The bounds of a generic parameter are only in scope during the check, so look at what is written. */
static bool parameter_is_class(const Facts *f, StrView name) {
    for (uint32_t i = f->depth; i > 0; --i) {
        const AstDecl *d = f->decls[i - 1u];
        const AstGenericClause *generics = NULL;
        const AstWhereClause *where = NULL;
        switch (d->kind) {
            case DECL_FUNC: case DECL_INIT: case DECL_SUBSCRIPT:
                generics = &d->as.func_decl.generics;
                where = &d->as.func_decl.where_clause;
                break;
            case DECL_STRUCT: case DECL_CLASS: case DECL_ACTOR: case DECL_ENUM: case DECL_EXTENSION: case DECL_PROTOCOL:
                generics = &d->as.type_decl.generics;
                where = &d->as.type_decl.where_clause;
                break;
            default: continue;
        }
        if (clause_is_class(f->ctx, where, name)) return true;
        for (uint32_t k = 0; k < generics->param_count; ++k)
            if (sv_eq(generics->params[k].name.name, name))
                return bound_is_class(f->ctx, generics->params[k].constraint);
        /* An extension repeats neither the parameters nor their bounds. */
        const AstType *extended = d->kind == DECL_EXTENSION ? d->as.type_decl.ext_type : NULL;
        if (!extended || extended->kind != TYPE_NAMED) continue;
        uint32_t tid = tc_find_typedef_idx(f->ctx, extended->as.named.name.name);
        if (tid == TC_NO_INDEX) continue;
        const TcTypeDef *td = &f->ctx->typedefs[tid];
        for (uint32_t k = 0; k < td->gen_param_count; ++k)
            if (sv_eq(td->gen_params[k].name, name)) return bound_is_class(f->ctx, td->gen_params[k].constraint);
    }
    return false;
}

static Answer protocol_reference(TcContext *ctx, uint32_t tid) {
    if (!ctx->opts.image) return tc_source_class_protocol(ctx, tid) ? YES : NO;
    TcImageAnswer answer = tc_image_is_object(ctx, tid);
    return answer == TC_IMAGE_UNKNOWN ? MAYBE : answer == TC_IMAGE_YES ? YES : NO;
}

/* A member of a reference is changed without changing the reference. */
static Answer is_reference(const Facts *f, TcType *ty) {
    TcContext *ctx = f->ctx;
    ty = plain(ctx, ty);
    if (!ty) return MAYBE;
    switch (ty->kind) {
        case TC_TY_ERROR: case TC_TY_VAR: return MAYBE;
        case TC_TY_METATYPE: case TC_TY_FUNC: return YES;
        case TC_TY_GEN_PARAM: return parameter_is_class(f, ty->as.gen_param.name) ? YES : NO;
        case TC_TY_NOMINAL: {
            uint32_t tid = tc_get_type_def_for_type(ctx, ty);
            if (tid == TC_NO_INDEX) return MAYBE;
            TcNomKind kind = ctx->typedefs[tid].kind;
            if (kind == TC_NOM_CLASS || kind == TC_NOM_ACTOR) return YES;
            if (kind == TC_NOM_PROTOCOL) return protocol_reference(ctx, tid);
            return kind == TC_NOM_TYPEALIAS ? MAYBE : NO;
        }
        default: return NO;
    }
}

static bool pattern_names(const AstPattern *p, StrView name) {
    if (!p) return false;
    if (p->kind == PAT_IDENT) return sv_eq(p->as.ident.name, name);
    if (p->kind == PAT_VALUE_BINDING) return pattern_names(p->as.binding.inner, name);
    for (uint32_t i = 0; p->kind == PAT_TUPLE && i < p->as.tuple.elem_count; ++i)
        if (pattern_names(p->as.tuple.elems[i].pat, name)) return true;
    return false;
}

/* How a variable or subscript is implemented. */
typedef struct Storage {
    enum { ST_UNKNOWN = 0, ST_STORED, ST_OBSERVED, ST_COMPUTED, ST_LAZY, ST_WRAPPER, ST_PROJECTED, ST_LIBRARY, ST_COLLECTION } kind;
    bool get, set, read, modify, requirement;
    bool mutating_get, nonmutating_set;
    bool is_let, has_value;                /* a let; a value is written in the declaration */
    bool inherited;                        /* observers around the storage of the superclass */
    Answer settable;
} Storage;

static bool is_type_decl(const AstDecl *d) {
    return d->kind == DECL_STRUCT || d->kind == DECL_CLASS || d->kind == DECL_ACTOR || d->kind == DECL_ENUM ||
           d->kind == DECL_EXTENSION || d->kind == DECL_PROTOCOL;
}

/* `private(set)` reaches as far as the type and its extensions in the same file. The setter of a
 * less strict declaration is within reach everywhere, as all these files are one module. */
static Answer setter_in_scope(const Facts *f, const TcDeclRef *ref, const AstDecl *d) {
    if (f->file_count > 1u) return MAYBE;
    if ((d->mods & MOD_FILEPRIV_SET) || !ref->owner_type) return YES;
    for (uint32_t i = f->depth; i > 0; --i) {
        const AstDecl *around = f->decls[i - 1u];
        if (!is_type_decl(around)) continue;
        const AstType *t = around->kind == DECL_EXTENSION ? around->as.type_decl.ext_type : NULL;
        StrView name = !t ? around->as.type_decl.name.name : t->kind == TYPE_NAMED ? t->as.named.name.name : sv_empty();
        if (sv_eq(name, ref->owner_name)) return YES;
    }
    return NO;
}

/* `base_type` is needed for subscripts of the standard collections, which have no declaration. */
static Storage storage_of(const Facts *f, const TcDeclRef *ref, TcType *base_type) {
    TcContext *ctx = f->ctx;
    Storage s = {.settable = ref->is_settable ? YES : NO};
    if (ref->kind == TC_REF_TUPLE_ELEMENT || ref->kind == TC_REF_SELF) { s.kind = ST_STORED; return s; }
    const AstDecl *d = ref->declaration;
    if (d && ref->kind == TC_REF_PROPERTY && ref->origin == TC_ORIGIN_SOURCE) s.settable = YES;
    if (!d) {
        /* A parameter or a name bound by a pattern. Locals with a wrapper have their declaration. */
        if (ref->kind == TC_REF_VAR && ref->origin == TC_ORIGIN_SOURCE) s.kind = ST_STORED;
        else if (ref->origin != TC_ORIGIN_MODULE && ref->origin != TC_ORIGIN_NONE) s.kind = ST_LIBRARY;
        if (s.kind != ST_LIBRARY) return s;
        base_type = plain(ctx, base_type);
        bool collection = base_type && (base_type->kind == TC_TY_ARRAY || base_type->kind == TC_TY_DICT);
        if (ref->kind == TC_REF_SUBSCRIPT && collection) { s.kind = ST_COLLECTION; s.settable = YES; }
        else if (ref->kind == TC_REF_SUBSCRIPT || ref->is_settable) s.settable = MAYBE;
        return s;
    }
    const AstAccessor *accessors = NULL;
    uint32_t count = 0;
    bool block = false, filled = false;
    if (d->kind == DECL_VAR || d->kind == DECL_LET) {
        s.is_let = d->kind == DECL_LET;
        const AstPatternBinding *b = NULL;
        StrView name = ref->name;
        bool derived = name.len > 1 && (name.ptr[0] == '$' || name.ptr[0] == '_');
        for (uint32_t i = 0; i < d->as.var_decl.binding_count && !b; ++i)
            if (pattern_names(d->as.var_decl.bindings[i].pattern, name)) b = &d->as.var_decl.bindings[i];
        if (!b && derived) { s.kind = name.ptr[0] == '_' ? ST_STORED : ST_PROJECTED; return s; }
        if (!b) return s;
        for (uint32_t a = 0; a < d->attrs.count; ++a) {
            uint32_t wrapper;
            if (tc_attribute_is_wrapper(ctx, &d->attrs.items[a], &wrapper)) {
                TcMemberDef value[1];
                bool has = tc_collect_members_rec(ctx, wrapper, sv_from_cstr("wrappedValue"), false, true, value, 1, 0) != 0;
                s.kind = ST_WRAPPER;
                s.settable = !has ? MAYBE : !value[0].is_mutable ? NO : ctx->typedefs[wrapper].ast_decl ? YES : MAYBE;
                return s;
            }
        }
        if (d->mods & MOD_LAZY) { s.kind = ST_LAZY; s.mutating_get = true; return s; }
        accessors = b->accessors;
        count = b->accessor_count;
        block = b->has_accessor_block;
        filled = b->init && !b->init_is_moved;
        s.has_value = filled;
    } else if (d->kind == DECL_SUBSCRIPT) {
        accessors = d->as.func_decl.accessors;
        count = d->as.func_decl.accessor_count;
        block = true;
    } else {
        return s;
    }
    if ((d->mods & (MOD_PRIVATE_SET | MOD_FILEPRIV_SET)) && s.settable == YES) s.settable = setter_in_scope(f, ref, d);
    bool observed = false, bodies = false;
    for (uint32_t i = 0; i < count; ++i) {
        StrView kind = accessors[i].kind;
        bodies |= accessors[i].has_body;
        if (sv_eq_cstr(kind, "get")) s.get = true;
        else if (sv_eq_cstr(kind, "set")) s.set = true;
        else if (sv_eq_cstr(kind, "_read") || sv_eq_cstr(kind, "read")) s.read = true;
        else if (sv_eq_cstr(kind, "_modify") || sv_eq_cstr(kind, "modify")) s.modify = true;
        else if (sv_eq_cstr(kind, "willSet") || sv_eq_cstr(kind, "didSet")) observed = true;
        else if (!sv_eq_cstr(kind, "init")) return s; /* addressors are not modelled */
        bool reads = sv_eq_cstr(kind, "get") || sv_eq_cstr(kind, "_read") || sv_eq_cstr(kind, "read");
        if (reads && (accessors[i].mods & MOD_MUTATING)) s.mutating_get = true;
        if (!reads && (accessors[i].mods & MOD_NONMUTATING)) s.nonmutating_set = true;
    }
    if (s.get || s.set || s.read || s.modify) {
        s.kind = ST_COMPUTED;
        s.requirement = !bodies;
        if (s.settable != MAYBE) s.settable = s.set || s.modify ? YES : NO;
    } else if (observed) {
        s.kind = ST_OBSERVED;
        s.inherited = (d->mods & MOD_OVERRIDE) != 0;
    } else if (d->kind == DECL_SUBSCRIPT || (block && !filled)) {
        s.kind = ST_COMPUTED;
        s.get = true;
        s.set = d->kind == DECL_SUBSCRIPT && tc_subscript_writes(d);
        s.requirement = s.set;
        if (!s.set) s.settable = NO;
    } else {
        s.kind = ST_STORED;
    }
    return s;
}

static TcAccessor accessor_for(const Storage *s, TcAccess access, bool direct) {
    bool reads = access == TC_ACCESS_READ || access == TC_ACCESS_PART;
    switch (s->kind) {
        case ST_STORED: return TC_ACCESSOR_STORED;
        case ST_OBSERVED:
            if (reads && s->inherited) return TC_ACCESSOR_GET;
            return direct || reads ? TC_ACCESSOR_STORED : TC_ACCESSOR_OBSERVED;
        case ST_LAZY: return TC_ACCESSOR_LAZY;
        case ST_WRAPPER: return TC_ACCESSOR_WRAPPER;
        case ST_COMPUTED:
            if (reads) return s->get ? TC_ACCESSOR_GET : s->read ? TC_ACCESSOR_READ : TC_ACCESSOR_UNKNOWN;
            if (access == TC_ACCESS_WRITE)
                return s->set ? TC_ACCESSOR_SET : s->modify ? TC_ACCESSOR_MODIFY : TC_ACCESSOR_UNKNOWN;
            /* A requirement is changed through the coroutine that every witness provides. */
            if (s->modify || (s->requirement && s->set)) return TC_ACCESSOR_MODIFY;
            return s->set ? TC_ACCESSOR_GET_SET : TC_ACCESSOR_UNKNOWN;
        /* A library property may be stored in a frozen type; the table does not say so. The
         * function to read or replace it exists in any case, one to change it may not. */
        case ST_PROJECTED: case ST_LIBRARY: case ST_COLLECTION:
            return reads ? TC_ACCESSOR_GET : access == TC_ACCESS_WRITE ? TC_ACCESSOR_SET : TC_ACCESSOR_UNKNOWN;
        default: return TC_ACCESSOR_UNKNOWN;
    }
}

/* ---- Bases ---- */

static const AstExpr *inside_parens(const AstExpr *e) {
    while (e && e->kind == EXPR_TUPLE && e->as.tuple.elem_count == 1 && !e->as.tuple.elems[0].label.len &&
           e->as.tuple.elems[0].value->kind != EXPR_REPEAT)
        e = e->as.tuple.elems[0].value;
    return e;
}

static bool names_storage(const TcDeclRef *ref) {
    return ref && (ref->kind == TC_REF_VAR || ref->kind == TC_REF_PROPERTY || ref->kind == TC_REF_SUBSCRIPT ||
                   ref->kind == TC_REF_TUPLE_ELEMENT || ref->kind == TC_REF_SELF);
}

static const AstExpr *written_base(const AstExpr *e) {
    if (e->kind == EXPR_MEMBER) return e->as.member.base;
    if (e->kind == EXPR_SUBSCRIPT) return e->as.call.callee;
    return NULL;
}

/* The check gives `x?` no type of its own; it is the payload of x. */
static TcType *type_in_chain(const Facts *f, const AstExpr *e) {
    TcContext *ctx = f->ctx;
    TcType *ty = plain(ctx, tc_expr_type(ctx, e));
    if (ty || inside_parens(e)->kind != EXPR_OPTIONAL_CHAIN) return ty;
    ty = plain(ctx, tc_expr_type(ctx, inside_parens(e)->as.unary.inner));
    return ty && ty->kind == TC_TY_OPTIONAL ? plain(ctx, ty->as.inner) : ty;
}

/* The type in which a member is looked up: without the optional that `?` removes, without that of
 * the chain around the base, and without that of a T!, unless the member belongs to the optional. */
static TcType *lookup_type(const Facts *f, const AstExpr *base, const TcDeclRef *ref) {
    TcType *ty = type_in_chain(f, base);
    if (!ty || ty->kind != TC_TY_OPTIONAL || (ref && sv_eq_cstr(ref->owner_name, "Optional"))) return ty;
    if (ty->implicit_unwrap || tc_expr_has_optional_chain(f->ctx, base)) return plain(f->ctx, ty->as.inner);
    return ty;
}

/* The declaration directly around the expression that has a self, and whether it is entered
 * without crossing a closure. */
static const AstDecl *innermost_function(const Facts *f, bool *direct) {
    for (uint32_t i = f->depth; i > 0; --i) {
        const AstDecl *d = f->decls[i - 1u];
        if (d->kind != DECL_FUNC && d->kind != DECL_INIT && d->kind != DECL_DEINIT && d->kind != DECL_SUBSCRIPT) continue;
        *direct = f->closures == f->closures_at[i - 1u];
        return d;
    }
    *direct = false;
    return NULL;
}

static bool is_direct(const Facts *f, const TcDeclRef *ref, const Storage *s, bool on_self, TcType *self_type) {
    if ((s->kind != ST_STORED && s->kind != ST_OBSERVED) || s->inherited) return false;
    if (!ref->declaration || (ref->kind != TC_REF_PROPERTY && ref->kind != TC_REF_VAR)) return false;
    if (f->accessor_of == ref->declaration && (on_self || ref->kind == TC_REF_VAR)) return true;
    if (!on_self || ref->is_static) return false;
    bool here;
    const AstDecl *fn = innermost_function(f, &here);
    if (!fn || !here || (fn->kind != DECL_INIT && fn->kind != DECL_DEINIT) || (fn->mods & MOD_CONVENIENCE)) return false;
    if (f->accessor_of && f->accessor_at == fn) return false;
    uint32_t tid = tc_get_type_def_for_type(f->ctx, self_type);
    return tid != TC_NO_INDEX && ref->owner_type == tid + 1u;
}

/* The member of a type that this place is in. Functions and closures inside it share its self. */
static const AstDecl *member_around(const Facts *f) {
    uint32_t i = f->depth;
    while (i > 1u && !is_type_decl(f->decls[i - 2u])) --i;
    return i > 1u ? f->decls[i - 1u] : NULL;
}

/* Can the self of a value type be changed here? */
static bool self_can_change(const Facts *f) {
    const AstDecl *d = member_around(f);
    if (!d || (d->mods & MOD_STATIC)) return false;
    if ((d->kind == DECL_VAR || d->kind == DECL_LET || d->kind == DECL_SUBSCRIPT) && f->accessor_of == d) {
        if (f->accessor->mods & MOD_MUTATING) return true;
        if (f->accessor->mods & MOD_NONMUTATING) return false;
        return !tc_accessor_reads(f->accessor);
    }
    if (d->kind == DECL_VAR) return (d->mods & MOD_LAZY) != 0;
    return d->kind == DECL_INIT || (d->kind == DECL_FUNC && (d->mods & (MOD_MUTATING | MOD_CONSUMING)));
}

static Answer can_change(const Facts *f, const AstExpr *e, unsigned depth);

/* Refining a protocol to require a class does not change a setter inherited
 * from a protocol that also admits values. Its declaration decides. */
static Answer storage_reference(const Facts *f, const TcDeclRef *ref, const Storage *s, TcType *base) {
    uint32_t owner = ref->owner_type - 1u;
    if (s->requirement && !ref->is_static && owner < f->ctx->typedef_count && f->ctx->typedefs[owner].kind == TC_NOM_PROTOCOL)
        return protocol_reference(f->ctx, owner);
    return is_reference(f, base);
}

/* Could the storage behind a member be changed, given what it is a member of? */
static Answer member_can_change(const Facts *f, const TcDeclRef *ref, const Storage *s, bool direct,
                                TcType *base_type, Answer base) {
    if (s->is_let) {
        bool here;
        const AstDecl *fn = innermost_function(f, &here);
        return direct && !ref->is_static && fn && fn->kind == DECL_INIT ? base : NO;
    }
    if (s->settable == NO) return NO;
    Answer own = s->kind == ST_LIBRARY || s->kind == ST_PROJECTED || s->kind == ST_UNKNOWN ? MAYBE : s->settable;
    if (s->nonmutating_set) return own;
    Answer reference = storage_reference(f, ref, s, base_type);
    if (reference == YES) return own;
    /* A wrapper decides whether its setter changes the value around it. */
    if (reference == MAYBE || s->kind == ST_WRAPPER || own == MAYBE) return base == YES && s->kind == ST_WRAPPER ? YES : MAYBE;
    return base;
}

static Answer can_change(const Facts *f, const AstExpr *e, unsigned depth) {
    TcContext *ctx = f->ctx;
    e = inside_parens(e);
    if (!e || depth > 256u) return MAYBE;
    if (e->kind == EXPR_OPTIONAL_CHAIN || e->kind == EXPR_FORCE_UNWRAP) return can_change(f, e->as.unary.inner, depth + 1u);
    if (e->kind != EXPR_IDENT && e->kind != EXPR_MEMBER && e->kind != EXPR_SUBSCRIPT && e->kind != EXPR_SELF) return NO;
    const TcDeclRef *ref = tc_expr_decl(ctx, e);
    if (!ref || ref->kind == TC_REF_NONE) return MAYBE;
    if (!names_storage(ref)) return NO;
    if (ref->kind == TC_REF_SELF && e->kind == EXPR_SELF) {
        Answer reference = is_reference(f, tc_expr_type(ctx, e));
        return reference == NO ? (self_can_change(f) ? YES : NO) : reference == YES ? NO : MAYBE;
    }
    const AstExpr *base = written_base(e);
    TcType *base_type = base ? lookup_type(f, base, ref) : NULL;
    Storage s = storage_of(f, ref, base_type);
    if (ref->kind == TC_REF_VAR) {
        /* A let that gets its value later is a variable for the function that declares it. */
        if (s.is_let) return s.has_value ? NO : f->closures ? MAYBE : YES;
        if (!ref->is_settable) return NO;
        return s.kind == ST_LIBRARY || s.kind == ST_UNKNOWN ? MAYBE : s.settable;
    }
    if (ref->kind == TC_REF_SELF) return NO;
    if (ref->implicit_self) {
        Answer reference = storage_reference(f, ref, &s, ref->self_type);
        bool direct = is_direct(f, ref, &s, true, ref->self_type);
        Answer self = reference == NO ? (self_can_change(f) ? YES : NO) : reference;
        if (reference == YES && direct) self = YES;
        return member_can_change(f, ref, &s, direct, ref->self_type, self);
    }
    if (!base) return MAYBE;
    if (ref->kind == TC_REF_TUPLE_ELEMENT) return can_change(f, base, depth + 1u);
    bool on_self = inside_parens(base)->kind == EXPR_SELF;
    bool direct = is_direct(f, ref, &s, on_self, base_type);
    Answer under = direct && s.is_let ? YES : can_change(f, base, depth + 1u);
    return member_can_change(f, ref, &s, direct, base_type, under);
}

/* What an access to a member does to the thing it is a member of. */
static TcAccess base_access(const Facts *f, const TcDeclRef *ref, const Storage *s, TcAccess access,
                            TcType *base_type, Answer base_can_change) {
    if (access == TC_ACCESS_NONE) return TC_ACCESS_NONE;
    if (ref->is_static && ref->kind != TC_REF_CASE) return TC_ACCESS_READ;
    Answer reference = storage_reference(f, ref, s, base_type);
    if (reference == YES) return TC_ACCESS_READ;
    bool changes = access == TC_ACCESS_WRITE || access == TC_ACCESS_MODIFY;
    if (!changes) {
        if (s->mutating_get) return TC_ACCESS_MODIFY;
        if (s->kind == ST_STORED || s->kind == ST_OBSERVED) return reference == NO ? TC_ACCESS_PART : TC_ACCESS_NONE;
        /* Reading through a wrapper or a library property nearly always leaves the base alone,
         * but a getter may be mutating. It cannot be when the base is a constant. */
        if (s->kind == ST_WRAPPER || s->kind == ST_UNKNOWN) return base_can_change == NO ? TC_ACCESS_READ : TC_ACCESS_NONE;
        return TC_ACCESS_READ;
    }
    if (s->nonmutating_set && !s->mutating_get) return TC_ACCESS_READ;
    if (base_can_change == NO) return TC_ACCESS_READ;
    if (reference == MAYBE || s->kind == ST_WRAPPER || s->kind == ST_LIBRARY || s->kind == ST_PROJECTED ||
        s->kind == ST_UNKNOWN) return TC_ACCESS_NONE;
    return TC_ACCESS_MODIFY;
}

/* ---- The walk ---- */

/* Is the generic parameter one of the declarations around this place, and still a parameter? */
static bool parameter_is_here(const Facts *f, StrView name) {
    for (uint32_t i = f->depth; i > 0; --i) {
        const AstDecl *d = f->decls[i - 1u];
        bool function = d->kind == DECL_FUNC || d->kind == DECL_INIT || d->kind == DECL_SUBSCRIPT;
        if (!function && !is_type_decl(d)) continue;
        const AstWhereClause *where = function ? &d->as.func_decl.where_clause : &d->as.type_decl.where_clause;
        /* `where T == Int` makes it another type, which the check knows and this walk does not. */
        for (uint32_t k = 0; k < where->req_count; ++k)
            if (where->reqs[k].kind == REQ_SAME_TYPE && where->reqs[k].lhs && where->reqs[k].lhs->kind == TYPE_NAMED &&
                !where->reqs[k].lhs->as.named.base &&
                sv_eq(where->reqs[k].lhs->as.named.name.name, name)) return false;
        const AstGenericClause *generics = function ? &d->as.func_decl.generics : &d->as.type_decl.generics;
        for (uint32_t k = 0; k < generics->param_count; ++k)
            if (sv_eq(generics->params[k].name.name, name)) return true;
        if (d->kind == DECL_PROTOCOL) return true;
        const AstType *t = d->kind == DECL_EXTENSION ? d->as.type_decl.ext_type : NULL;
        for (; t && t->kind == TYPE_NAMED; t = t->as.named.base) {
            uint32_t tid = tc_find_typedef_idx(f->ctx, t->as.named.name.name);
            if (tid == TC_NO_INDEX) continue;
            if (f->ctx->typedefs[tid].kind == TC_NOM_PROTOCOL) return true;
            for (uint32_t k = 0; k < f->ctx->typedefs[tid].gen_param_count; ++k)
                if (sv_eq(f->ctx->typedefs[tid].gen_params[k].name, name)) return true;
        }
    }
    return false;
}

/* A parameter of the called declaration that nothing replaced has no meaning at the call. */
static bool makes_sense_here(const Facts *f, TcType *ty, unsigned depth) {
    TcContext *ctx = f->ctx;
    ty = tc_resolve(ctx, ty);
    if (!ty || depth > 32u) return ty != NULL;
    switch (ty->kind) {
        case TC_TY_GEN_PARAM: return parameter_is_here(f, ty->as.gen_param.name);
        case TC_TY_OPTIONAL: case TC_TY_ARRAY: case TC_TY_SET: case TC_TY_METATYPE:
            return makes_sense_here(f, ty->as.inner, depth + 1u);
        case TC_TY_DICT:
            return makes_sense_here(f, ty->as.dict.key, depth + 1u) && makes_sense_here(f, ty->as.dict.val, depth + 1u);
        case TC_TY_TUPLE:
            for (uint32_t i = 0; i < ty->as.tuple.count; ++i)
                if (!makes_sense_here(f, ty->as.tuple.elems[i].type, depth + 1u)) return false;
            return true;
        case TC_TY_FUNC:
            for (uint32_t i = 0; i < ty->as.func.param_count; ++i)
                if (!makes_sense_here(f, ty->as.func.params[i].type, depth + 1u)) return false;
            return makes_sense_here(f, ty->as.func.ret, depth + 1u);
        case TC_TY_NOMINAL:
            for (uint32_t i = 0; i < ty->as.nominal.type_arg_count; ++i)
                if (!makes_sense_here(f, ty->as.nominal.type_args[i], depth + 1u)) return false;
            /* A generic type without its arguments is no type of a value. */
            if (!ty->as.nominal.type_arg_count) {
                uint32_t tid = tc_get_type_def_for_type(ctx, ty);
                return tid == TC_NO_INDEX || !ctx->typedefs[tid].gen_param_count ||
                       ctx->typedefs[tid].kind == TC_NOM_PROTOCOL;
            }
            return true;
        default: return true;
    }
}

/* No answer is better than a place whose type the expression cannot be converted to. */
static bool can_be_wanted(const Facts *f, const AstExpr *e, TcType *type) {
    if (!is_known(f->ctx, type, 0) || !makes_sense_here(f, type, 0)) return false;
    TcType *own = tc_expr_type(f->ctx, e);
    int32_t cost = 0;
    return !own || !is_known(f->ctx, own, 0) || tc_assignable(f->ctx, own, type, &cost);
}

static void want(Facts *f, const AstExpr *e, TcType *type) {
    if (!e || !type || !can_be_wanted(f, e, type)) return;
    TcExprMapSlot *slot = tc_ensure_expr_slot(f->ctx, e);
    if (!slot->wanted) slot->wanted = tc_plain_optional(f->ctx, type);
}

static void want_own(Facts *f, const AstExpr *e) {
    if (e) want(f, e, tc_expr_type(f->ctx, e));
}

/* A weak variable without a type is an optional. */
static void want_initial(Facts *f, const AstExpr *e, uint64_t mods) {
    TcType *type = e && (mods & MOD_WEAK) ? plain(f->ctx, tc_expr_type(f->ctx, e)) : NULL;
    if (type && type->kind != TC_TY_OPTIONAL) want(f, e, tc_mk_opt(f->ctx, type));
    else want_own(f, e);
}

static void use(Facts *f, const AstExpr *e, TcAccess access) {
    if (!e) return;
    TcExprMapSlot *slot = tc_ensure_expr_slot(f->ctx, e);
    slot->use.access = access;
    slot->use_unknown = access == TC_ACCESS_NONE;
}

/* The access that a parent decided on; anything else is read. */
static TcAccess access_of(const Facts *f, const AstExpr *e) {
    const TcExprMapSlot *slot = tc_expr_slot(f->ctx, e);
    if (slot && slot->use_unknown) return TC_ACCESS_NONE;
    return slot && slot->use.access != TC_ACCESS_NONE ? slot->use.access : TC_ACCESS_READ;
}

static void note_implicit_use(Facts *f, const AstExpr *e) {
    TcContext *ctx = f->ctx;
    TcExprMapSlot *slot = tc_expr_slot(ctx, e);
    if (!slot || !slot->val || !slot->wanted) return;
    TcType *from = plain(ctx, slot->val), *to = plain(ctx, slot->wanted);
    if (from->kind == TC_TY_OPTIONAL && from->implicit_unwrap && to->kind != TC_TY_OPTIONAL &&
        to->kind != TC_TY_ANY && to->kind != TC_TY_ERROR && to->kind != TC_TY_VAR) slot->implicit.forces_optional = true;
    while (from->kind == TC_TY_OPTIONAL) from = plain(ctx, from->as.inner);
    while (to->kind == TC_TY_OPTIONAL) to = plain(ctx, to->as.inner);
    if (from->kind != TC_TY_PRIM || to->kind != TC_TY_PRIM) return;
    slot->implicit.converts_number =
        (from->as.prim == TC_PRIM_DOUBLE && to->as.prim == TC_PRIM_CGFLOAT) ||
        (from->as.prim == TC_PRIM_CGFLOAT && to->as.prim == TC_PRIM_DOUBLE);
}

static bool takes_inout(const TcDeclRef *ref, uint32_t parameter) {
    const AstDecl *d = ref ? ref->declaration : NULL;
    if (!d || d->kind != DECL_FUNC || parameter >= d->as.func_decl.param_count) return false;
    const AstType *type = d->as.func_decl.params[parameter].type;
    return tc_written_inout(type);
}

static void wrap_results(Facts *f, const AstStmt *s, TcType *type);

/* The value of a branch is its only expression. */
static void branch_result(Facts *f, AstStmt *const *body, uint32_t count, TcType *type) {
    if (count != 1 || !body[0]) return;
    if (body[0]->kind == STMT_EXPR) want(f, body[0]->as.expr, type);
    else wrap_results(f, body[0], type);
}

static void wrap_results(Facts *f, const AstStmt *s, TcType *type) {
    if (!s) return;
    if (s->kind == STMT_IF) {
        branch_result(f, s->as.if_stmt.then_body, s->as.if_stmt.then_count, type);
        branch_result(f, s->as.if_stmt.else_body, s->as.if_stmt.else_count, type);
        wrap_results(f, s->as.if_stmt.else_if, type);
    } else if (s->kind == STMT_SWITCH) {
        for (uint32_t i = 0; i < s->as.switch_stmt.case_count; ++i)
            branch_result(f, s->as.switch_stmt.cases[i].stmts, s->as.switch_stmt.cases[i].stmt_count, type);
    }
}

static void write_target(Facts *f, const AstExpr *target, TcAccess access) {
    const AstExpr *e = inside_parens(target);
    use(f, target, access);
    if (e->kind != EXPR_TUPLE) return;
    for (uint32_t i = 0; i < e->as.tuple.elem_count; ++i) write_target(f, e->as.tuple.elems[i].value, access);
}

/* Operators of the standard types are checked without a declaration, so their operand types
 * follow from the meaning of the operator. */
static void want_operands(Facts *f, const AstExpr *e) {
    TcContext *ctx = f->ctx;
    StrView op = e->as.op_expr.op;
    const AstExpr *l = e->as.op_expr.lhs, *r = e->as.op_expr.rhs;
    if (!l || !r) return;
    /* The operands of === are optional references to any class, a type that the checker does not
     * tell from Any. */
    if (sv_eq_cstr(op, "===") || sv_eq_cstr(op, "!==")) return;
    TcType *lt = plain(ctx, tc_expr_type(ctx, l)), *rt = plain(ctx, tc_expr_type(ctx, r));
    if ((sv_eq_cstr(op, "==") || sv_eq_cstr(op, "!=")) && (l->kind == EXPR_NIL || r->kind == EXPR_NIL)) {
        /* This nil has a type of its own, so that any optional can be compared with it. */
        want_own(f, l->kind == EXPR_NIL ? r : l);
        return;
    }
    if (sv_eq_cstr(op, "&&") || sv_eq_cstr(op, "||")) {
        want(f, l, tc_mk_bool(ctx));
        want(f, r, tc_mk_bool(ctx));
        return;
    }
    if (!is_known(ctx, lt, 0) || !is_known(ctx, rt, 0)) return;
    if (sv_eq_cstr(op, "??")) {
        TcType *result = plain(ctx, tc_expr_type(ctx, e));
        if (!is_known(ctx, result, 0) || lt->kind != TC_TY_OPTIONAL) return;
        want(f, r, result);
        if (tc_type_same(ctx, plain(ctx, lt->as.inner), result) || tc_type_same(ctx, lt, result)) want(f, l, lt);
        return;
    }
    /* Classes are compared by the operator of the superclass that conforms, whichever it is. */
    if (is_reference(f, lt) != NO) return;
    if (tc_type_same(ctx, lt, rt)) {
        want(f, l, lt);
        want(f, r, rt);
    } else if (sv_eq_cstr(op, "==") || sv_eq_cstr(op, "!=")) {
        if (lt->kind == TC_TY_OPTIONAL && r->kind != EXPR_NIL && tc_type_same(ctx, plain(ctx, lt->as.inner), rt)) {
            want(f, l, lt);
            want(f, r, lt);
        } else if (rt->kind == TC_TY_OPTIONAL && l->kind != EXPR_NIL && tc_type_same(ctx, plain(ctx, rt->as.inner), lt)) {
            want(f, l, rt);
            want(f, r, rt);
        }
    }
}

static void want_elements(Facts *f, const AstExpr *e) {
    TcContext *ctx = f->ctx;
    TcType *type = plain(ctx, tc_expr_type(ctx, e)), *value = NULL;
    while (type && type->kind == TC_TY_OPTIONAL) type = plain(ctx, type->as.inner);
    if (!type) return;
    if (e->kind == EXPR_TUPLE) {
        /* The place decides about the elements one by one, so that a tuple is not built twice. */
        const TcExprMapSlot *slot = tc_expr_slot(ctx, e);
        TcType *place = slot ? plain(ctx, slot->wanted) : NULL;
        while (place && place->kind == TC_TY_OPTIONAL) place = plain(ctx, place->as.inner);
        if (place && place->kind == TC_TY_TUPLE && place->as.tuple.count == e->as.tuple.elem_count) type = place;
        if (type->kind != TC_TY_TUPLE || type->as.tuple.count != e->as.tuple.elem_count) return;
        for (uint32_t i = 0; i < e->as.tuple.elem_count; ++i)
            want(f, e->as.tuple.elems[i].value, type->as.tuple.elems[i].type);
        return;
    }
    if (e->kind == EXPR_ARRAY) {
        TcType *element = type->kind == TC_TY_ARRAY || type->kind == TC_TY_SET ? type->as.inner
                                                                               : tc_literal_element(ctx, type, false, NULL);
        for (uint32_t i = 0; i < e->as.array.elem_count; ++i) want(f, e->as.array.elems[i], element);
        return;
    }
    TcType *key = type->kind == TC_TY_DICT ? type->as.dict.key : tc_literal_element(ctx, type, true, &value);
    if (type->kind == TC_TY_DICT) value = type->as.dict.val;
    for (uint32_t i = 0; i < e->as.dict.elem_count; ++i) {
        want(f, e->as.dict.elems[i].key, key);
        want(f, e->as.dict.elems[i].value, value);
    }
}

/* `some P` as the type of a parameter is a generic parameter, so nothing is converted. The library
 * table writes a parameter with a bound in the same way. A protocol with associated types is hardly
 * ever the type of a library parameter itself. */
static bool is_generic_argument(const Facts *f, const AstExpr *e, uint32_t argument) {
    TcContext *ctx = f->ctx;
    const TcCallResolution *call = tc_resolved_call(ctx, e);
    if (!call || !call->argument_to_parameter || argument >= call->argument_count) return false;
    const AstDecl *d = call->declaration;
    uint32_t parameter = call->argument_to_parameter[argument];
    if (d) {
        if (d->kind != DECL_FUNC && d->kind != DECL_INIT && d->kind != DECL_SUBSCRIPT) return false;
        const AstType *t = parameter < d->as.func_decl.param_count ? d->as.func_decl.params[parameter].type : NULL;
        while (t && t->kind == TYPE_ATTRIBUTED) t = t->as.attributed.inner;
        return t && t->kind == TYPE_OPAQUE;
    }
    TcType *type = plain(ctx, tc_call_argument_type(ctx, e, argument));
    if (!type || type->kind != TC_TY_NOMINAL) return false;
    uint32_t tid = tc_get_type_def_for_type(ctx, type);
    return tid != TC_NO_INDEX && ctx->typedefs[tid].kind == TC_NOM_PROTOCOL &&
           (type->as.nominal.type_arg_count || ctx->typedefs[tid].associated || ctx->typedefs[tid].gen_param_count);
}

static void want_arguments(Facts *f, const AstExpr *e) {
    TcContext *ctx = f->ctx;
    uint32_t n = e->as.call.arg_count;
    for (uint32_t i = 0; i < n + e->as.call.trailer_count; ++i) {
        const AstExpr *arg = i < n ? e->as.call.args[i].value : e->as.call.trailers[i - n].closure;
        if (is_generic_argument(f, e, i)) want_own(f, arg);
        else if (is_known(ctx, tc_expr_type(ctx, arg), 0)) want(f, arg, tc_call_argument_type(ctx, e, i));
        /* Without the type of an argument the choice between overloads is a guess. */
    }
    if (e->kind != EXPR_SUBSCRIPT || n != 1 || tc_resolved_call(ctx, e) || e->as.call.args[0].label.len) return;
    /* The subscripts of standard collections are checked without a declaration. */
    TcType *base = lookup_type(f, e->as.call.callee, NULL);
    if (base && base->kind == TC_TY_DICT) want(f, e->as.call.args[0].value, base->as.dict.key);
    else if (base && base->kind == TC_TY_ARRAY) want_own(f, e->as.call.args[0].value);
}

/* Decides about the storage that `e` names and what follows for its base. */
static void find_storage(Facts *f, const AstExpr *e) {
    TcContext *ctx = f->ctx;
    const TcDeclRef *ref = tc_expr_decl(ctx, e);
    const AstExpr *base = written_base(e);
    /* `T.self` is a value, but no storage holds it. */
    const TcDeclRef *under = base && ref && ref->kind == TC_REF_SELF ? tc_expr_decl(ctx, inside_parens(base)) : NULL;
    if (e->kind == EXPR_CALL || !names_storage(ref) || (under && under->kind == TC_REF_TYPE)) {
        if (tc_expr_slot(ctx, e)) tc_expr_slot(ctx, e)->use = (TcStorageUse){0};
        /* An unknown method may be mutating, and an unknown property may have such a getter. */
        if (base && (!ref || ref->kind == TC_REF_NONE) && is_reference(f, lookup_type(f, base, NULL)) != YES &&
            can_change(f, base, 0) != NO) use(f, base, TC_ACCESS_NONE);
        return;
    }
    TcStorageUse u = {.access = access_of(f, e)};
    /* `x.self` is x. */
    bool same = base && ref->kind == TC_REF_SELF;
    bool on_self = ref->implicit_self || (base && inside_parens(base)->kind == EXPR_SELF);
    TcType *base_type = ref->implicit_self ? ref->self_type : base ? lookup_type(f, base, ref) : NULL;
    Storage s = storage_of(f, ref, base_type);
    u.direct = is_direct(f, ref, &s, on_self, base_type);
    u.accessor = accessor_for(&s, u.access, u.direct);
    Answer change = can_change(f, e, 0);
    u.lvalue_known = change != MAYBE;
    u.is_lvalue = change == YES;
    if (same) {
        u.base = u.access;
    } else if (ref->implicit_self) {
        Answer reference = storage_reference(f, ref, &s, base_type);
        u.base = base_access(f, ref, &s, u.access, base_type, reference == NO ? (self_can_change(f) ? YES : NO) : MAYBE);
    } else if (base) {
        u.base = base_access(f, ref, &s, u.access, base_type, can_change(f, base, 0));
        /* `T.x` names a type, not storage. */
        if (base_type && base_type->kind == TC_TY_METATYPE) u.base = TC_ACCESS_READ;
        if (e->kind == EXPR_SUBSCRIPT && e->as.call.arg_count == 1 && sv_eq_cstr(e->as.call.args[0].label, "keyPath")) {
            bool reads = u.access == TC_ACCESS_READ || u.access == TC_ACCESS_PART;
            TcType *path = plain(ctx, tc_expr_type(ctx, e->as.call.args[0].value));
            bool reference = path && tc_keypath_rank(ctx, path) == 4;
            bool value = path && tc_keypath_rank(ctx, path) == 3;
            u.accessor = TC_ACCESSOR_UNKNOWN;
            u.base = reads || reference || is_reference(f, base_type) == YES ? TC_ACCESS_READ
                   : value ? TC_ACCESS_MODIFY : TC_ACCESS_NONE;
            u.lvalue_known = false;
        }
    }
    tc_ensure_expr_slot(ctx, e)->use = u;
    if (base) use(f, base, u.base);
}

/* A mutating method changes the value it is called on. */
static void use_receiver(Facts *f, const AstExpr *callee, const TcDeclRef *ref) {
    if (callee->kind != EXPR_MEMBER) return;
    const AstExpr *base = callee->as.member.base;
    if (!ref || ref->kind != TC_REF_METHOD || !ref->is_mutating || ref->is_static) return;
    Answer reference = is_reference(f, lookup_type(f, base, ref));
    if (reference != YES) use(f, base, reference == NO ? TC_ACCESS_MODIFY : TC_ACCESS_NONE);
}

static bool enter_expr(void *data, const AstExpr *e) {
    Facts *f = data;
    TcContext *ctx = f->ctx;
    const TcExprMapSlot *slot = tc_expr_slot(ctx, e);
    TcType *wanted = slot ? slot->wanted : NULL;
    if (wanted && !can_be_wanted(f, e, wanted)) {
        wanted = NULL;
        tc_expr_slot(ctx, e)->wanted = NULL;
    }
    TcAccess access = access_of(f, e);
    const TcDeclRef *ref = tc_expr_decl(ctx, e);
    switch (e->kind) {
        case EXPR_TYPE: return false;
        case EXPR_CLOSURE:
            ++f->closures;
            for (uint32_t i = 0; i < e->as.closure.capture_count; ++i)
                want_initial(f, e->as.closure.captures[i].init, e->as.closure.captures[i].mods);
            break;
        case EXPR_TUPLE:
            if (inside_parens(e) != e) {
                use(f, e->as.tuple.elems[0].value, access);
                want(f, e->as.tuple.elems[0].value, wanted);
            } else {
                want_elements(f, e);
            }
            break;
        case EXPR_ARRAY: case EXPR_DICT: want_elements(f, e); break;
        case EXPR_TRY:
            if (!e->as.try_expr.qualifier.len) want(f, e->as.try_expr.expr, wanted);
            break;
        case EXPR_AWAIT: case EXPR_UNSAFE: want(f, e->as.unary.inner, wanted); break;
        case EXPR_CONSUME: case EXPR_COPY: case EXPR_EACH: want_own(f, e->as.unary.inner); break;
        case EXPR_REPEAT: want(f, e->as.unary.inner, tc_repeated(wanted)); break;
        case EXPR_OPTIONAL_CHAIN: case EXPR_FORCE_UNWRAP:
            use(f, e->as.unary.inner, access);
            want_own(f, e->as.unary.inner);
            break;
        case EXPR_INOUT:
            use(f, e->as.unary.inner, TC_ACCESS_MODIFY);
            want_own(f, e->as.unary.inner);
            break;
        case EXPR_ASSIGN: {
            bool plain_write = sv_eq_cstr(e->as.op_expr.op, "=");
            const AstExpr *l = e->as.op_expr.lhs, *r = e->as.op_expr.rhs;
            if (!plain_write && tc_value_left_operand(tc_resolved_overload(ctx, e)))
                want(f, l, tc_call_argument_type(ctx, e, 0));
            else if (l) write_target(f, l, plain_write ? TC_ACCESS_WRITE : TC_ACCESS_MODIFY);
            if (!plain_write) {
                want(f, r, tc_call_argument_type(ctx, e, 1));
                want_operands(f, e);
            } else if (l && l->kind != EXPR_WILDCARD) {
                /* Under `a?.b = v` the type of the left side has the optional of the chain. */
                if (!tc_expr_has_optional_chain(ctx, l)) want(f, r, tc_expr_type(ctx, l));
            } else {
                want_own(f, r);
            }
            break;
        }
        case EXPR_BINARY: case EXPR_PREFIX: case EXPR_POSTFIX: {
            const AstExpr *sides[2] = {e->as.op_expr.lhs, e->as.op_expr.rhs};
            uint32_t next = 0;
            bool address = e->kind == EXPR_PREFIX && sv_eq_cstr(e->as.op_expr.op, "&");
            for (uint32_t i = 0; i < 2; ++i) {
                if (!sides[i]) continue;
                bool identity = sv_eq_cstr(e->as.op_expr.op, "===") || sv_eq_cstr(e->as.op_expr.op, "!==");
                if (address) want_own(f, sides[i]);
                else if (!identity && sides[i]->kind != EXPR_NIL) want(f, sides[i], tc_call_argument_type(ctx, e, next));
                if (address || takes_inout(ref, next)) use(f, sides[i], TC_ACCESS_MODIFY);
                ++next;
            }
            if (e->kind == EXPR_BINARY) want_operands(f, e);
            else if (!address && !tc_resolved_call(ctx, e))
                for (uint32_t i = 0; i < 2; ++i) want_own(f, sides[i]);
            break;
        }
        case EXPR_TERNARY:
            want(f, e->as.ternary.cond, tc_mk_bool(ctx));
            want(f, e->as.ternary.then_expr, tc_expr_type(ctx, e));
            want(f, e->as.ternary.else_expr, tc_expr_type(ctx, e));
            break;
        case EXPR_CAST:
            if (sv_eq_cstr(e->as.cast.op, "as")) want(f, e->as.cast.expr, tc_expr_type(ctx, e));
            else want_own(f, e->as.cast.expr);
            break;
        case EXPR_IF: case EXPR_SWITCH: wrap_results(f, e->as.stmt_expr.stmt, tc_expr_type(ctx, e)); break;
        case EXPR_CALL:
            want_arguments(f, e);
            if (e->as.call.callee) {
                want_own(f, e->as.call.callee);
                use_receiver(f, inside_parens(e->as.call.callee), ref);
                /* A value of type T! is called as a T. */
                TcExprMapSlot *callee = tc_expr_slot(ctx, e->as.call.callee);
                TcType *type = callee && callee->val ? plain(ctx, callee->val) : NULL;
                if (type && type->kind == TC_TY_OPTIONAL && type->implicit_unwrap) callee->implicit.forces_optional = true;
            }
            break;
        case EXPR_SUBSCRIPT: want_arguments(f, e); break;
        default: break;
    }
    note_implicit_use(f, e);
    const AstExpr *base = written_base(e);
    if (base) {
        /* A member of the value in a T!. */
        TcExprMapSlot *under = tc_expr_slot(ctx, base);
        TcType *type = under && under->val ? plain(ctx, under->val) : NULL;
        if (type && type->kind == TC_TY_OPTIONAL && type->implicit_unwrap && lookup_type(f, base, ref) != type &&
            inside_parens(base)->kind != EXPR_OPTIONAL_CHAIN) under->implicit.forces_optional = true;
    }
    if (e->kind == EXPR_IDENT || e->kind == EXPR_MEMBER || e->kind == EXPR_SUBSCRIPT || e->kind == EXPR_SELF ||
        e->kind == EXPR_IMPLICIT_MEMBER || e->kind == EXPR_SUPER || e->kind == EXPR_CALL) {
        find_storage(f, e);
    }
    return true;
}

/* ---- Generic arguments ---- */

/* The superclass of a class as a type, with the arguments written in its declaration. */
static TcType *superclass_of(TcContext *ctx, TcType *cls) {
    uint32_t tid = tc_get_type_def_for_type(ctx, cls);
    if (tid == TC_NO_INDEX || ctx->typedefs[tid].kind != TC_NOM_CLASS) return NULL;
    const AstDecl *d = ctx->typedefs[tid].ast_decl;
    if (!d) {
        for (uint32_t i = 0; i < ctx->typedefs[tid].inherit_count; ++i) {
            uint32_t up = tc_find_typedef_idx(ctx, ctx->typedefs[tid].inherits[i]);
            if (up != TC_NO_INDEX && up != tid && ctx->typedefs[up].kind == TC_NOM_CLASS)
                return tc_build_owner_self_type(ctx, &ctx->typedefs[up], up);
        }
        return NULL;
    }
    if (d->kind != DECL_CLASS || !d->as.type_decl.inherit_count) return NULL;
    uint32_t saved = tc_push_gen_params(ctx, ctx->typedefs[tid].gen_params, ctx->typedefs[tid].gen_param_count);
    TcType *up = plain(ctx, tc_resolve_ast_type(ctx, d->as.type_decl.inherits[0]));
    tc_pop_gen_params(ctx, saved);
    uint32_t above = tc_get_type_def_for_type(ctx, up);
    if (above == TC_NO_INDEX || above == tid || ctx->typedefs[above].kind != TC_NOM_CLASS) return NULL;
    TcSubst sub = {0};
    tc_bind_type_args(ctx, &sub, cls, tid);
    return tc_subst(ctx, up, &sub, 0);
}

/* Appends the types that `type`, or the ancestor of it that declares the member, has for the
 * parameters of the owner. */
static bool owner_arguments(TcContext *ctx, uint32_t owner, TcType *type, TcGenericBinding *out, uint32_t *count) {
    uint32_t params = ctx->typedefs[owner].gen_param_count;
    /* A type nested in a generic one has the parameters of both, but knows only its own. */
    if (ctx->typedefs[owner].outer_name_len) return false;
    type = plain(ctx, type);
    if (ctx->typedefs[owner].kind == TC_NOM_PROTOCOL) {
        if (!is_known(ctx, type, 0)) return false;
        out[(*count)++] = (TcGenericBinding){.name = sv_from_cstr("Self"), .type = type};
        return true;
    }
    if (!params) return true;
    for (unsigned guard = 0; type && guard < 16u; ++guard) {
        if (tc_get_type_def_for_type(ctx, type) == owner) {
            TcTypeArgs args;
            tc_extract_type_args(ctx, type, &args);
            if (args.count != params) return false;
            for (uint32_t i = 0; i < args.count; ++i) {
                if (!is_known(ctx, args.items[i], 0)) return false;
                out[(*count)++] = (TcGenericBinding){.name = ctx->typedefs[owner].gen_params[i].name,
                                                     .type = tc_resolve(ctx, args.items[i])};
            }
            return true;
        }
        type = superclass_of(ctx, type);
    }
    return false;
}

static void find_substitutions(const Facts *f, const AstExpr *e, TcDeclRef *ref) {
    TcContext *ctx = f->ctx;
    TcMemberUse *u = &ref->use;
    uint32_t owner = ref->owner_type ? ref->owner_type - 1u : TC_NO_INDEX;
    if (owner != TC_NO_INDEX && owner >= ctx->typedef_count) return;
    const TcCallResolution *call = tc_resolved_call(ctx, e);
    uint32_t room = ref->generic_count + (owner == TC_NO_INDEX ? 0u : ctx->typedefs[owner].gen_param_count + 1u);
    TcGenericBinding *out = room ? ARENA_ALLOC_N(&ctx->arena, TcGenericBinding, room) : NULL;
    uint32_t n = 0;
    bool known = true;
    if (owner != TC_NO_INDEX) {
        TcType *base = u->type;
        if (base && base->kind == TC_TY_METATYPE) base = base->as.inner;
        known = owner_arguments(ctx, owner, base, out, &n);
        /* `Box.make(1)` leaves the arguments of Box to the call. */
        if (!known && call && call->receiver_substitution_count &&
            call->receiver_substitution_count == ctx->typedefs[owner].gen_param_count) {
            known = true;
            n = 0;
            for (uint32_t i = 0; i < call->receiver_substitution_count; ++i) {
                known &= sv_eq(call->substitutions[i].name, ctx->typedefs[owner].gen_params[i].name) &&
                         is_known(ctx, call->substitutions[i].type, 0);
                out[n++] = call->substitutions[i];
            }
        }
        if (!known) n = 0;
    }
    u->owner_substitution_count = n;
    if (ref->generic_count) {
        uint32_t own = call ? call->substitution_count - call->receiver_substitution_count : 0;
        if (own != ref->generic_count) known = false;
        for (uint32_t i = 0; known && i < own; ++i) {
            TcGenericBinding b = call->substitutions[call->receiver_substitution_count + i];
            if (!is_known(ctx, b.type, 0)) known = false;
            else out[n++] = b;
        }
    }
    /* The members of a pack are not listed, and a parameter of the owner itself says nothing. */
    for (uint32_t i = 0; known && i < n; ++i)
        if ((out[i].name.len > 5u && !memcmp(out[i].name.ptr, "each ", 5)) || !makes_sense_here(f, out[i].type, 0)) known = false;
    if (!known) n = u->owner_substitution_count = 0;
    u->substitutions = out;
    u->substitution_count = n;
    u->substitutions_known = known;
}

/* Can `type`, or the instances of this metatype, have a member that the owner declares? */
static bool is_member_of(TcContext *ctx, uint32_t owner, TcType *type) {
    if (!owner || ctx->typedefs[owner - 1u].kind == TC_NOM_PROTOCOL) return true;
    if (type->kind == TC_TY_METATYPE) type = plain(ctx, type->as.inner);
    for (unsigned guard = 0; type && guard < 16u; ++guard) {
        if (tc_get_type_def_for_type(ctx, type) == owner - 1u) return true;
        type = superclass_of(ctx, type);
    }
    return false;
}

static bool is_operator_use(const AstExpr *e) {
    return e->kind == EXPR_BINARY || e->kind == EXPR_ASSIGN || e->kind == EXPR_PREFIX || e->kind == EXPR_POSTFIX;
}

/* Where a member was found. The callee stands for a call, because it has the written base. */
static void find_base(Facts *f, const AstExpr *e, TcDeclRef *ref) {
    TcContext *ctx = f->ctx;
    TcMemberUse *u = &ref->use;
    const AstExpr *named = e->kind == EXPR_CALL && e->as.call.callee ? inside_parens(e->as.call.callee) : e;
    while (named->kind == EXPR_SPECIALIZE) named = named->as.specialize.base;
    const AstExpr *base = written_base(named);
    TcType *own = plain(ctx, tc_expr_type(ctx, e));
    if (ref->kind == TC_REF_INIT && !(base && tc_expr_decl(ctx, named) && tc_expr_decl(ctx, named)->kind == TC_REF_INIT)) {
        /* `T(...)`: the result says which T. */
        const AstDecl *d = ref->declaration;
        u->base = TC_BASE_TYPE;
        if (own && own->kind == TC_TY_OPTIONAL && (!d || (d->kind == DECL_INIT && d->as.func_decl.failable.len)) &&
            !(ref->owner_type && sv_eq_cstr(ctx->typedefs[ref->owner_type - 1u].name, "Optional")))
            own = plain(ctx, own->as.inner);
        u->type = own;
        return;
    }
    if (ref->implicit_self) {
        TcType *self = plain(ctx, ref->self_type);
        const AstDecl *member = member_around(f);
        if (ref->is_static && self->kind != TC_TY_METATYPE && member && (member->mods & (MOD_STATIC | MOD_CLASS))) {
            self = tc_mk_meta(ctx, self);
            ref->self_type = self;
        }
        /* The static members of an outer type are in scope too, also where self is a value. */
        if (ref->is_static && !is_member_of(ctx, ref->owner_type, self)) {
            ref->implicit_self = false;
            ref->self_type = NULL;
            u->base = TC_BASE_TYPE;
            u->type = tc_build_owner_self_type(ctx, &ctx->typedefs[ref->owner_type - 1u], ref->owner_type - 1u);
            return;
        }
        u->base = TC_BASE_SELF;
        u->type = self;
        return;
    }
    const TcCallResolution *call = is_operator_use(e) ? tc_resolved_call(ctx, e) : NULL;
    if (call && call->operator_self) {
        u->base = TC_BASE_TYPE;
        u->type = plain(ctx, call->operator_self);
        return;
    }
    if (named->kind == EXPR_IMPLICIT_MEMBER) {
        u->base = TC_BASE_TYPE;
        u->type = plain(ctx, tc_implicit_member_base(ctx, named));
        if (!u->type && ref->kind == TC_REF_CASE) u->type = own;
        while (ref->kind == TC_REF_CASE && u->type && u->type->kind == TC_TY_OPTIONAL && ref->owner_type &&
               !sv_eq_cstr(ctx->typedefs[ref->owner_type - 1u].name, "Optional")) u->type = plain(ctx, u->type->as.inner);
        return;
    }
    if (!base) return;
    const AstExpr *under = inside_parens(base);
    const TcDeclRef *names = tc_expr_decl(ctx, under);
    u->type = lookup_type(f, base, ref);
    if (names && names->kind == TC_REF_MODULE) {
        u->base = TC_BASE_MODULE;
        u->type = NULL;
    } else if (under->kind == EXPR_SUPER) {
        u->base = TC_BASE_SUPER;
    } else if (u->type && u->type->kind == TC_TY_METATYPE && (under->kind == EXPR_TYPE || (names && names->kind == TC_REF_TYPE))) {
        u->base = TC_BASE_TYPE;
        u->type = plain(ctx, u->type->as.inner);
        /* The arguments that the name leaves out follow from the value a case makes. */
        if (ref->kind == TC_REF_CASE && own && own->kind == TC_TY_NOMINAL) u->type = own;
        u->unbound = ref->kind == TC_REF_METHOD && !ref->is_static;
    } else {
        u->base = TC_BASE_EXPR;
    }
}

static void leave_expr(void *data, const AstExpr *e) {
    Facts *f = data;
    if (e->kind == EXPR_CLOSURE) --f->closures;
    /* The table keeps the reference that was allocated for this expression alone. */
    TcDeclRef *ref = (TcDeclRef *)tc_expr_decl(f->ctx, e);
    if (!ref) return;
    switch (ref->kind) {
        case TC_REF_FUNC: case TC_REF_PROPERTY: case TC_REF_METHOD: case TC_REF_INIT: case TC_REF_CASE:
        case TC_REF_SUBSCRIPT: case TC_REF_TUPLE_ELEMENT: case TC_REF_VAR: case TC_REF_TYPE: break;
        default: return;
    }
    /* Uses of one declaration share what is known of it; how it is used differs. */
    TcDeclRef *own = ARENA_ALLOC(&f->ctx->arena, TcDeclRef);
    *own = *ref;
    tc_expr_slot(f->ctx, e)->decl = ref = own;
    find_base(f, e, ref);
    if (ref->kind != TC_REF_TUPLE_ELEMENT && ref->kind != TC_REF_TYPE && ref->kind != TC_REF_VAR &&
        ref->origin != TC_ORIGIN_NONE) find_substitutions(f, e, ref);
    /* The arguments of a generic function follow from its call. */
    const AstExpr *callee = e->kind == EXPR_CALL && ref->use.substitutions_known ? inside_parens(e->as.call.callee) : NULL;
    TcDeclRef *named = callee ? (TcDeclRef *)tc_expr_decl(f->ctx, callee) : NULL;
    if (named && named->kind == ref->kind && named->declaration == ref->declaration && named->library == ref->library) {
        named->use.substitutions = ref->use.substitutions;
        named->use.substitution_count = ref->use.substitution_count;
        named->use.owner_substitution_count = ref->use.owner_substitution_count;
        named->use.substitutions_known = true;
    }
}

static void want_conditions(Facts *f, const AstCondition *conds, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) {
        if (conds[i].kind == COND_EXPR) want(f, conds[i].expr, tc_mk_bool(f->ctx));
        else if (!conds[i].type) want_own(f, conds[i].expr);
    }
}

/* The check takes Self for the class around it, but `-> Self` gives back an instance of the
 * class that self has at run time. */
static bool gives_back_self(const Facts *f) {
    bool here;
    const AstDecl *fn = innermost_function(f, &here);
    const AstType *t = here && fn->kind == DECL_FUNC ? fn->as.func_decl.ret_type : NULL;
    const AstDecl *member = member_around(f);
    if (t && t->kind == TYPE_OPTIONAL) t = t->as.unary.inner;
    return t && member == fn && t->kind == TYPE_SELF &&
           f->decls[f->depth - 2u]->kind != DECL_STRUCT && f->decls[f->depth - 2u]->kind != DECL_ENUM;
}

static bool enter_stmt(void *data, const AstStmt *s) {
    Facts *f = data;
    TcExprMapSlot *result = (s->kind == STMT_RETURN || s->kind == STMT_EXPR) && s->as.expr ? tc_expr_slot(f->ctx, s->as.expr) : NULL;
    if (result && gives_back_self(f)) {
        result->wanted = NULL;
        return true;
    }
    switch (s->kind) {
        case STMT_EXPR: want_own(f, s->as.expr); break;
        case STMT_IF: case STMT_GUARD: want_conditions(f, s->as.if_stmt.conds, s->as.if_stmt.cond_count); break;
        case STMT_WHILE: want_conditions(f, s->as.while_stmt.conds, s->as.while_stmt.cond_count); break;
        case STMT_REPEAT_WHILE: want(f, s->as.repeat_while.cond, tc_mk_bool(f->ctx)); break;
        case STMT_FOR_IN: {
            const TcForIn *loop = tc_for_in(f->ctx, s);
            if (loop) want(f, s->as.for_in.sequence, loop->sequence_type);
            want(f, s->as.for_in.where_expr, tc_mk_bool(f->ctx));
            break;
        }
        case STMT_SWITCH:
            want_own(f, s->as.switch_stmt.subject);
            for (uint32_t i = 0; i < s->as.switch_stmt.case_count; ++i) {
                const AstSwitchCase *c = &s->as.switch_stmt.cases[i];
                for (uint32_t k = 0; c->where_clauses && k < c->pattern_count; ++k)
                    want(f, c->where_clauses[k], tc_mk_bool(f->ctx));
            }
            break;
        default: break;
    }
    return true;
}

static bool enter_decl(void *data, const AstDecl *d) {
    Facts *f = data;
    if (f->depth == MAX_NESTING) return false;
    f->closures_at[f->depth] = f->closures;
    f->decls[f->depth++] = d;
    if (d->kind == DECL_VAR || d->kind == DECL_LET)
        for (uint32_t i = 0; i < d->as.var_decl.binding_count; ++i)
            if (!d->as.var_decl.bindings[i].type) want_initial(f, d->as.var_decl.bindings[i].init, d->mods);
    return true;
}

static void leave_decl(void *data, const AstDecl *d) {
    (void)d;
    --((Facts *)data)->depth;
}

static void enter_accessor(void *data, const AstDecl *var, const AstAccessor *a) {
    Facts *f = data;
    bool here;
    f->accessor = a;
    f->accessor_of = var;
    f->accessor_at = innermost_function(f, &here);
}

static void leave_accessor(void *data, const AstDecl *var, const AstAccessor *a) {
    (void)var;
    (void)a;
    ((Facts *)data)->accessor_of = NULL;
}

void tc_find_facts(TcContext *ctx, const SourceFile *const *files, size_t count) {
    if (!ctx || !files) return;
    Facts *f = ARENA_ALLOC(&ctx->arena, Facts);
    *f = (Facts){.ctx = ctx, .file_count = count};
    TcWalker w = {.data = f, .made = ctx, .enter_expr = enter_expr, .leave_expr = leave_expr, .enter_stmt = enter_stmt,
                  .enter_decl = enter_decl, .leave_decl = leave_decl, .enter_accessor = enter_accessor,
                  .leave_accessor = leave_accessor};
    /* Lookups may still register a library type. They report nothing. */
    bool silent = ctx->silent;
    uint32_t gaps = ctx->gap_count;
    ctx->silent = true;
    for (size_t i = 0; i < count; ++i) {
        if (!files[i]) continue;
        ctx->cur_file = (uint32_t)i;
        for (uint32_t d = 0; d < files[i]->decl_count; ++d) tc_walk_decl(&w, files[i]->decls[d]);
    }
    ctx->silent = silent;
    ctx->gap_count = gaps;
}
