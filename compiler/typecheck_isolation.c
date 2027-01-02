#define _POSIX_C_SOURCE 200809L

#include "typecheck_image.h"

/* The actor that a declaration belongs to. Everything is answered from the
 * syntax tree once all types are known, and kept per declaration. */

typedef struct IsolationEntry {
    const AstDecl *key;
    const AstDecl *container;      /* the type or extension it is written in */
    uint32_t owner;                /* the type itself, or the type of a member; TC_NO_INDEX for a global */
    uint32_t file;
    enum { PENDING = 0, ACTIVE, DONE } state;
    TcIsolation isolation;
    TcEffect around;               /* of a local type: whether the code around it is the main actor's */
} IsolationEntry;

struct TcIsolationMap {
    IsolationEntry *entries;
    uint32_t count, cap;
    bool script;                   /* the file has statements */
    bool script_on_main;           /* they and the variables beside them are the main actor's */
    /* Per file, whether a declaration without an isolation is the main actor's; `imported` for the
     * files of other modules. */
    bool *defaults, *imported;
    uint32_t file_count, imported_count;
};

static const TcIsolation unknown_isolation = {TC_ISOLATION_UNKNOWN, NULL, false, false, false};
static const TcIsolation no_isolation = {TC_ISOLATION_NONE, NULL, false, false, false};

static IsolationEntry *find_entry(const TcIsolationMap *map, const AstDecl *d) {
    uint32_t i = (uint32_t)(((uintptr_t)d >> 4) * 2654435761u) & (map->cap - 1u);
    while (map->entries[i].key && map->entries[i].key != d) i = (i + 1u) & (map->cap - 1u);
    return &map->entries[i];
}

static IsolationEntry *add_entry(TcContext *ctx, TcIsolationMap *map, const AstDecl *d) {
    if ((map->count + 1u) * 2u > map->cap) {
        TcIsolationMap grown = *map;
        grown.cap = map->cap ? map->cap * 2u : 256u;
        grown.entries = ARENA_ALLOC_N(&ctx->arena, IsolationEntry, grown.cap);
        for (uint32_t i = 0; i < map->cap; ++i)
            if (map->entries[i].key) *find_entry(&grown, map->entries[i].key) = map->entries[i];
        *map = grown;
    }
    IsolationEntry *e = find_entry(map, d);
    if (!e->key) {
        *e = (IsolationEntry){.key = d, .owner = TC_NO_INDEX, .around = TC_EFFECT_UNKNOWN};
        ++map->count;
    }
    return e;
}

static bool is_type_decl(const AstDecl *d) {
    return d->kind == DECL_STRUCT || d->kind == DECL_CLASS || d->kind == DECL_ENUM || d->kind == DECL_ACTOR ||
           d->kind == DECL_PROTOCOL || d->kind == DECL_EXTENSION;
}

static void add_written(TcContext *ctx, TcIsolationMap *map, const AstDecl *d, const AstDecl *container, uint32_t file) {
    if (!d) return;
    if (d->kind == DECL_IF_CONFIG) {
        for (uint32_t c = 0; c < d->as.if_config.clause_count; ++c)
            for (uint32_t i = 0; i < d->as.if_config.clauses[c].decl_count; ++i)
                add_written(ctx, map, d->as.if_config.clauses[c].decls[i], container, file);
        return;
    }
    IsolationEntry *e = add_entry(ctx, map, d);
    e->container = container;
    e->file = file;
    if (!is_type_decl(d)) return;
    for (uint32_t i = 0; i < d->as.type_decl.member_count; ++i)
        add_written(ctx, map, d->as.type_decl.members[i], d, file);
}

/* `using @MainActor` is kept as a call with one name. */
static TcEffect file_default(const AstDecl *d) {
    const AstStmt *s = d && d->kind == DECL_STMT ? d->as.stmt_decl.stmt : NULL;
    const AstExpr *e = s && s->kind == STMT_EXPR ? s->as.expr : NULL;
    if (!e || e->kind != EXPR_CALL || !e->as.call.callee || e->as.call.callee->kind != EXPR_IDENT ||
        !sv_eq_cstr(e->as.call.callee->as.ident.name, "using") || e->as.call.arg_count != 1 ||
        e->as.call.args[0].value->kind != EXPR_IDENT) return TC_EFFECT_UNKNOWN;
    return sv_eq_cstr(e->as.call.args[0].value->as.ident.name, "@MainActor") ? TC_EFFECT_YES : TC_EFFECT_NO;
}

static bool main_actor_by_default(const TcIsolationMap *map, uint32_t file) {
    if (tc_is_imported(file)) return file - TC_IMPORTED_FILES < map->imported_count && map->imported[file - TC_IMPORTED_FILES];
    return file < map->file_count && map->defaults[file];
}

/* `using` in a file overrides the setting of its module. */
static void add_files(TcContext *ctx, TcIsolationMap *map, const SourceFile *const *files, size_t count,
                      uint32_t first, bool main_actor, bool *defaults) {
    for (size_t f = 0; f < count; ++f) {
        defaults[f] = main_actor;
        for (uint32_t i = 0; files[f] && i < files[f]->decl_count; ++i) {
            TcEffect written = file_default(files[f]->decls[i]);
            if (written != TC_EFFECT_UNKNOWN) defaults[f] = written == TC_EFFECT_YES;
            add_written(ctx, map, files[f]->decls[i], NULL, first + (uint32_t)f);
        }
    }
}

typedef struct FindAwait {
    bool found;
} FindAwait;

static bool await_in_expr(void *data, const AstExpr *e) {
    ((FindAwait *)data)->found |= e->kind == EXPR_AWAIT;
    return e->kind != EXPR_CLOSURE;
}

static bool await_in_decl(void *data, const AstDecl *d) {
    (void)data;
    return d->kind == DECL_STMT || d->kind == DECL_VAR || d->kind == DECL_LET;
}

/* The statements of a script run on the main actor. Before language mode 6 the compiler only took
 * that into account when one of them waits. */
static bool runs_on_main(const TcContext *ctx, const SourceFile *file) {
    if (!ctx->opts.language_mode || ctx->opts.language_mode >= 6u) return true;
    FindAwait search = {false};
    TcWalker w = {.data = &search, .enter_expr = await_in_expr, .enter_decl = await_in_decl, .no_accessors = true};
    for (uint32_t k = 0; k < file->decl_count && !search.found; ++k) tc_walk_decl(&w, file->decls[k]);
    return search.found;
}

void tc_isolation_map_add_typedefs(TcContext *ctx, TcIsolationMap *map, uint32_t from) {
    for (uint32_t i = from; i < ctx->typedef_count; ++i) {
        const TcTypeDef *td = &ctx->typedefs[i];
        if (td->ast_decl && td->ast_decl->kind != DECL_TYPEALIAS) {
            IsolationEntry *e = add_entry(ctx, map, td->ast_decl);
            e->owner = i;
            e->file = td->file;
        }
        for (uint32_t m = 0; td->ast_decl && td->ast_decl->kind != DECL_TYPEALIAS && td->ast_decl->kind != DECL_EXTENSION &&
                             m < td->ast_decl->as.type_decl.member_count; ++m) {
            /* An accessor-only declaration or a deinit is not among the members. */
            if (!td->ast_decl->as.type_decl.members[m]) continue;
            IsolationEntry *e = add_entry(ctx, map, td->ast_decl->as.type_decl.members[m]);
            if (!e->container) e->container = td->ast_decl, e->file = td->file;
        }
        for (uint32_t m = 0; m < td->member_count; ++m) {
            if (!td->members[m].ast_decl) continue;
            IsolationEntry *e = add_entry(ctx, map, td->members[m].ast_decl);
            if (e->owner == TC_NO_INDEX) e->owner = i;
            if (!e->container) e->container = td->ast_decl, e->file = td->members[m].file; /* a type inside a function */
        }
    }
}

TcIsolationMap *tc_isolation_map(TcContext *ctx, const SourceFile *const *files, size_t count) {
    TcIsolationMap *map = ARENA_ALLOC(&ctx->arena, TcIsolationMap);
    add_entry(ctx, map, (const AstDecl *)map); /* so that a lookup always finds a table */
    map->file_count = (uint32_t)count;
    map->defaults = ARENA_ALLOC_N(&ctx->arena, bool, count + 1u);
    add_files(ctx, map, files, count, 0, ctx->opts.default_main_actor, map->defaults);
    const TcModule *last = ctx->module_count ? &ctx->modules[ctx->module_count - 1u] : NULL;
    map->imported_count = last ? last->first_file - TC_IMPORTED_FILES + (uint32_t)last->source.file_count : 0;
    map->imported = ARENA_ALLOC_N(&ctx->arena, bool, map->imported_count + 1u);
    for (uint32_t i = 0; i < ctx->module_count; ++i) {
        const TcModule *m = &ctx->modules[i];
        if (m->ordered) /* the others were not read */
            add_files(ctx, map, m->source.files, m->source.file_count, m->first_file, m->source.default_main_actor,
                      map->imported + (m->first_file - TC_IMPORTED_FILES));
    }
    for (uint32_t i = 0; count == 1 && files[0] && i < files[0]->decl_count; ++i)
        if (files[0]->decls[i] && files[0]->decls[i]->kind == DECL_STMT &&
            file_default(files[0]->decls[i]) == TC_EFFECT_UNKNOWN) map->script = true;
    map->script_on_main = map->script && runs_on_main(ctx, files[0]);
    tc_isolation_map_add_typedefs(ctx, map, 0);
    return map;
}

TcType *tc_main_actor(TcContext *ctx) {
    StrView name = sv_from_cstr("MainActor");
    uint32_t tid = tc_find_typedef_idx(ctx, name);
    if (tid == TC_NO_INDEX) tid = tc_sdk_find_and_register_type(ctx, sv_from_cstr("_Concurrency"), name);
    return tc_mk_nominal(ctx, sv_from_cstr("_Concurrency"), name, NULL, 0, tid);
}

static TcIsolation on_actor(TcType *actor) {
    return (TcIsolation){.kind = TC_ISOLATION_GLOBAL_ACTOR, .actor = actor};
}

static TcIsolation by_default_on_main(TcContext *ctx) {
    TcIsolation result = on_actor(tc_main_actor(ctx));
    result.is_default = true;
    return result;
}

/* What the attributes and modifiers of a declaration say, if anything. */
bool tc_written_isolation(TcContext *ctx, const AstAttrList *attrs, uint64_t mods, TcIsolation *out) {
    if (mods & MOD_NONISOLATED) {
        *out = no_isolation;
        out->is_nonisolated = true;
        return true;
    }
    for (uint32_t i = 0; i < attrs->count; ++i) {
        StrView name = tc_attribute_name(ctx, &attrs->items[i]);
        TcType *actor = NULL;
        if (sv_eq_cstr(name, "concurrent")) *out = no_isolation, out->is_nonisolated = true;
        else if (tc_names_main_actor(name)) *out = on_actor(tc_main_actor(ctx));
        else if (sv_eq_cstr(name, "IBAction")) {
            *out = on_actor(tc_main_actor(ctx));
            out->is_preconcurrency = true;
        }
        else if (sv_eq_cstr(name, "_dynamicReplacement")) *out = unknown_isolation; /* that of what it replaces */
        else if ((actor = tc_global_actor(ctx, name)) != NULL) *out = on_actor(actor);
        else continue;
        return true;
    }
    return false;
}

/* `isolated` before a parameter's type gives the function that isolation.
 * An optional one stands for whatever the caller runs on. */
const AstParam *tc_isolated_parameter(const AstDecl *d) {
    if (d->kind != DECL_FUNC && d->kind != DECL_INIT && d->kind != DECL_SUBSCRIPT) return NULL;
    for (uint32_t i = 0; i < d->as.func_decl.param_count; ++i) {
        const AstType *t = d->as.func_decl.params[i].type;
        for (; t && t->kind == TYPE_ATTRIBUTED; t = t->as.attributed.inner)
            if (ast_has_specifier(t, "isolated")) return &d->as.func_decl.params[i];
    }
    return NULL;
}

static uint32_t named_type(TcContext *ctx, StrView name) {
    uint32_t tid = tc_find_typedef_idx(ctx, name);
    return tid != TC_NO_INDEX ? tid : tc_sdk_find_and_register_type(ctx, sv_empty(), name);
}

/* The type that a declaration in `file` names, seen from inside `owner`. */
static uint32_t written_type(TcContext *ctx, uint32_t owner, uint32_t file, const AstType *t) {
    while (t && t->kind == TYPE_ATTRIBUTED) t = t->as.attributed.inner;
    if (!t || t->kind != TYPE_NAMED) return TC_NO_INDEX;
    TcTypeScope saved = {ctx->cur_self_type, ctx->cur_owner_idx, ctx->active_gen_count, ctx->in_extension};
    uint32_t around = ctx->cur_file;
    ctx->cur_file = file;
    ctx->cur_self_type = NULL;
    ctx->cur_owner_idx = owner;
    TcNameRef named;
    TcType *base = NULL;
    if (!tc_lookup_written_type(ctx, t, &named, &base)) named = (TcNameRef){.tid = TC_NO_INDEX};
    if (named.tid != TC_NO_INDEX && ctx->typedefs[named.tid].kind == TC_NOM_TYPEALIAS)
        named.alias = tc_alias_target(ctx, named.tid);
    if (named.alias) {
        const TcType *to = tc_unwrap_alias(ctx, tc_resolve(ctx, named.alias));
        named.tid = to->kind == TC_TY_NOMINAL && to->as.nominal.type_def_idx < ctx->typedef_count
                  ? to->as.nominal.type_def_idx : TC_NO_INDEX;
    }
    ctx->cur_file = around;
    ctx->cur_self_type = saved.self;
    ctx->cur_owner_idx = saved.owner;
    return named.tid;
}

static bool is_sendable_marker(StrView name) {
    return sv_eq_cstr(name, "Sendable") || sv_eq_cstr(name, "SendableMetatype");
}

/* Whether what conforms to a protocol has to be Sendable, itself or its metatype. */
static bool demands_sendable(TcContext *ctx, uint32_t protocol, unsigned depth) {
    if (ctx->typedefs[protocol].kind != TC_NOM_PROTOCOL || depth > 8u) return false;
    for (uint32_t i = 0; i < ctx->typedefs[protocol].inherit_count; ++i) {
        StrView name = ctx->typedefs[protocol].inherits[i];
        if (is_sendable_marker(name)) return true;
        uint32_t next = named_type(ctx, name);
        if (next != TC_NO_INDEX && next != protocol && demands_sendable(ctx, next, depth + 1u)) return true;
    }
    return false;
}

bool tc_demands_sendable(TcContext *ctx, uint32_t protocol) {
    return demands_sendable(ctx, protocol, 0);
}

/* The main actor as the default isolation leaves out types whose declaration names a protocol that
 * asks for Sendable, since values of those are meant for every actor. Sendable itself is no such
 * protocol, and neither is a conformance that an extension adds. */
static TcEffect stands_apart(TcContext *ctx, const TcIsolationMap *map, uint32_t tid) {
    const AstDecl *d = ctx->typedefs[tid].ast_decl;
    if (ctx->typedefs[tid].kind == TC_NOM_PROTOCOL) return TC_EFFECT_NO;
    if (!d || d->kind == DECL_TYPEALIAS) {
        /* The table does not tell which conformances come from extensions. */
        for (uint32_t i = 0; i < ctx->typedefs[tid].inherit_count; ++i) {
            StrView name = ctx->typedefs[tid].inherits[i];
            uint32_t protocol = is_sendable_marker(name) ? TC_NO_INDEX : named_type(ctx, name);
            if (protocol != TC_NO_INDEX && demands_sendable(ctx, protocol, 0)) return TC_EFFECT_UNKNOWN;
        }
        return TC_EFFECT_NO;
    }
    const IsolationEntry *e = find_entry(map, d);
    TcEffect result = TC_EFFECT_NO;
    uint32_t file = e->key ? e->file : ctx->cur_file;
    for (uint32_t i = 0; i < d->as.type_decl.inherit_count; ++i) {
        const AstType *t = d->as.type_decl.inherits[i];
        if (t && t->kind == TYPE_SUPPRESSED) continue;
        uint32_t protocol = written_type(ctx, tid, file, t);
        if (protocol == TC_NO_INDEX) result = TC_EFFECT_UNKNOWN;
        else if (!is_sendable_marker(ctx->typedefs[protocol].name) && demands_sendable(ctx, protocol, 0)) return TC_EFFECT_YES;
    }
    return result;
}

static bool on_main_actor(const TcIsolation *i) {
    return i->kind == TC_ISOLATION_GLOBAL_ACTOR && i->actor && i->actor->kind == TC_TY_NOMINAL &&
           sv_eq_cstr(i->actor->as.nominal.name, "MainActor");
}

static bool has_main_actor_parent(TcContext *ctx, uint32_t protocol, unsigned depth) {
    for (uint32_t i = 0; i < ctx->typedefs[protocol].inherit_count && depth < 8u; ++i) {
        uint32_t next = named_type(ctx, ctx->typedefs[protocol].inherits[i]);
        if (next == TC_NO_INDEX || next == protocol) continue;
        uint32_t table = ctx->typedefs[next].sdk_v2_type_idx;
        if (table != TC_NO_INDEX && (ctx->opts.sdk_v2->types[table].flags & SDK_V2_TYPE_FLAG_MAIN_ACTOR)) return true;
        if (has_main_actor_parent(ctx, next, depth + 1u)) return true;
    }
    return false;
}

static TcIsolation library_type_isolation(TcContext *ctx, uint32_t tid) {
    const TcTypeDef *td = &ctx->typedefs[tid];
    if (ctx->opts.sdk_v2 && td->sdk_v2_type_idx != TC_NO_INDEX) {
        uint32_t flags = ctx->opts.sdk_v2->types[td->sdk_v2_type_idx].flags;
        if (flags & SDK_V2_TYPE_FLAG_MAIN_ACTOR) {
            /* The table does not tell which of these are @preconcurrency; most are. */
            TcIsolation main = on_actor(tc_main_actor(ctx));
            main.is_preconcurrency = true;
            return main;
        }
        /* Headers do not record the actor of a class. A protocol free of the main actor can refine
         * one that belongs to it, and then some of its requirements do too. */
        return (flags & (SDK_V2_TYPE_FLAG_OBJC | SDK_V2_TYPE_FLAG_FROM_C_HEADER)) ||
               (td->kind == TC_NOM_PROTOCOL && has_main_actor_parent(ctx, tid, 0)) ? unknown_isolation : no_isolation;
    }
    return td->is_builtin ? no_isolation : unknown_isolation;
}

static TcIsolation type_isolation(TcContext *ctx, TcIsolationMap *map, uint32_t tid);

/* Whether the main actor as the default isolation applies to something written in `container`. What
 * is around decides: nothing inside an actor or a nonisolated type has a default. An extension
 * without an isolation starts anew, whatever its type is. */
static TcEffect default_reaches(TcContext *ctx, TcIsolationMap *map, const AstDecl *container) {
    if (!container) return TC_EFFECT_YES;
    TcIsolation one;
    const IsolationEntry *e = find_entry(map, container);
    if (!e->key) return TC_EFFECT_UNKNOWN;
    if (container->kind != DECL_EXTENSION) {
        one = e->owner == TC_NO_INDEX ? unknown_isolation : type_isolation(ctx, map, e->owner);
        return one.kind == TC_ISOLATION_UNKNOWN ? TC_EFFECT_UNKNOWN : on_main_actor(&one) ? TC_EFFECT_YES : TC_EFFECT_NO;
    }
    if (tc_written_isolation(ctx, &container->attrs, container->mods, &one))
        return on_main_actor(&one) ? TC_EFFECT_YES : TC_EFFECT_NO;
    uint32_t tid = written_type(ctx, TC_NO_INDEX, e->file, container->as.type_decl.ext_type);
    if (tid == TC_NO_INDEX) return TC_EFFECT_UNKNOWN;
    if (tc_is_actor_type(ctx, tid)) return TC_EFFECT_NO;
    TcEffect apart = stands_apart(ctx, map, tid);
    return apart == TC_EFFECT_UNKNOWN ? apart : apart == TC_EFFECT_YES ? TC_EFFECT_NO : TC_EFFECT_YES;
}

/* A wrapper whose value belongs to a global actor puts the property there. */
static TcIsolation wrapper_isolation(TcContext *ctx, TcIsolationMap *map, const TcMemberDef *m) {
    for (uint32_t i = 0; m->wrapping && i < m->wrapping->count; ++i) {
        const TcMemberDef *value = &m->wrapping->levels[i].property;
        TcIsolation one = no_isolation;
        if (value->ast_decl) {
            one = tc_declared_isolation(ctx, map, value->ast_decl);
        } else if (value->origin == TC_ORIGIN_SDK && value->library) {
            TcDeclRef ref = {.kind = TC_REF_PROPERTY, .origin = TC_ORIGIN_SDK, .library = value->library};
            one = tc_library_isolation(ctx, &ref);
            one.is_preconcurrency = true; /* the table does not tell */
        }
        if (one.kind == TC_ISOLATION_GLOBAL_ACTOR) return one;
    }
    return no_isolation;
}

static bool before_mode_6(const TcContext *ctx) {
    return ctx->opts.language_mode && ctx->opts.language_mode < 6u;
}

/* What a protocol asks of the types that conform to it. Before language mode 6 its own requirements
 * did not take the actor of a protocol that it inherits, but such types did. */
static TcIsolation conforming_isolation(TcContext *ctx, TcIsolationMap *map, uint32_t tid, unsigned depth) {
    TcIsolation result = type_isolation(ctx, map, tid);
    if (!before_mode_6(ctx) || result.kind != TC_ISOLATION_NONE || ctx->typedefs[tid].kind != TC_NOM_PROTOCOL ||
        !ctx->typedefs[tid].ast_decl || depth > 8u) return result;
    for (uint32_t i = 0; i < ctx->typedefs[tid].inherit_count; ++i) {
        uint32_t next = tc_find_typedef_idx(ctx, ctx->typedefs[tid].inherits[i]);
        if (next == TC_NO_INDEX || next == tid) continue;
        TcIsolation one = conforming_isolation(ctx, map, next, depth + 1u);
        if (one.kind != TC_ISOLATION_NONE) return one;
    }
    return result;
}

/* An attribute on the type, else the superclass or a protocol named where the type is declared.
 * Protocols of different actors cancel each other. */
static TcIsolation inferred_type_isolation(TcContext *ctx, TcIsolationMap *map, uint32_t tid, const AstDecl *d,
                                           const IsolationEntry *entry) {
    TcIsolation result = no_isolation;
    const AstDecl *container = entry->container;
    TcEffect around = entry->around;
    uint32_t file = entry->file;
    bool open = false, clash = false;
    uint32_t named = d->kind == DECL_PROTOCOL && before_mode_6(ctx) ? 0 : d->as.type_decl.inherit_count;
    for (uint32_t i = 0; i < named; ++i) {
        const AstType *t = d->as.type_decl.inherits[i];
        while (t && t->kind == TYPE_ATTRIBUTED) t = t->as.attributed.inner;
        if (t && t->kind == TYPE_SUPPRESSED) continue; /* ~Copyable */
        if (t && t->kind == TYPE_NAMED && sv_eq_cstr(t->as.named.name.name, "AnyObject")) continue;
        uint32_t base = written_type(ctx, tid, file, t);
        TcIsolation one = base == TC_NO_INDEX ? unknown_isolation : conforming_isolation(ctx, map, base, 0);
        if (one.kind == TC_ISOLATION_UNKNOWN) open = true;
        else if (ctx->typedefs[base].kind == TC_NOM_CLASS && (one.kind == TC_ISOLATION_GLOBAL_ACTOR || one.is_nonisolated)) return one;
        else if (one.kind != TC_ISOLATION_GLOBAL_ACTOR) continue;
        else if (result.kind == TC_ISOLATION_GLOBAL_ACTOR && !tc_same_actor(&one, &result)) clash = true;
        else result = one;
    }
    if (result.kind == TC_ISOLATION_GLOBAL_ACTOR && !clash) return result;
    for (uint32_t i = 0; before_mode_6(ctx) && !clash && i < ctx->typedefs[tid].member_count; ++i) {
        const TcMemberDef m = ctx->typedefs[tid].members[i];
        if (m.is_static || !m.ast_decl || m.kind != TC_MEM_VAR) continue;
        TcIsolation one = wrapper_isolation(ctx, map, &m);
        if (one.kind != TC_ISOLATION_GLOBAL_ACTOR) continue;
        if (result.kind == TC_ISOLATION_GLOBAL_ACTOR && !tc_same_actor(&one, &result)) clash = true;
        else result = one;
    }
    if (result.kind == TC_ISOLATION_GLOBAL_ACTOR && !clash) return result;
    if (open) return unknown_isolation;
    if (!main_actor_by_default(map, file)) return no_isolation;
    TcEffect reaches = ctx->typedefs[tid].is_local ? around : default_reaches(ctx, map, container);
    TcEffect apart = reaches == TC_EFFECT_YES ? stands_apart(ctx, map, tid) : TC_EFFECT_NO;
    if (reaches == TC_EFFECT_UNKNOWN || apart == TC_EFFECT_UNKNOWN) return unknown_isolation;
    return reaches == TC_EFFECT_YES && apart == TC_EFFECT_NO ? by_default_on_main(ctx) : no_isolation;
}

static bool predates_concurrency(const AstDecl *d) {
    for (uint32_t i = 0; d && i < d->attrs.count; ++i)
        if (sv_eq_cstr(d->attrs.items[i].name, "@preconcurrency")) return true;
    return false;
}

/* Who made the checker may know better which actor a declaration belongs to. What only matters for errors stays: whether
 * that is written, and whether it is older than concurrency. */
static void ask_isolation(TcContext *ctx, const TcIsolationMap *map, const AstDecl *d, uint32_t owner, uint32_t file,
                          TcIsolation *result) {
    TcGivenIsolation given = {TC_ISOLATION_UNKNOWN, false, NULL, false};
    if (!ctx->opts.isolation || (owner != TC_NO_INDEX && ctx->typedefs[owner].is_local) ||
        !ctx->opts.isolation(ctx->opts.isolation_data, d, &given)) return;
    TcIsolation told = {.kind = given.kind};
    if (given.kind == TC_ISOLATION_GLOBAL_ACTOR) {
        const IsolationEntry *actor = given.actor ? find_entry(map, given.actor) : NULL;
        const uint32_t tid = actor && actor->key ? actor->owner : TC_NO_INDEX;
        if (given.on_main) told.actor = tc_main_actor(ctx);
        else if (tid != TC_NO_INDEX) told.actor = tc_build_owner_self_type(ctx, &ctx->typedefs[tid], tid);
        else told = unknown_isolation;
        const IsolationEntry *entry = find_entry(map, d);
        const bool script_let = d->kind == DECL_LET && !d->attrs.count && (!entry->key || !entry->container) &&
                                (!ctx->opts.language_mode || ctx->opts.language_mode >= 6u);
        told.is_default = given.on_main && (main_actor_by_default(map, file) || script_let);
        told.is_preconcurrency = given.older;
    } else if (given.kind == TC_ISOLATION_ACTOR) {
        if (owner == TC_NO_INDEX) told = unknown_isolation;
        else told.actor = tc_build_owner_self_type(ctx, &ctx->typedefs[owner], owner);
    }
    const bool same = told.kind == result->kind && (told.kind != TC_ISOLATION_GLOBAL_ACTOR || tc_same_actor(&told, result));
    if (!same) *result = told;
    else if (told.is_preconcurrency) result->is_preconcurrency = true;
}

static TcIsolation type_isolation(TcContext *ctx, TcIsolationMap *map, uint32_t tid) {
    const AstDecl *d = ctx->typedefs[tid].ast_decl;
    if (!d || d->kind == DECL_TYPEALIAS) return library_type_isolation(ctx, tid);
    IsolationEntry *e = add_entry(ctx, map, d);
    if (e->state == DONE) return e->isolation;
    if (e->state == ACTIVE) return unknown_isolation;
    e->state = ACTIVE;
    TcIsolation result = no_isolation;
    if (!tc_written_isolation(ctx, &d->attrs, d->mods, &result) && d->kind != DECL_ACTOR) {
        IsolationEntry entry = *e;
        result = inferred_type_isolation(ctx, map, tid, d, &entry);
    }
    e = add_entry(ctx, map, d);
    ask_isolation(ctx, map, d, tid, e->file, &result);
    if (predates_concurrency(d)) result.is_preconcurrency = true;    /* its subclasses take that over as well */
    e->isolation = result;
    e->state = DONE;
    return result;
}

/* A type declared in a function takes part in the default isolation if the function does. */
void tc_note_local_type(TcIsolationMap *map, const AstDecl *d, const TcIsolation *around) {
    IsolationEntry *e = find_entry(map, d);
    if (e->key) e->around = around->kind == TC_ISOLATION_UNKNOWN ? TC_EFFECT_UNKNOWN
                          : on_main_actor(around) ? TC_EFFECT_YES : TC_EFFECT_NO;
}

/* Actors, and protocols that only actors conform to: those above the Actor of the library, not one of the program that is
 * called so too. The answer for a protocol is kept, so that each is looked at once. */
bool tc_is_actor_type(TcContext *ctx, uint32_t tid) {
    if (tid >= ctx->typedef_count) return false;
    const AstDecl *d = ctx->typedefs[tid].ast_decl;
    if (ctx->typedefs[tid].kind == TC_NOM_ACTOR) return !d || !(d->mods & MOD_DISTRIBUTED);
    if (ctx->typedefs[tid].kind != TC_NOM_PROTOCOL) return false;
    if (ctx->typedefs[tid].demands_actor) return ctx->typedefs[tid].demands_actor == TC_EFFECT_YES + 1;
    ctx->typedefs[tid].demands_actor = TC_EFFECT_NO + 1;       /* also while it is being asked */
    bool found = !tc_is_program_type(&ctx->typedefs[tid]) && sv_eq_cstr(ctx->typedefs[tid].name, "Actor");
    for (uint32_t i = 0; i < ctx->typedefs[tid].inherit_count && !found; ++i) {
        const StrView name = ctx->typedefs[tid].inherits[i];
        const uint32_t next = tc_find_typedef_idx(ctx, name);
        found = next == TC_NO_INDEX ? sv_eq_cstr(name, "Actor") : tc_is_actor_type(ctx, next);
    }
    if (found) ctx->typedefs[tid].demands_actor = TC_EFFECT_YES + 1;
    return found;
}

static const TcMemberDef *member_of(const TcContext *ctx, uint32_t tid, const AstDecl *d) {
    for (uint32_t i = 0; tid < ctx->typedef_count && i < ctx->typedefs[tid].member_count; ++i)
        if (ctx->typedefs[tid].members[i].ast_decl == d) return &ctx->typedefs[tid].members[i];
    return NULL;
}

/* The same requirement or overridden member: equal names and labels. */
static const AstDecl *matching_member(const TcContext *ctx, uint32_t tid, const TcMemberDef *like) {
    if (tid >= ctx->typedef_count) return NULL;
    for (uint32_t i = 0; i < ctx->typedefs[tid].member_count; ++i) {
        const TcMemberDef *m = &ctx->typedefs[tid].members[i];
        if (!m->ast_decl || m->is_protocol_default || !sv_eq(m->name, like->name) ||
            m->param_count != like->param_count || ast_fixity(m->ast_decl) != ast_fixity(like->ast_decl)) continue;
        uint32_t p = 0;
        while (p < m->param_count && sv_eq(m->params[p].label, like->params[p].label)) ++p;
        if (p == m->param_count) return m->ast_decl;
    }
    return NULL;
}

static bool is_static_member(const AstDecl *d) {
    return (d->mods & (MOD_STATIC | MOD_CLASS)) != 0;
}

/* A witness takes the isolation of its requirement if the conformance is
 * stated by the declaration that contains the witness. */
static TcIsolation witness_isolation(TcContext *ctx, TcIsolationMap *map, const AstDecl *container, uint32_t owner,
                                     uint32_t file, const TcMemberDef *m) {
    if (!container || container->kind == DECL_PROTOCOL) return no_isolation;
    TcIsolation result = no_isolation;
    for (uint32_t i = 0; i < container->as.type_decl.inherit_count; ++i) {
        uint32_t tid = written_type(ctx, container->kind == DECL_EXTENSION ? TC_NO_INDEX : owner, file,
                                    container->as.type_decl.inherits[i]);
        if (tid == TC_NO_INDEX || ctx->typedefs[tid].kind != TC_NOM_PROTOCOL) continue;
        const AstDecl *requirement = matching_member(ctx, tid, m);
        TcIsolation one = requirement ? tc_declared_isolation(ctx, map, requirement) : no_isolation;
        if (one.kind != TC_ISOLATION_GLOBAL_ACTOR) continue;
        /* Requirements on different actors cancel each other. */
        if (result.kind == TC_ISOLATION_GLOBAL_ACTOR && !tc_same_actor(&one, &result)) return no_isolation;
        result = one;
    }
    return result;
}

bool tc_is_stored(const AstDecl *d) {
    if (d->kind == DECL_LET) return true;
    if (d->kind != DECL_VAR) return false;
    for (uint32_t b = 0; b < d->as.var_decl.binding_count; ++b)
        for (uint32_t a = 0; a < d->as.var_decl.bindings[b].accessor_count; ++a) {
            StrView kind = d->as.var_decl.bindings[b].accessors[a].kind;
            if (!sv_eq_cstr(kind, "willSet") && !sv_eq_cstr(kind, "didSet")) return false;
        }
    return true;
}

static bool is_async_member(const AstDecl *d) {
    if (d->mods & MOD_ASYNC) return true;
    for (uint32_t b = 0; d->kind == DECL_VAR && b < d->as.var_decl.binding_count; ++b)
        for (uint32_t a = 0; a < d->as.var_decl.bindings[b].accessor_count; ++a)
            if (d->as.var_decl.bindings[b].accessors[a].is_async) return true;
    return false;
}

static TcIsolation member_isolation(TcContext *ctx, TcIsolationMap *map, const AstDecl *d,
                                    const AstDecl *container, uint32_t owner, uint32_t file) {
    const TcMemberDef *found = member_of(ctx, owner, d);
    TcMemberDef m = found ? *found : (TcMemberDef){0};
    if (d->kind == DECL_ENUM_CASE) return no_isolation;
    TcIsolation result;
    bool extension = container && container->kind == DECL_EXTENSION, by_default = main_actor_by_default(map, file);
    if (extension && tc_written_isolation(ctx, &container->attrs, container->mods, &result)) {
        TcIsolation witness = found && by_default && result.is_nonisolated
                            ? witness_isolation(ctx, map, container, owner, file, &m) : no_isolation;
        return witness.kind == TC_ISOLATION_GLOBAL_ACTOR ? witness : result;
    }
    if (tc_is_actor_type(ctx, owner)) {
        if (is_static_member(d) || d->kind == DECL_DEINIT) return no_isolation;
        if (d->kind == DECL_INIT && !(d->mods & MOD_ASYNC)) return no_isolation;
        return (TcIsolation){.kind = TC_ISOLATION_ACTOR,
                             .actor = tc_build_owner_self_type(ctx, &ctx->typedefs[owner], owner)};
    }
    if (found && (d->mods & MOD_OVERRIDE)) {
        for (uint32_t i = 0; i < ctx->typedefs[owner].inherit_count; ++i) {
            uint32_t base = tc_find_typedef_idx(ctx, ctx->typedefs[owner].inherits[i]);
            for (unsigned depth = 0; base != TC_NO_INDEX && ctx->typedefs[base].kind == TC_NOM_CLASS && depth < 16u;
                 ++depth) {
                const AstDecl *overridden = matching_member(ctx, base, &m);
                if (overridden) {
                    result = tc_declared_isolation(ctx, map, overridden);
                    if (result.kind != TC_ISOLATION_NONE || !is_async_member(d)) return result;
                    result = type_isolation(ctx, map, owner);          /* its callers can hop */
                    return result.kind == TC_ISOLATION_GLOBAL_ACTOR ? result : no_isolation;
                }
                uint32_t next = TC_NO_INDEX;
                for (uint32_t k = 0; k < ctx->typedefs[base].inherit_count && next == TC_NO_INDEX; ++k) {
                    next = tc_find_typedef_idx(ctx, ctx->typedefs[base].inherits[k]);
                    if (next != TC_NO_INDEX && ctx->typedefs[next].kind != TC_NOM_CLASS) next = TC_NO_INDEX;
                }
                base = next;
            }
        }
        return unknown_isolation;
    }
    if (found && m.wrapping) {
        result = wrapper_isolation(ctx, map, &m);
        if (result.kind == TC_ISOLATION_GLOBAL_ACTOR) return result;
    }
    /* `nonisolated` on a type keeps its members from taking the actor of a requirement, unless the
     * main actor is the default: then the conformance itself belongs to an actor. */
    const AstDecl *type = ctx->typedefs[owner].ast_decl;
    if (found && (by_default || !type || !(type->mods & MOD_NONISOLATED))) {
        result = witness_isolation(ctx, map, container, owner, file, &m);
        if (result.kind == TC_ISOLATION_GLOBAL_ACTOR) return result;
    }
    result = type_isolation(ctx, map, owner);
    if (result.kind == TC_ISOLATION_GLOBAL_ACTOR && d->kind == DECL_DEINIT && !(d->mods & MOD_ISOLATED)) return no_isolation;
    if (result.kind == TC_ISOLATION_GLOBAL_ACTOR || !extension || !by_default || (type && result.kind == TC_ISOLATION_UNKNOWN))
        return result;
    TcEffect reaches = default_reaches(ctx, map, container);
    return reaches == TC_EFFECT_UNKNOWN ? unknown_isolation : reaches == TC_EFFECT_YES ? by_default_on_main(ctx) : no_isolation;
}

TcIsolation tc_declared_isolation(TcContext *ctx, TcIsolationMap *map, const AstDecl *d) {
    if (!d) return unknown_isolation;
    IsolationEntry *e = find_entry(map, d);
    if (!e->key) return unknown_isolation;
    if (is_type_decl(d)) return e->owner == TC_NO_INDEX ? unknown_isolation : type_isolation(ctx, map, e->owner);
    if (e->state == DONE) return e->isolation;
    if (e->state == ACTIVE) return unknown_isolation;
    e->state = ACTIVE;
    const AstDecl *container = e->container;
    uint32_t owner = e->owner, file = e->file;
    if (owner == TC_NO_INDEX && container) { /* a deinit is not kept with the members */
        const IsolationEntry *outer = find_entry(map, container);
        if (outer->key) owner = outer->owner;
    }
    const AstParam *isolated = tc_isolated_parameter(d);
    TcIsolation result = no_isolation;
    if (isolated) {
        const AstType *t = isolated->type;
        while (t->kind == TYPE_ATTRIBUTED) t = t->as.attributed.inner;
        bool silent = ctx->silent, failed = ctx->spec_had_error;
        ctx->silent = true;
        result = t->kind == TYPE_OPTIONAL ? (TcIsolation){.kind = TC_ISOLATION_CALLER}
                                          : (TcIsolation){.kind = TC_ISOLATION_ACTOR,
                                                          .actor = tc_resolve_ast_type(ctx, t)};
        ctx->silent = silent;
        ctx->spec_had_error = failed;
    } else if (tc_written_isolation(ctx, &d->attrs, d->mods, &result)) {
        /* decided */
    } else if (container) {
        result = owner == TC_NO_INDEX ? unknown_isolation : member_isolation(ctx, map, d, container, owner, file);
        /* The entry point of a program runs on the main actor. */
        bool entry = false;
        for (uint32_t i = 0; owner != TC_NO_INDEX && ctx->typedefs[owner].ast_decl &&
                             i < ctx->typedefs[owner].ast_decl->attrs.count; ++i)
            entry |= sv_eq_cstr(ctx->typedefs[owner].ast_decl->attrs.items[i].name, "@main");
        if (entry && d->kind == DECL_FUNC && is_static_member(d) && !d->as.func_decl.param_count &&
            sv_eq_cstr(d->as.func_decl.name.name, "main")) result = on_actor(tc_main_actor(ctx));
    } else if (d->kind == DECL_VAR) {
        /* Elsewhere it is an error or not shared. */
        const bool of_script = map->script && tc_is_stored(d) && !d->attrs.count;
        result = main_actor_by_default(map, file) || (of_script && map->script_on_main) ? by_default_on_main(ctx)
               : of_script ? no_isolation : unknown_isolation;
    } else if (main_actor_by_default(map, file)) {
        result = by_default_on_main(ctx);
    }
    if (!isolated) ask_isolation(ctx, map, d, owner, file, &result);
    if (predates_concurrency(d) || (container && predates_concurrency(container)) ||
        (owner != TC_NO_INDEX && predates_concurrency(ctx->typedefs[owner].ast_decl))) result.is_preconcurrency = true;
    e = find_entry(map, d);
    e->isolation = result;
    e->state = DONE;
    return result;
}

bool tc_is_script(const TcIsolationMap *map) {
    return map->script;
}

bool tc_script_is_on_main(const TcIsolationMap *map) {
    return map->script_on_main;
}

/* The only file of a program is its main file even without a statement. */
bool tc_may_be_script(const TcIsolationMap *map) {
    return map->script || map->file_count == 1u;
}

/* Where a member is declared: the type it belongs to and the file. */
bool tc_declared_in(const TcIsolationMap *map, const AstDecl *d, uint32_t *owner, uint32_t *file) {
    const IsolationEntry *e = d ? find_entry(map, d) : NULL;
    if (!e || !e->key || e->file == TC_NO_INDEX) return false;
    *owner = e->owner;
    if (e->owner == TC_NO_INDEX && e->container) {
        const IsolationEntry *outer = find_entry(map, e->container);
        if (outer->key) *owner = outer->owner;
    }
    *file = e->file;
    return true;
}

/* What the library table tells about a member or function. */
TcIsolation tc_library_isolation(TcContext *ctx, const TcDeclRef *ref) {
    if (ref->origin != TC_ORIGIN_SDK || !ref->library || !ctx->opts.sdk_v2) return unknown_isolation;
    const SdkSwiftV2 *v2 = ctx->opts.sdk_v2;
    bool function = ref->kind == TC_REF_FUNC || (ref->kind == TC_REF_OPERATOR && !ref->owner_name.len);
    const SdkV2Member *m = function ? NULL : ref->library;
    const SdkV2Func *f = function ? ref->library : NULL;
    if ((m ? m->flags : f->flags) & SDK_V2_MEM_FLAG_MAIN_ACTOR) return on_actor(tc_main_actor(ctx));
    if (strstr(sdk_v2_str(v2, m ? m->param_types_off : f->param_types_off), "isolated (any"))
        return (TcIsolation){.kind = TC_ISOLATION_CALLER};
    if (!m) return no_isolation;
    uint32_t type = m->type_idx < v2->hdr->ntypes ? v2->types[m->type_idx].flags : SDK_V2_TYPE_FLAG_OBJC;
    return type & (SDK_V2_TYPE_FLAG_MAIN_ACTOR | SDK_V2_TYPE_FLAG_OBJC | SDK_V2_TYPE_FLAG_FROM_C_HEADER)
         ? unknown_isolation : no_isolation;
}

/* A function declared in another one, which has the isolation around it. */
void tc_add_isolation(TcContext *ctx, TcIsolationMap *map, const AstDecl *d, TcIsolation isolation) {
    IsolationEntry *e = add_entry(ctx, map, d);
    e->isolation = isolation;
    e->state = DONE;
    e->file = TC_NO_INDEX; /* it is local, see tc_declared_in */
}

bool tc_same_actor(const TcIsolation *a, const TcIsolation *b) {
    return a->kind == b->kind && a->actor && b->actor && a->actor->kind == TC_TY_NOMINAL &&
           b->actor->kind == TC_TY_NOMINAL && sv_eq(a->actor->as.nominal.name, b->actor->as.nominal.name);
}
