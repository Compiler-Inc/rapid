#define _POSIX_C_SOURCE 200809L

#include "typecheck_image.h"

/* Protocols, conformances and associated types, by declaration. Protocols of the program and
 * of the image go through the same code: a protocol is an entry of the type table, and what it
 * demands is a list of rules about `Self` and its members. */

/* `T.Element.Index`: a generic parameter, or `Self` of a protocol, and names of members. */
typedef struct Path {
    TcType *root;
    StrView names[12];
    uint32_t count;
} Path;

typedef struct ProtoRule {
    SdkRequirementKind kind;
    Path subject;                  /* root is not set: it is Self */
    Path same;                     /* the other side, if that is a member of Self too */
    const AstType *other;          /* the other side otherwise */
    uint32_t def;                  /* CONFORMS, SUPERCLASS */
} ProtoRule;

typedef struct ProtoRules {
    ProtoRule *items;
    uint32_t count, cap;
    uint32_t classes, equal;       /* how many of them are SUPERCLASS and SAME_TYPE */
    bool made, unknown;
} ProtoRules;

typedef struct ProtoSet {
    uint32_t *tids;                /* protocols, a refined one before those it refines */
    uint32_t count, cap;
    uint64_t stamp, deps_stamp;
    bool made, making, unknown;
    bool has_class;                /* some of them come from a class that a bound names */
} ProtoSet;

/* A choice that is being tried, or, without a value, one that is being looked for. */
typedef struct Assumed {
    TcType *type;
    StrView name;
    TcType *value;
} Assumed;

/* An extension in the program, from before its members are entered. */
typedef struct SourceExtension {
    const AstDecl *decl;
    uint32_t file;
    const struct SourceExtension *next;
} SourceExtension;

/* All protocols of a parameter or of a member of one, for one state of the scopes around it. */
typedef struct KnownParam {
    uint64_t stamp, deps_stamp;
    uint32_t id;
    ProtoSet *set;
} KnownParam;

/* The value types whose stored types are being looked at, each stored in the one before. */
typedef struct Storing {
    uint32_t tid;
    const struct Storing *around;
} Storing;

typedef struct MemberTypeEntry {
    SdkDeclId nominal;
    uint32_t kind;
    uint32_t scope_key; /* 0 = global/aside, else cur_file + 1 */
    uint32_t hash;
    StrView name;
    SdkDeclId id;
    const AstDecl *ast;
} MemberTypeEntry;

typedef struct ProtoMemberCache {
    uint32_t hash;
    uint32_t scope_and_op;   /* op: 0 = declaring_protocol, 1 = protocol_alias, 2 = declares_member_type */
    const ProtoSet *set;     /* NULL = empty; uniquely identifies a made ProtoSet */
    uint64_t set_stamp;
    StrView name;
    uint32_t result_tid;     /* for op 0/1: proto tid or TC_NO_INDEX; for op 2: 0/1 */
    const AstDecl *decl;     /* for op 1: matching TYPEALIAS decl */
} ProtoMemberCache;

struct TcImageFacts {
    KnownParam stated[256], all[256];
    const SourceExtension **extensions; /* by type entry */
    ProtoSet **sets;               /* by type entry */
    ProtoRules **rules;
    uint32_t cap;
    const TcImageRules **conditions;    /* of an extension, by id */
    MemberTypeEntry *mem_ht;
    uint32_t mem_ht_cap, mem_ht_count;
    ProtoMemberCache *pm_ht;
    uint32_t pm_ht_cap, pm_ht_count;
    Assumed assumed[32];
    uint32_t assumed_count, depth, no_default_witness;
    bool assumed_hit;
    const struct Storing *storing;
    uint32_t stored;               /* how many stored types the question is inside of */
    TcOnce settling;           /* what stored_types_conform found, two entries for each type */
    struct {
        const AstDecl *decl;       /* the last type or extension that was asked about */
        ProtoSet set;
        uint32_t at;               /* place of the last member */
    } beside;
    const TcImageRule *failed;     /* the last rule that did not hold, and for what */
    TcType *failed_for;
    uint32_t copyable, escapable, sendable, bitwise, metatype, error, equatable, hashable, raw;
    const struct Judged *judged;   /* the clauses that are being judged, the innermost first */
    struct HiddenMember *hidden;   /* the types that stand for (some P).A, one for each */
    struct {
        uint32_t var_id;
        TcType *opt;
        uint32_t trail;
    } iuo_vars[64];
    uint32_t iuo_count;
    struct {
        uint32_t proto;
        const AstType *at;
    } in_proto_active[32];
    uint32_t in_proto_count;
    uint32_t settle_depth;
    bool in_settle_eq;
};

struct HiddenMember {
    const TcOpaque *of;
    StrView name;
    TcType *type;
    struct HiddenMember *next;
};

typedef enum RuleMode { RULES_BIND, RULES_FINAL, RULES_ASK } RuleMode;

static TcImageAnswer conforms(TcContext *ctx, TcType *type, uint32_t proto);
static TcImageAnswer superclass_state(TcContext *ctx, TcType *type, uint32_t def, TcType **as);
static TcType *class_bound(TcContext *ctx, TcType *type, bool *unknown);
static TcImageAnswer is_class(TcContext *ctx, TcType *type);
static bool set_has(TcContext *ctx, uint32_t tid, uint32_t proto);
static uint32_t composed_bound(TcContext *ctx, TcType *param, const ProtoSet *set);
static TcImageAnswer check_rules(TcContext *ctx, const TcImageRules *rules, TcSubst *sub, RuleMode mode);
static void path_protocols(TcContext *ctx, const Path *path, uint32_t count, ProtoSet *set);

/* ---- State ---- */

static uint32_t swift_type(TcContext *ctx, const char *name) {
    if (!ctx->opts.image) return TC_NO_INDEX;
    return tc_image_typedef(ctx, sdk_find_nominal(ctx->opts.image, sv_from_cstr("Swift"), sv_from_cstr(name)));
}

static struct TcImageFacts *facts_slow(TcContext *ctx) {
    struct TcImageFacts *f = ctx->image_facts;
    if (!f) {
        f = calloc(1, sizeof(*f));
        if (!f) abort();
        if (ctx->opts.image) {
            f->conditions = calloc(sdk_decl_count(ctx->opts.image) + 1u, sizeof(*f->conditions));
            if (!f->conditions) abort();
        }
        ctx->image_facts = f;
        /* The compiler itself decides about these for types that say nothing. */
        f->copyable = swift_type(ctx, "Copyable");
        f->escapable = swift_type(ctx, "Escapable");
        f->sendable = swift_type(ctx, "Sendable");
        f->bitwise = swift_type(ctx, "BitwiseCopyable");
        f->metatype = swift_type(ctx, "SendableMetatype");
        f->error = swift_type(ctx, "Error");
        f->equatable = swift_type(ctx, "Equatable");
        f->hashable = swift_type(ctx, "Hashable");
        f->raw = swift_type(ctx, "RawRepresentable");
    }
    if (f->cap < ctx->typedef_count) {
        uint32_t cap = ctx->typedef_count * 2u;
        f->sets = realloc(f->sets, cap * sizeof(*f->sets));
        f->rules = realloc(f->rules, cap * sizeof(*f->rules));
        f->extensions = realloc(f->extensions, cap * sizeof(*f->extensions));
        if (!f->sets || !f->rules || !f->extensions) abort();
        memset(f->sets + f->cap, 0, (cap - f->cap) * sizeof(*f->sets));
        memset(f->rules + f->cap, 0, (cap - f->cap) * sizeof(*f->rules));
        memset(f->extensions + f->cap, 0, (cap - f->cap) * sizeof(*f->extensions));
        f->cap = cap;
    }
    return f;
}

static inline struct TcImageFacts *facts(TcContext *ctx) {
    struct TcImageFacts *f = ctx->image_facts;
    return (f && f->cap >= ctx->typedef_count) ? f : facts_slow(ctx);
}

void tc_image_facts_free(TcContext *ctx) {
    struct TcImageFacts *f = ctx->image_facts;
    if (!f) return;
    free(f->sets);
    free(f->rules);
    free(f->extensions);
    free(f->conditions);
    free(f->mem_ht);
    free(f->pm_ht);
    free(f);
    ctx->image_facts = NULL;
}

/* ---- Protocols of a type ---- */

/* The type that `typealias Published = Combine.Published` in a library only gives another name. Any other entry stays as it is. */
static uint32_t behind_name(TcContext *ctx, uint32_t tid) {
    if (tid >= ctx->typedef_count || ctx->typedefs[tid].kind != TC_NOM_TYPEALIAS) return tid;
    SdkImage *sdk = ctx->opts.image;
    SdkDeclId id = tc_image_id(ctx, tid);
    SdkDecl named;
    while (id != SDK_NONE && sdk_decl(sdk, id, &named) && named.kind == DECL_TYPEALIAS) {
        const AstDecl *d = sdk_ast(sdk, id);
        const AstType *to = d && d->kind == DECL_TYPEALIAS && !d->as.alias_decl.generics.param_count ? d->as.alias_decl.aliased_type : NULL;
        for (const AstType *t = to; t; t = t->as.named.base) if (t->kind != TYPE_NAMED || t->as.named.generic_arg_count) return tid;
        id = to ? sdk_type_decl(sdk, to) : SDK_NONE;
    }
    const uint32_t target = id != SDK_NONE ? tc_image_typedef(ctx, id) : TC_NO_INDEX;
    return target == TC_NO_INDEX ? tid : target;
}

/* The same for a generic type, whose arguments come later, and a protocol. */
static uint32_t renamed(TcContext *ctx, uint32_t tid) {
    const uint32_t target = behind_name(ctx, tid);
    if (target >= ctx->typedef_count) return tid;
    const TcTypeDef *to = &ctx->typedefs[target];
    return to->kind == TC_NOM_PROTOCOL || to->gen_param_count > to->outer_gens ? target : tid;
}

/* One name of a path in the image. A name of the standard library is hidden by the same name
 * in any other module; two others with one name are not known, unless a library only gave the other's type its name again. */
static uint32_t library_def(TcContext *ctx, StrView name, bool *several) {
    *several = false;
    uint32_t dot = name.len;
    while (dot && name.ptr[dot - 1u] != '.') --dot;
    SdkDeclId outer = SDK_NONE;
    if (dot) {
        StrView before = sv_make(name.ptr, dot - 1u), last = sv_make(name.ptr + dot, name.len - dot);
        SdkDeclId direct = sdk_find_nominal(ctx->opts.image, before, last);
        if (direct != SDK_NONE) return tc_image_typedef(ctx, direct);
        outer = tc_image_id(ctx, library_def(ctx, before, several));
        if (outer == SDK_NONE) return TC_NO_INDEX;
        name = last;
    }
    SdkIds ids = dot ? sdk_members(ctx->opts.image, outer, name) : sdk_lookup(ctx->opts.image, name);
    uint32_t found = TC_NO_INDEX, local = TC_NO_INDEX;
    bool local_several = false;
    for (uint32_t i = 0; i < ids.count; ++i) {
        if (!tc_image_sees(ctx, ids.ids[i]) || tc_image_hidden(ctx, ids.ids[i])) continue;
        uint32_t tid = tc_image_typedef(ctx, ids.ids[i]);
        if (tid == TC_NO_INDEX || (found != TC_NO_INDEX && tc_image_same_named(ctx, found, tid))) continue;
        if (found != TC_NO_INDEX && behind_name(ctx, found) == behind_name(ctx, tid)) continue;
        bool standard = sv_eq_cstr(ctx->typedefs[tid].module, "Swift");
        if (tc_image_file_sees(ctx, ids.ids[i])) {
            if (local == TC_NO_INDEX || sv_eq_cstr(ctx->typedefs[local].module, "Swift")) local = tid;
            else if (!standard && !tc_image_same_named(ctx, local, tid) && behind_name(ctx, local) != behind_name(ctx, tid))
                local_several = true;
        }
        if (found == TC_NO_INDEX || sv_eq_cstr(ctx->typedefs[found].module, "Swift")) found = tid;
        else if (!standard) *several = true;
    }
    if (*several) {
        if (!local_several && local != TC_NO_INDEX) {
            *several = false;
            return local;
        }
        return TC_NO_INDEX;
    }
    return found;
}

/* A type of a library by the name that the program writes. An unknown type when two modules
 * have one of that name. */
bool tc_image_library_type(TcContext *ctx, StrView name, TcNameRef *out) {
    bool several;
    *out = (TcNameRef){.tid = renamed(ctx, library_def(ctx, name, &several))};
    if (out->tid == TC_NO_INDEX && !several) return false;
    if (several || (ctx->typedefs[out->tid].kind == TC_NOM_TYPEALIAS && !tc_image_alias_target(ctx, out->tid)))
        *out = (TcNameRef){.tid = TC_NO_INDEX, .alias = tc_mk_unknown(ctx)};
    return true;
}

static uint32_t type_in(TcContext *ctx, StrView module, StrView name) {
    SdkDeclId id = sdk_find_nominal_in_mode(ctx->opts.image, module, name, ctx->opts.language_mode ? ctx->opts.language_mode : 6u);
    if (id != SDK_NONE) return tc_image_typedef(ctx, id);
    SdkModuleId m = sdk_find_module(ctx->opts.image, module);
    if (m == SDK_NONE) return TC_NO_INDEX;
    /* What a module passes on is named with it too: `Foundation.pid_t`. */
    const SdkIds reach = sdk_module_reach(ctx->opts.image, m);
    uint32_t found = TC_NO_INDEX;
    for (uint32_t k = 0; k < reach.count && found == TC_NO_INDEX; ++k) {
        SdkIds ids = sdk_lookup_in(ctx->opts.image, reach.ids[k], name);
        for (uint32_t i = 0; i < ids.count && found == TC_NO_INDEX; ++i)
            if (tc_image_sees(ctx, ids.ids[i])) found = tc_image_typedef(ctx, ids.ids[i]);
    }
    return renamed(ctx, found);
}

uint32_t tc_image_type_in(TcContext *ctx, StrView module, StrView name) {
    const SdkImage *sdk = ctx->opts.image;
    if (!sdk) return TC_NO_INDEX;
    const TcModule *local = tc_source_module(ctx, module);
    if (local && !local->source.from_c && !tc_image_in_aside(ctx)) return TC_NO_INDEX;
    uint32_t found = type_in(ctx, module, name);
    /* The standard library stands for the modules that come with it: `Swift.Regex`. */
    static const char *const with_it[] = {"_Concurrency", "_StringProcessing"};
    for (size_t i = 0; found == TC_NO_INDEX && sv_eq_cstr(module, "Swift") && i < 2u; ++i)
        found = type_in(ctx, sv_from_cstr(with_it[i]), name);
    const SdkModuleId named = sdk_find_module(sdk, module);
    for (uint32_t i = 0; found == TC_NO_INDEX && named != SDK_NONE && i < sdk_overlay_count(sdk); ++i) {
        SdkOverlay o;
        if (!sdk_overlay(sdk, i, &o) || o.declares != named) continue;
        SdkIds ids = sdk_lookup_in(sdk, o.module, name);
        for (uint32_t k = 0; k < ids.count && found == TC_NO_INDEX; ++k)
            if (tc_image_sees(ctx, ids.ids[k])) found = tc_image_typedef(ctx, ids.ids[k]);
    }
    return found;
}

static uint32_t unwrap_alias_def(TcContext *ctx, uint32_t tid) {
    tid = renamed(ctx, tid);
    if (tid == TC_NO_INDEX || ctx->typedefs[tid].kind != TC_NOM_TYPEALIAS) return tid;
    TcType *target = tc_image_id(ctx, tid) != SDK_NONE ? tc_image_alias_target(ctx, tid) : tc_alias_target(ctx, tid);
    target = target ? tc_unwrap_alias(ctx, tc_resolve(ctx, target)) : NULL;
    return target ? tc_get_type_def_for_type(ctx, target) : TC_NO_INDEX;
}

/* A name in an inheritance clause of the program, or in a bound. */
uint32_t tc_image_named_def(TcContext *ctx, StrView name) {
    bool several;
    uint32_t tid = ctx->opts.image ? tc_find_own_type(ctx, name) : TC_NO_INDEX;
    if (tid == TC_NO_INDEX) tid = tc_find_typedef_idx(ctx, name);
    if (!ctx->opts.image) return tid;
    const bool not_bound = tid != TC_NO_INDEX &&
                           ctx->typedefs[tid].kind != TC_NOM_PROTOCOL &&
                           ctx->typedefs[tid].kind != TC_NOM_CLASS &&
                           ctx->typedefs[tid].kind != TC_NOM_TYPEALIAS;
    if (tid == TC_NO_INDEX || not_bound ||
        (!ctx->typedefs[tid].ast_decl && !ctx->typedefs[tid].is_from_rmod &&
         !ctx->typedefs[tid].part_count && tc_image_id(ctx, tid) == SDK_NONE)) {
        uint32_t lib = library_def(ctx, name, &several);
        if (lib != TC_NO_INDEX || !not_bound) tid = lib;
    }
    return unwrap_alias_def(ctx, tid);
}

/* Names before this one come from a table that the image replaces. */
static uint32_t first_own_name(const TcContext *ctx, uint32_t tid) {
    const TcTypeDef *td = &ctx->typedefs[tid];
    if (td->ast_decl || td->is_from_rmod || !td->image_id) return 0;
    return td->is_extended ? td->library_inherits : td->inherit_count;
}

static bool has_def(const uint32_t *tids, uint32_t count, uint32_t tid) {
    for (uint32_t i = 0; i < count; ++i)
        if (tids[i] == tid) return true;
    return false;
}

static void add_def(TcContext *ctx, ProtoSet *set, uint32_t tid) {
    if (has_def(set->tids, set->count, tid)) return;
    if (set->count == set->cap) {
        uint32_t cap = set->cap ? set->cap * 2u : 8u;
        uint32_t *more = ARENA_ALLOC_N(&ctx->arena, uint32_t, cap);
        if (set->count) memcpy(more, set->tids, set->count * sizeof(*more));
        set->tids = more;
        set->cap = cap;
    }
    set->tids[set->count++] = tid;
}

static const ProtoSet *protocols_of(TcContext *ctx, uint32_t tid);

static void add_all(TcContext *ctx, ProtoSet *set, uint32_t tid) {
    if (tid == TC_NO_INDEX) {
        set->unknown = true;
        return;
    }
    const ProtoSet *more = protocols_of(ctx, tid);
    for (uint32_t i = 0; i < more->count; ++i) add_def(ctx, set, more->tids[i]);
    if (more->unknown) set->unknown = true;
    if (ctx->typedefs[tid].kind == TC_NOM_CLASS) set->has_class = true;
}

static uint64_t set_stamp(const TcContext *ctx, uint32_t tid) {
    const TcTypeDef *td = &ctx->typedefs[tid];
    uint64_t added = tid < ctx->image_facts->cap ? (uint64_t)(uintptr_t)ctx->image_facts->extensions[tid] : 0;
    return ((uint64_t)(uintptr_t)td->conditional << 16) ^ (added << 20) ^ ((uint64_t)td->inherit_count << 8) ^ tc_import_key(ctx);
}

/* One that refines another has more protocols than that one. */
static void sort_refined_first(TcContext *ctx, ProtoSet *set) {
    for (uint32_t i = 1; i < set->count; ++i) {
        uint32_t tid = set->tids[i], size = protocols_of(ctx, tid)->count, k = i;
        for (; k && protocols_of(ctx, set->tids[k - 1u])->count < size; --k) set->tids[k] = set->tids[k - 1u];
        set->tids[k] = tid;
    }
}

void tc_image_note_extension(TcContext *ctx, uint32_t tid, const AstDecl *d, uint32_t file) {
    SourceExtension *e = ARENA_ALLOC(&ctx->arena, SourceExtension);
    struct TcImageFacts *f = facts(ctx);
    *e = (SourceExtension){.decl = d, .file = file, .next = f->extensions[tid]};
    f->extensions[tid] = e;
}

static bool has_attribute(const AstAttrList *attrs, const char *name) {
    for (uint32_t i = 0; i < attrs->count; ++i)
        if (sv_eq_cstr(attrs->items[i].name, name)) return true;
    return false;
}

static bool is_unavailable(const AstAttrList *attrs) {
    static const char word[] = "unavailable";
    for (uint32_t i = 0; i < attrs->count; ++i) {
        StrView args = attrs->items[i].raw_args;
        if (!sv_eq_cstr(attrs->items[i].name, "@available") || !memchr(args.ptr, '*', args.len)) continue;
        for (uint32_t k = 0; k + sizeof(word) - 1u <= args.len && args.ptr[k] != '"'; ++k)
            if (!memcmp(args.ptr + k, word, sizeof(word) - 1u)) return true;
    }
    return false;
}

/* A declaration's inheritance clause is outside its own body. Use the names
 * recorded there before extensions added their own conformances. An extension
 * states its conformances at the top of its file. */
static uint32_t inherit_def(TcContext *ctx, StrView name, const uint32_t *tids, uint32_t i) {
    if (tids && tids[i] != TC_NO_INDEX && tids[i] < ctx->typedef_count)
        return unwrap_alias_def(ctx, tids[i]);
    return tc_image_named_def(ctx, name);
}

static TcNameList extension_names(TcContext *ctx, const AstDecl *d, uint32_t file) {
    if (d->kind != DECL_EXTENSION) {
        const uint32_t tid = tc_typedef_of_decl(ctx, d);
        if (tid != TC_NO_INDEX) {
            const TcTypeDef *td = &ctx->typedefs[tid];
            return (TcNameList){.items = td->inherits, .tids = td->inherit_tids,
                                .count = td->is_extended ? td->library_inherits : td->inherit_count};
        }
    }
    TcNameList names = {0};
    if (!d->as.type_decl.inherit_count) return names;
    TcAside aside;
    tc_step_aside(ctx, &aside);
    ctx->cur_file = file;
    for (uint32_t i = 0; i < d->as.type_decl.inherit_count; ++i)
        tc_collect_inherits(ctx, d->as.type_decl.inherits[i], &names);
    tc_step_back(ctx, &aside);
    return names;
}

/* AnyObject is a demand of the language and has no members or rules. */
static void add_named(TcContext *ctx, ProtoSet *set, StrView name) {
    if (!sv_eq_cstr(name, "AnyObject")) add_all(ctx, set, tc_image_named_def(ctx, name));
}

static void add_inherit(TcContext *ctx, ProtoSet *set, StrView name, const uint32_t *tids, uint32_t i) {
    if (!sv_eq_cstr(name, "AnyObject")) add_all(ctx, set, inherit_def(ctx, name, tids, i));
}

static void add_extensions(TcContext *ctx, ProtoSet *set, uint32_t tid) {
    for (const SourceExtension *e = facts(ctx)->extensions[tid]; e; e = e->next) {
        const TcNameList names = extension_names(ctx, e->decl, e->file);
        for (uint32_t i = 0; i < names.count; ++i) add_inherit(ctx, set, names.items[i], names.tids, i);
    }
}

/* The member of `d` with this node; `from`: where the last one was, since they are asked about in order. */
static bool holds(const AstDecl *d, const AstDecl *member, uint32_t *from) {
    const uint32_t n = d ? d->as.type_decl.member_count : 0;
    for (uint32_t i = 0; i < n; ++i) {
        const uint32_t k = (*from + i) % n;
        if (d->as.type_decl.members[k] != member) continue;
        *from = k;
        return true;
    }
    return false;
}

/* What a declaration states: the protocols by name, and with all that follows. The type of a superclass is `super`. */
static void stated_by(TcContext *ctx, const AstDecl *d, uint32_t in, ProtoSet *named, ProtoSet *all, uint32_t *super) {
    const TcNameList names = extension_names(ctx, d, in);
    for (uint32_t i = 0; i < names.count; ++i) {
        if (sv_eq_cstr(names.items[i], "AnyObject")) continue;
        const uint32_t def = inherit_def(ctx, names.items[i], names.tids, i);
        if (def != TC_NO_INDEX && ctx->typedefs[def].kind != TC_NOM_PROTOCOL && !ctx->typedefs[def].part_count) {
            if (super && ctx->typedefs[def].kind == TC_NOM_CLASS) *super = def;
            continue;
        }
        if (def != TC_NO_INDEX && !ctx->typedefs[def].part_count) add_def(ctx, named, def);
        for (uint32_t k = 0; def != TC_NO_INDEX && k < ctx->typedefs[def].part_count; ++k)
            add_def(ctx, named, ctx->typedefs[def].parts[k]->as.nominal.type_def_idx);
        add_all(ctx, all, def);
    }
}

/* Each conformance belongs to one declaration: the one that names the protocol, else the type if it follows from what
 * that states, else the first such extension. */
static void find_beside(TcContext *ctx, uint32_t tid, const AstDecl *around, ProtoSet *out) {
    const AstDecl *type = ctx->typedefs[tid].ast_decl;
    ProtoSet named = {0}, all = {0}, by_type_named = {0}, by_type = {0};
    uint32_t super = TC_NO_INDEX, file = type ? ctx->typedefs[tid].file : ctx->cur_file;
    for (const SourceExtension *e = facts(ctx)->extensions[tid]; e; e = e->next)
        if (e->decl == around) file = e->file;
    if (type) stated_by(ctx, type, ctx->typedefs[tid].file, &by_type_named, &by_type, &super);
    stated_by(ctx, around, file, &named, &all, NULL);
    const ProtoSet *before = super != TC_NO_INDEX ? protocols_of(ctx, super) : NULL;
    const SdkDeclId id = type ? SDK_NONE : tc_image_id(ctx, tid);
    const SdkIds library = id != SDK_NONE ? sdk_all_protocols(ctx->opts.image, id) : (SdkIds){0};
    bool *not_here = all.count ? ARENA_ALLOC_N(&ctx->arena, bool, all.count) : NULL;
    for (uint32_t i = 0; i < all.count; ++i) {
        const uint32_t p = all.tids[i];
        not_here[i] = (before && has_def(before->tids, before->count, p)) ||
                      (around != type && (has_def(by_type_named.tids, by_type_named.count, p) ||
                       (has_def(by_type.tids, by_type.count, p) && !has_def(named.tids, named.count, p))));
        for (uint32_t k = 0; k < library.count; ++k) not_here[i] |= tc_image_typedef(ctx, library.ids[k]) == p;
    }
    for (const SourceExtension *e = all.count ? facts(ctx)->extensions[tid] : NULL; e; e = e->next) {
        if (e->decl == around) continue;
        ProtoSet other_named = {0}, other = {0};
        stated_by(ctx, e->decl, e->file, &other_named, &other, NULL);
        all.unknown |= other.unknown;
        const bool first = around != type && (e->file != file ? e->file < file : e->decl->loc.offset < around->loc.offset);
        for (uint32_t i = 0; i < all.count; ++i) {
            const uint32_t p = all.tids[i];
            if (!has_def(named.tids, named.count, p) && (has_def(other_named.tids, other_named.count, p) ||
                                                         (first && has_def(other.tids, other.count, p)))) not_here[i] = true;
        }
    }
    *out = (ProtoSet){.unknown = all.unknown || by_type.unknown || (before && before->unknown)};
    for (uint32_t i = 0; i < all.count; ++i)
        if (!not_here[i]) add_def(ctx, out, all.tids[i]);
}

bool tc_image_stated_beside(TcContext *ctx, uint32_t tid, const AstDecl *member, const uint32_t **protos, uint32_t *count) {
    struct TcImageFacts *f = facts(ctx);
    if (!f->beside.decl || !holds(f->beside.decl, member, &f->beside.at)) {
        f->beside.at = 0;
        const AstDecl *around = ctx->typedefs[tid].ast_decl;
        if (!holds(around, member, &f->beside.at)) {
            const SourceExtension *e = f->extensions[tid];
            while (e && !holds(e->decl, member, &f->beside.at)) e = e->next;
            around = e ? e->decl : NULL;
        }
        f->beside.decl = around;
        f->beside.set = (ProtoSet){0};
        if (around) find_beside(ctx, tid, around, &f->beside.set);
    }
    *protos = f->beside.set.tids;
    *count = f->beside.set.count;
    return !f->beside.set.unknown;
}

/* The attribute states the conformance too. */
static bool is_global_actor(const AstDecl *d) {
    for (uint32_t i = 0; d && i < d->attrs.count; ++i)
        if (sv_eq_cstr(d->attrs.items[i].name, "@globalActor")) return true;
    return false;
}

static bool has_raw_type(const TcContext *ctx, uint32_t tid) {
    return ctx->typedefs[tid].kind == TC_NOM_ENUM && ctx->typedefs[tid].raw_type;
}

/* Whether no case of the enum holds a value. An enum without cases is not Hashable for that. */
static bool has_plain_cases(const AstDecl *type, bool or_none) {
    bool any = or_none;
    for (uint32_t i = 0; i < type->as.type_decl.member_count; ++i) {
        const AstDecl *d = type->as.type_decl.members[i];
        for (uint32_t k = 0; d && d->kind == DECL_ENUM_CASE && k < d->as.enum_case.elem_count; ++k) {
            if (d->as.enum_case.elems[k].assoc_count) return false;
            any = true;
        }
    }
    return any;
}

/* A protocol can be in scope without the third module that added its conformance. */
static TcImageAnswer conformance_reachable(TcContext *ctx, const SdkConformance *c) {
    SdkModuleId by_mod, own_mod, of_mod;
    if (sdk_decl_brief(ctx->opts.image, c->decl, NULL, NULL, &by_mod) &&
        sdk_decl_brief(ctx->opts.image, c->nominal, NULL, NULL, &own_mod) &&
        sdk_decl_brief(ctx->opts.image, c->protocol, NULL, NULL, &of_mod) &&
        by_mod != own_mod && by_mod != of_mod)
        return tc_image_reads_module(ctx, by_mod);
    return TC_IMAGE_YES;
}

/* Whether a protocol in `sdk_all_protocols(owner)` is visible here: either as a member directly,
 * or through a conformance declared in a module that the program transitively reads. */
static bool sees_protocol(TcContext *ctx, SdkDeclId owner, SdkDeclId proto) {
    SdkConformance c;
    bool found = sdk_find_conformance(ctx->opts.image, owner, proto, &c);
    if (tc_image_sees_member(ctx, owner, proto)) return !found || conformance_reachable(ctx, &c) != TC_IMAGE_NO;
    SdkDecl by, p;
    if (!found || c.is_unavailable) return false;
    if (!sdk_decl(ctx->opts.image, proto, &p) || (p.flags & (SDK_DECL_UNAVAILABLE | SDK_DECL_USABLE_FROM_INLINE | SDK_DECL_SPI)))
        return false;
    if (p.mods & (MOD_PACKAGE | MOD_INTERNAL)) return false;
    if (!sdk_decl(ctx->opts.image, c.decl, &by) || (by.flags & SDK_DECL_UNAVAILABLE)) return false;
    return tc_image_reads_module(ctx, by.module) == TC_IMAGE_YES;
}

static uint64_t children_stamp(const TcContext *ctx, const ProtoSet *set) {
    uint64_t h = 0;
    for (uint32_t i = 0; i < set->count; ++i)
        h += set_stamp(ctx, set->tids[i]) * 0x9e3779b97f4a7c15ULL;
    return h;
}

/* Everything that the type states, for some arguments at least, and what follows from it. A
 * protocol is the first in its own list. */
static const ProtoSet *protocols_of(TcContext *ctx, uint32_t tid) {
    struct TcImageFacts *f = facts(ctx);
    ProtoSet *set = f->sets[tid];
    if (!set) set = f->sets[tid] = ARENA_ALLOC(&ctx->arena, ProtoSet);
    uint64_t stamp = set_stamp(ctx, tid);
    if (set->making || (set->made && set->stamp == stamp && set->deps_stamp == children_stamp(ctx, set))) return set;
    *set = (ProtoSet){.making = true, .stamp = stamp};
    if (ctx->typedefs[tid].kind == TC_NOM_PROTOCOL) add_def(ctx, set, tid);
    for (uint32_t i = 0; i < ctx->typedefs[tid].part_count; ++i)
        add_all(ctx, set, ctx->typedefs[tid].parts[i]->as.nominal.type_def_idx);
    SdkDeclId id = tc_image_id(ctx, tid);
    SdkIds ids = id != SDK_NONE ? sdk_all_protocols(ctx->opts.image, id) : (SdkIds){0};
    for (uint32_t i = 0; i < ids.count; ++i) {
        if (!sees_protocol(ctx, id, ids.ids[i])) continue;
        uint32_t proto = tc_image_typedef(ctx, ids.ids[i]);
        if (proto != TC_NO_INDEX) add_def(ctx, set, proto);
        else set->unknown = true;
    }
    if (id != SDK_NONE && ctx->typedefs[tid].kind == TC_NOM_CLASS) {
        SdkDeclId super = sdk_superclass(ctx->opts.image, id);
        if (super != SDK_NONE) add_all(ctx, set, tc_image_typedef(ctx, super));
    }
    if (!ctx->typedefs[tid].part_count)
        for (uint32_t i = first_own_name(ctx, tid); i < ctx->typedefs[tid].inherit_count; ++i)
            add_inherit(ctx, set, ctx->typedefs[tid].inherits[i], ctx->typedefs[tid].inherit_tids, i);
    for (const TcConditionalConformance *c = ctx->typedefs[tid].conditional; c; c = c->next)
        add_all(ctx, set, tc_image_named_def(ctx, c->protocol));
    /* What the language gives an enum without values in its cases, or with a raw type. */
    const TcTypeDef *td = &ctx->typedefs[tid];
    if (td->kind == TC_NOM_ENUM && td->ast_decl && has_plain_cases(td->ast_decl, false)) add_all(ctx, set, f->hashable);
    if (ctx->typedefs[tid].kind == TC_NOM_ENUM && ctx->typedefs[tid].ast_decl && ctx->typedefs[tid].raw_type) add_all(ctx, set, f->raw);
    if (ctx->typedefs[tid].kind == TC_NOM_ACTOR && id == SDK_NONE) {
        const AstDecl *d = ctx->typedefs[tid].ast_decl;
        const bool distributed = d && (d->mods & MOD_DISTRIBUTED);
        add_all(ctx, set, tc_image_type_in(ctx, sv_from_cstr(distributed ? "Distributed" : "_Concurrency"),
                                           sv_from_cstr(distributed ? "DistributedActor" : "Actor")));
    }
    if (id == SDK_NONE && is_global_actor(ctx->typedefs[tid].ast_decl))
        add_all(ctx, set, tc_image_type_in(ctx, sv_from_cstr("_Concurrency"), sv_from_cstr("GlobalActor")));
    add_extensions(ctx, set, tid);
    sort_refined_first(ctx, set);
    set->deps_stamp = children_stamp(ctx, set);
    set->making = false;
    set->made = true;
    return set;
}

/* ---- What a protocol demands ---- */

/* `Self.A.B`, or `A.B` where A is a member of Self. */
static bool self_path(const AstType *at, Path *out) {
    StrView names[12];
    uint32_t n = 0;
    out->root = NULL;
    out->count = 0;
    for (; at && at->kind == TYPE_NAMED && !at->as.named.generic_arg_count; at = at->as.named.base) {
        if (!at->as.named.base && sv_eq_cstr(at->as.named.name.name, "Self")) break;
        if (n == 12u) return false;
        names[n++] = at->as.named.name.name;
        if (!at->as.named.base) break;
    }
    if (!at || (at->kind != TYPE_SELF && at->kind != TYPE_NAMED)) return false;
    if (at->kind == TYPE_NAMED && at->as.named.generic_arg_count) return false;
    while (n) out->names[out->count++] = names[--n];
    return true;
}

static ProtoRule *add_rule(TcContext *ctx, ProtoRules *rules, SdkRequirementKind kind, const Path *subject) {
    if (rules->count == rules->cap) {
        uint32_t cap = rules->cap ? rules->cap * 2u : 8u;
        ProtoRule *more = ARENA_ALLOC_N(&ctx->arena, ProtoRule, cap);
        if (rules->count) memcpy(more, rules->items, rules->count * sizeof(*more));
        rules->items = more;
        rules->cap = cap;
    }
    ProtoRule *r = &rules->items[rules->count++];
    *r = (ProtoRule){.kind = kind, .subject = *subject, .def = TC_NO_INDEX};
    rules->classes += kind == SDK_REQ_SUPERCLASS;
    rules->equal += kind == SDK_REQ_SAME_TYPE;
    return r;
}

static bool declares_member_type(TcContext *ctx, uint32_t proto, StrView name);

/* A requirement written against a protocol alias applies to the path
 * represented by the alias. Only expand paths rooted in an associated
 * type: an alias for a concrete type is not a projection of Self. */
static void expand_path_alias(TcContext *ctx, uint32_t proto, Path *path) {
    const AstDecl *d = ctx->typedefs[proto].ast_decl;
    if (!d || d->kind != DECL_PROTOCOL || !path->count) return;
    Path p = *path;
    for (uint32_t step = 0; step < d->as.type_decl.member_count; ++step) {
        const AstDecl *alias = NULL;
        for (uint32_t i = 0; i < d->as.type_decl.member_count; ++i) {
            const AstDecl *m = d->as.type_decl.members[i];
            if (m && m->kind == DECL_TYPEALIAS && sv_eq(m->as.alias_decl.name.name, p.names[0])) {
                alias = m;
                break;
            }
        }
        if (!alias || alias->as.alias_decl.generics.param_count) return;
        Path prefix;
        if (!self_path(alias->as.alias_decl.aliased_type, &prefix) || !prefix.count ||
            prefix.count + p.count - 1u > 12u) return;
        for (uint32_t i = 1; i < p.count; ++i) prefix.names[prefix.count++] = p.names[i];
        p = prefix;
        if (tc_image_associated(ctx, proto, p.names[0])) {
            *path = p;
            return;
        }
    }
}

/* A side of a rule that starts with a name: that of a member of Self, or of some type. */
static void set_other(TcContext *ctx, uint32_t proto, ProtoRule *r, const AstType *at) {
    Path path;
    r->other = at;
    if (at && at->kind != TYPE_SELF && self_path(at, &path) && path.count &&
        sdk_type_decl(ctx->opts.image, at) == SDK_NONE) {
        expand_path_alias(ctx, proto, &path);
        const AstType *root = at;
        while (root->kind == TYPE_NAMED && root->as.named.base) root = root->as.named.base;
        if (root->kind == TYPE_NAMED && !sv_eq_cstr(root->as.named.name.name, "Self") &&
            !tc_image_associated(ctx, proto, path.names[0])) return;
        r->same = path;
    }
}

/* `subject`: P<Int> also says that the members which P lists after its name are these types. */
static void add_arguments(TcContext *ctx, uint32_t proto, ProtoRules *rules, const Path *subject, uint32_t def, const AstType *bound) {
    for (uint32_t k = 0; k < bound->as.named.generic_arg_count; ++k) {
        StrView name = tc_image_primary(ctx, def, k);
        Path member = *subject;
        if (!name.len || member.count == 12u) continue;
        member.names[member.count++] = name;
        set_other(ctx, proto, add_rule(ctx, rules, SDK_REQ_SAME_TYPE, &member), bound->as.named.generic_args[k]);
    }
}

/* Resolve a bound or inherited type in the declaring protocol's scope so
 * unrelated nested types elsewhere cannot shadow an imported top-level type,
 * and qualified names keep their module or outer qualifier. */
static uint32_t proto_bound_def(TcContext *ctx, uint32_t proto, const AstType *bound) {
    if (!bound || bound->kind != TYPE_NAMED) return TC_NO_INDEX;
    if (ctx->opts.image && proto < ctx->typedef_count && ctx->typedefs[proto].ast_decl) {
        TcAside aside;
        tc_step_aside(ctx, &aside);
        ctx->cur_owner_idx = proto;
        ctx->cur_file = ctx->typedefs[proto].file;
        TcNameRef ref = {.tid = TC_NO_INDEX};
        TcType *owner = NULL;
        bool found = tc_lookup_written_type(ctx, bound, &ref, &owner);
        tc_step_back(ctx, &aside);
        if (found && ref.tid < ctx->typedef_count) return unwrap_alias_def(ctx, ref.tid);
    }
    return tc_image_named_def(ctx, bound->as.named.name.name);
}

/* Self.Item: Collection<Int> also says Self.Item.Element == Int. */
static void add_bound(TcContext *ctx, uint32_t proto, ProtoRules *rules, const Path *subject, const AstType *bound) {
    const AstType *parts[16];
    uint32_t count = tc_bound_parts(ctx, bound, parts, 0, 16u);
    for (uint32_t i = 0; i < count; ++i) {
        if (parts[i]->kind == TYPE_NAMED && !parts[i]->as.named.base &&
            sv_eq_cstr(parts[i]->as.named.name.name, "AnyObject")) {
            add_rule(ctx, rules, SDK_REQ_CLASS_BOUND, subject);
            continue;
        }
        uint32_t def = proto_bound_def(ctx, proto, parts[i]);
        if (def == TC_NO_INDEX) {
            rules->unknown = true;
            continue;
        }
        bool class = ctx->typedefs[def].kind != TC_NOM_PROTOCOL;
        ProtoRule *r = add_rule(ctx, rules, class ? SDK_REQ_SUPERCLASS : SDK_REQ_CONFORMS, subject);
        r->def = def;
        r->other = parts[i];
        if (!class) add_arguments(ctx, proto, rules, subject, def, parts[i]);
    }
}

static void add_clause(TcContext *ctx, uint32_t proto, ProtoRules *rules, const AstWhereClause *where) {
    for (uint32_t i = 0; i < where->req_count; ++i) {
        const AstGenericReq *q = &where->reqs[i];
        Path subject;
        if (!self_path(q->lhs, &subject)) { rules->unknown = true; continue; }
        expand_path_alias(ctx, proto, &subject);
        if (q->kind == REQ_SAME_TYPE) set_other(ctx, proto, add_rule(ctx, rules, SDK_REQ_SAME_TYPE, &subject), q->rhs);
        else if (q->rhs && q->rhs->kind != TYPE_SUPPRESSED) add_bound(ctx, proto, rules, &subject, q->rhs);
    }
}

static void read_program_rules(TcContext *ctx, uint32_t tid, ProtoRules *rules) {
    const AstDecl *d = ctx->typedefs[tid].ast_decl;
    if (!d || d->kind != DECL_PROTOCOL) return;
    add_clause(ctx, tid, rules, &d->as.type_decl.where_clause);
    /* `protocol P: C` with a class says where Self: C, and `protocol P: Q<Int>` what the members are that Q lists. That
     * Self: Q is in protocols_of. */
    for (uint32_t i = 0; i < d->as.type_decl.inherit_count; ++i) {
        const AstType *parts[16], *at = d->as.type_decl.inherits[i];
        while (at && at->kind == TYPE_ATTRIBUTED) at = at->as.attributed.inner;
        const uint32_t count = tc_bound_parts(ctx, at, parts, 0, 16u);
        for (uint32_t k = 0; k < count; ++k) {
            uint32_t def = proto_bound_def(ctx, tid, parts[k]);
            if (def == TC_NO_INDEX) continue;
            const Path self = {0};
            if (ctx->typedefs[def].kind == TC_NOM_PROTOCOL) add_arguments(ctx, tid, rules, &self, def, parts[k]);
            if (ctx->typedefs[def].kind != TC_NOM_CLASS) continue;
            ProtoRule *r = add_rule(ctx, rules, SDK_REQ_SUPERCLASS, &self);
            r->def = def;
            r->other = parts[k];
        }
    }
    for (uint32_t i = 0; i < d->as.type_decl.member_count; ++i) {
        const AstDecl *m = d->as.type_decl.members[i];
        if (!m || m->kind != DECL_ASSOCIATEDTYPE) continue;
        Path subject = {.names = {m->as.alias_decl.name.name}, .count = 1};
        for (uint32_t k = 0; k < m->as.alias_decl.inherit_count; ++k)
            if (m->as.alias_decl.inherits[k]->kind != TYPE_SUPPRESSED)
                add_bound(ctx, tid, rules, &subject, m->as.alias_decl.inherits[k]);
        add_clause(ctx, tid, rules, &m->as.alias_decl.where_clause);
    }
}

static void read_image_rules(TcContext *ctx, SdkDeclId id, ProtoRules *rules) {
    SdkGenerics g;
    if (!sdk_generics(ctx->opts.image, id, &g)) {
        rules->unknown = true;
        return;
    }
    for (uint32_t i = 0; i < g.requirement_count; ++i) {
        const SdkRequirement *q = &g.requirements[i];
        Path subject;
        if (!self_path(q->subject, &subject)) {
            rules->unknown = true;
            continue;
        }
        ProtoRule *r = add_rule(ctx, rules, q->kind, &subject);
        if (q->decl != SDK_NONE) r->def = tc_image_typedef(ctx, q->decl);
        r->other = q->other;
        Path same;
        if (q->other && sdk_type_decl(ctx->opts.image, q->other) == SDK_NONE && self_path(q->other, &same)) r->same = same;
    }
}

static const ProtoRules *protocol_rules(TcContext *ctx, uint32_t tid) {
    struct TcImageFacts *f = facts(ctx);
    ProtoRules *rules = f->rules[tid];
    if (rules && rules->made) return rules;
    rules = f->rules[tid] = ARENA_ALLOC(&ctx->arena, ProtoRules);
    rules->made = true; /* reading them can ask for them */
    SdkDeclId id = tc_image_id(ctx, tid);
    if (id != SDK_NONE) read_image_rules(ctx, id, rules);
    else read_program_rules(ctx, tid, rules);
    rules->made = !rules->unknown;
    return rules;
}

/* The name that the k-th argument of `any P<...>` stands for. */
StrView tc_image_primary(TcContext *ctx, uint32_t proto, uint32_t k) {
    if (proto >= ctx->typedef_count || ctx->typedefs[proto].kind != TC_NOM_PROTOCOL) return sv_empty();
    SdkDeclId id = tc_image_id(ctx, proto);
    const AstDecl *d = id != SDK_NONE ? sdk_ast(ctx->opts.image, id) : ctx->typedefs[proto].ast_decl;
    if (!d || d->kind != DECL_PROTOCOL || k >= d->as.type_decl.generics.param_count) return sv_empty();
    return d->as.type_decl.generics.params[k].name.name;
}

/* ---- Associated types of a protocol ---- */

static inline uint32_t mem_type_hash_pre(SdkDeclId nominal, uint32_t kind, uint32_t scope_key, uint32_t name_hash) {
    uint32_t h = name_hash;
    h ^= nominal * 2654435761u;
    h ^= kind * 2246822519u;
    h ^= scope_key * 3266489917u;
    return h ? h : 1u;
}

static void mem_ht_grow(struct TcImageFacts *f) {
    uint32_t ncap = f->mem_ht_cap ? f->mem_ht_cap * 2u : 1024u;
    MemberTypeEntry *nt = calloc(ncap, sizeof(*nt));
    if (!nt) abort();
    uint32_t mask = ncap - 1u;
    for (uint32_t i = 0; i < f->mem_ht_cap; ++i) {
        if (!f->mem_ht[i].nominal) continue;
        uint32_t idx = f->mem_ht[i].hash & mask;
        while (nt[idx].nominal) idx = (idx + 1u) & mask;
        nt[idx] = f->mem_ht[i];
    }
    free(f->mem_ht);
    f->mem_ht = nt;
    f->mem_ht_cap = ncap;
}

/* What the protocol itself declares under this name: an associated type or an alias. */
static const AstDecl *member_type_h(TcContext *ctx, uint32_t proto, StrView name, uint32_t name_hash,
                                    AstDeclKind kind, SdkDeclId *id) {
    SdkDeclId nominal = (proto < ctx->typedef_count && ctx->typedefs[proto].image_sought && ctx->opts.image)
                            ? ctx->typedefs[proto].image_id
                            : tc_image_id(ctx, proto);
    *id = SDK_NONE;
    if (nominal == SDK_NONE) {
        for (TcAssociated *a = ctx->typedefs[proto].associated; a; a = a->next)
            if (a->decl->kind == kind && sv_eq(a->decl->as.alias_decl.name.name, name)) return a->decl;
        return NULL;
    }
    struct TcImageFacts *f = facts(ctx);
    uint32_t scope_key = (ctx->opts.members_need_import && ctx->cur_file < ctx->own_file_count &&
                          !tc_image_in_aside(ctx)) ? (ctx->cur_file + 1u) : 0u;
    uint32_t h = mem_type_hash_pre(nominal, (uint32_t)kind, scope_key, name_hash);
    if (f->mem_ht_cap) {
        uint32_t mask = f->mem_ht_cap - 1u;
        uint32_t idx = h & mask;
        for (;;) {
            const MemberTypeEntry *e = &f->mem_ht[idx];
            if (!e->nominal) break;
            if (e->hash == h && e->nominal == nominal && e->kind == (uint32_t)kind &&
                e->scope_key == scope_key && e->name.len == name.len &&
                (e->name.ptr == name.ptr || memcmp(e->name.ptr, name.ptr, name.len) == 0)) {
                if (e->id != SDK_NONE) {
                    *id = e->id;
                    return e->ast;
                }
                for (TcAssociated *a = ctx->typedefs[proto].associated; a; a = a->next)
                    if (a->decl->kind == kind && sv_eq(a->decl->as.alias_decl.name.name, name)) return a->decl;
                return NULL;
            }
            idx = (idx + 1u) & mask;
        }
    }
    SdkDeclId found_id = SDK_NONE;
    const AstDecl *found_ast = NULL;
    SdkIds ids = sdk_members(ctx->opts.image, nominal, name);
    for (uint32_t i = 0; i < ids.count; ++i) {
        SdkDecl d;
        if (!sdk_decl(ctx->opts.image, ids.ids[i], &d) || d.kind != kind || !tc_image_sees_member(ctx, nominal, ids.ids[i])) continue;
        found_id = ids.ids[i];
        found_ast = sdk_ast(ctx->opts.image, ids.ids[i]);
        break;
    }
    if (f->mem_ht_count * 2u >= f->mem_ht_cap) mem_ht_grow(f);
    uint32_t mask = f->mem_ht_cap - 1u;
    uint32_t idx = h & mask;
    while (f->mem_ht[idx].nominal) idx = (idx + 1u) & mask;
    f->mem_ht[idx] = (MemberTypeEntry){nominal, (uint32_t)kind, scope_key, h, arena_copy_sv(&ctx->arena, name), found_id, found_ast};
    f->mem_ht_count++;
    if (found_id != SDK_NONE) {
        *id = found_id;
        return found_ast;
    }
    /* An extension in the program can add an alias. */
    for (TcAssociated *a = ctx->typedefs[proto].associated; a; a = a->next)
        if (a->decl->kind == kind && sv_eq(a->decl->as.alias_decl.name.name, name)) return a->decl;
    return NULL;
}

static inline const AstDecl *member_type(TcContext *ctx, uint32_t proto, StrView name, AstDeclKind kind, SdkDeclId *id) {
    return member_type_h(ctx, proto, name, sv_hash(name), kind, id);
}

static void pm_ht_grow(struct TcImageFacts *f) {
    uint32_t ncap = f->pm_ht_cap ? f->pm_ht_cap * 2u : 1024u;
    ProtoMemberCache *nt = calloc(ncap, sizeof(*nt));
    if (!nt) abort();
    uint32_t mask = ncap - 1u;
    for (uint32_t i = 0; i < f->pm_ht_cap; ++i) {
        if (!f->pm_ht[i].set) continue;
        uint32_t idx = f->pm_ht[i].hash & mask;
        while (nt[idx].set) idx = (idx + 1u) & mask;
        nt[idx] = f->pm_ht[i];
    }
    free(f->pm_ht);
    f->pm_ht = nt;
    f->pm_ht_cap = ncap;
}

static inline uint32_t pm_hash(const ProtoSet *set, uint64_t set_stamp, uint32_t scope_and_op, uint32_t nh) {
    uintptr_t p = (uintptr_t)set;
    uint32_t h = nh ^ (uint32_t)((p >> 4) * 2654435761u) ^ (scope_and_op * 2246822519u) ^
                 (uint32_t)(set_stamp ^ (set_stamp >> 32));
    return h ? h : 1u;
}

static const ProtoMemberCache *pm_get(const struct TcImageFacts *f, const ProtoSet *set,
                                      uint64_t set_stamp, uint32_t scope_and_op, StrView name, uint32_t h) {
    if (!f->pm_ht_cap) return NULL;
    uint32_t mask = f->pm_ht_cap - 1u;
    uint32_t idx = h & mask;
    for (;;) {
        const ProtoMemberCache *e = &f->pm_ht[idx];
        if (!e->set) return NULL;
        if (e->hash == h && e->set == set &&
            e->set_stamp == set_stamp && e->scope_and_op == scope_and_op &&
            e->name.len == name.len && (e->name.ptr == name.ptr || memcmp(e->name.ptr, name.ptr, name.len) == 0))
            return e;
        idx = (idx + 1u) & mask;
    }
}

static void pm_put(TcContext *ctx, struct TcImageFacts *f, const ProtoSet *set,
                   uint64_t set_stamp, uint32_t scope_and_op, StrView name, uint32_t h,
                   uint32_t result_tid, const AstDecl *decl) {
    if (f->pm_ht_count * 2u >= f->pm_ht_cap) pm_ht_grow(f);
    uint32_t mask = f->pm_ht_cap - 1u;
    uint32_t idx = h & mask;
    while (f->pm_ht[idx].set) idx = (idx + 1u) & mask;
    f->pm_ht[idx] = (ProtoMemberCache){
        h, scope_and_op, set, set_stamp,
        arena_copy_sv(&ctx->arena, name), result_tid, decl
    };
    f->pm_ht_count++;
}

static bool declares_member_type(TcContext *ctx, uint32_t proto, StrView name) {
    SdkDeclId id;
    const uint32_t nh = sv_hash(name);
    const ProtoSet *set = protocols_of(ctx, proto);
    struct TcImageFacts *f = facts(ctx);
    uint32_t scope_key = (ctx->opts.members_need_import && ctx->cur_file < ctx->own_file_count &&
                          !tc_image_in_aside(ctx)) ? (ctx->cur_file + 1u) : 0u;
    uint32_t op = (scope_key << 2) | 2u;
    uint32_t h = set->made ? pm_hash(set, set->stamp, op, nh) : 0u;
    if (set->made) {
        const ProtoMemberCache *hit = pm_get(f, set, set->stamp, op, name, h);
        if (hit) return hit->result_tid != 0;
    }
    bool found = false;
    for (uint32_t i = 0; i < set->count; ++i)
        if (member_type_h(ctx, set->tids[i], name, nh, DECL_ASSOCIATEDTYPE, &id) ||
            member_type_h(ctx, set->tids[i], name, nh, DECL_TYPEALIAS, &id)) { found = true; break; }
    if (set->made) pm_put(ctx, f, set, set->stamp, op, name, h, found ? 1u : 0u, NULL);
    return found;
}

/* The declaration that all others with this name restate: that of the least refined protocol. */
static uint32_t declaring_protocol(TcContext *ctx, const ProtoSet *set, StrView name) {
    if (!set->count) return TC_NO_INDEX;
    uint32_t best = TC_NO_INDEX, size = 0;
    const uint32_t nh = sv_hash(name);
    struct TcImageFacts *f = facts(ctx);
    uint32_t scope_key = (ctx->opts.members_need_import && ctx->cur_file < ctx->own_file_count &&
                          !tc_image_in_aside(ctx)) ? (ctx->cur_file + 1u) : 0u;
    uint32_t op = (scope_key << 2) | 0u;
    uint32_t h = 0;
    if (set->made) {
        h = pm_hash(set, set->stamp, op, nh);
        const ProtoMemberCache *hit = pm_get(f, set, set->stamp, op, name, h);
        if (hit) return hit->result_tid;
    }
    SdkDeclId id;
    for (uint32_t i = 0; i < set->count; ++i) {
        uint32_t tid = set->tids[i], count = protocols_of(ctx, tid)->count;
        if (best != TC_NO_INDEX && (count > size || (count == size && tid > best))) continue;
        if (!member_type_h(ctx, tid, name, nh, DECL_ASSOCIATEDTYPE, &id)) continue;
        best = tid;
        size = count;
    }
    if (set->made) pm_put(ctx, f, set, set->stamp, op, name, h, best, NULL);
    return best;
}

static TcAssociated *associated_entry(TcContext *ctx, uint32_t proto, StrView name) {
    for (TcAssociated *a = ctx->typedefs[proto].associated; a; a = a->next)
        if (a->decl->kind == DECL_ASSOCIATEDTYPE && sv_eq(a->decl->as.alias_decl.name.name, name)) return a;
    SdkDeclId id;
    const AstDecl *d = member_type(ctx, proto, name, DECL_ASSOCIATEDTYPE, &id);
    if (!d) return NULL;
    TcAssociated *a = ARENA_ALLOC(&ctx->arena, TcAssociated);
    a->decl = d;
    a->owner = proto;
    a->type = tc_mk_gen(ctx, d->as.alias_decl.name.name, ctx->next_gen_id++);
    tc_place_member(ctx, a->type->as.gen_param.id, NULL, a);
    a->next = ctx->typedefs[proto].associated;
    ctx->typedefs[proto].associated = a;
    return a;
}

TcAssociated *tc_image_associated(TcContext *ctx, uint32_t proto, StrView name) {
    if (proto >= ctx->typedef_count) return NULL;
    uint32_t owner = declaring_protocol(ctx, protocols_of(ctx, proto), name);
    return owner == TC_NO_INDEX ? NULL : associated_entry(ctx, owner, name);
}

/* ---- Paths ---- */

static bool is_self_of_protocol(TcContext *ctx, const TcType *type) {
    if (type->kind != TC_TY_NOMINAL || type->opaque || type->as.nominal.type_def_idx >= ctx->typedef_count) return false;
    if (ctx->typedefs[type->as.nominal.type_def_idx].kind != TC_NOM_PROTOCOL) return false;
    if (sv_eq_cstr(type->as.nominal.name, "Self") && !type->as.nominal.module.len) return true;
    TcType *self = ctx->cur_self_type ? tc_resolve(ctx, ctx->cur_self_type) : NULL;
    if (self && self->kind == TC_TY_METATYPE) self = tc_resolve(ctx, self->as.inner);
    return self && self->kind == TC_TY_NOMINAL && !type->as.nominal.type_arg_count &&
           self->as.nominal.type_def_idx == type->as.nominal.type_def_idx;
}

TcType *tc_image_self(TcContext *ctx, uint32_t proto) {
    return tc_mk_nominal(ctx, sv_empty(), sv_from_cstr("Self"), NULL, 0, proto);
}

/* `extension P where Self == X`: a member of it says which type it is for. */
bool tc_image_says_self(TcContext *ctx, const TcImageRules *rules) {
    for (uint32_t i = 0; rules && i < rules->count; ++i)
        if (rules->items[i].kind == SDK_REQ_SAME_TYPE && is_self_of_protocol(ctx, tc_resolve(ctx, rules->items[i].subject))) return true;
    return false;
}

static bool push_name(Path *path, StrView name) {
    if (path->count == 12u) return false;
    path->names[path->count++] = name;
    return true;
}

/* Inside a protocol its Self says more than the protocol that declares the associated type. */
static TcType *root_self(TcContext *ctx, uint32_t owner) {
    TcType *self = ctx->cur_self_type ? tc_resolve(ctx, ctx->cur_self_type) : NULL;
    if (self && self->kind == TC_TY_METATYPE) self = tc_resolve(ctx, self->as.inner);
    if (self && is_self_of_protocol(ctx, self)) {
        const ProtoSet *set = protocols_of(ctx, self->as.nominal.type_def_idx);
        if (has_def(set->tids, set->count, owner)) owner = self->as.nominal.type_def_idx;
    }
    return tc_image_self(ctx, owner);
}

static bool path_of(TcContext *ctx, TcType *type, Path *out) {
    out->count = 0;
    if (type->kind != TC_TY_GEN_PARAM) {
        out->root = type;
        return is_self_of_protocol(ctx, type);
    }
    uint32_t id = type->as.gen_param.id;
    const TcGenSlot *slot = id < ctx->gen_slot_cap ? &ctx->gen_slots[id] : NULL;
    if (slot && slot->projection) {
        const TcProjection *p = slot->projection;
        return path_of(ctx, (TcType *)(uintptr_t)p->base, out) && push_name(out, p->member);
    }
    if (slot && slot->associated) {
        out->root = root_self(ctx, slot->associated->owner);
        return push_name(out, slot->associated->decl->as.alias_decl.name.name);
    }
    out->root = type;
    return true;
}

static TcType *type_of_path(TcContext *ctx, const Path *path, uint32_t count) {
    TcType *type = path->root;
    for (uint32_t i = 0; i < count; ++i) {
        if (type->kind == TC_TY_GEN_PARAM) {
            type = tc_intern_projection(ctx, type, path->names[i]);
            continue;
        }
        TcAssociated *a = tc_image_associated(ctx, type->as.nominal.type_def_idx, path->names[i]);
        if (!a && i == 0 && is_self_of_protocol(ctx, type)) {
            ProtoSet set = {0};
            path_protocols(ctx, path, 0, &set);
            uint32_t owner = declaring_protocol(ctx, &set, path->names[0]);
            a = owner == TC_NO_INDEX ? NULL : associated_entry(ctx, owner, path->names[0]);
        }
        if (!a) return NULL;
        type = a->type;
    }
    return type;
}

static bool same_names(const StrView *a, uint32_t na, const StrView *b, uint32_t nb) {
    if (na != nb) return false;
    for (uint32_t i = 0; i < na; ++i)
        if (!sv_eq(a[i], b[i])) return false;
    return true;
}

static int compare_names(StrView a, StrView b) {
    int c = memcmp(a.ptr, b.ptr, a.len < b.len ? a.len : b.len);
    return c ? c : (a.len > b.len) - (a.len < b.len);
}

/* Of two equal paths the one with fewer names stands for both, then the first by name. */
static bool simpler(const Path *a, const Path *b) {
    if (a->count != b->count) return a->count < b->count;
    for (uint32_t i = 0; i < a->count; ++i) {
        int c = compare_names(a->names[i], b->names[i]);
        if (c) return c < 0;
    }
    return false;
}

/* What the bounds in scope say about a parameter or a member of one. */
static void add_direct_bounds(TcContext *ctx, TcType *type, ProtoSet *set) {
    const AstType *parts[16];
    for (uint32_t i = ctx->active_gen_count; type && type->kind == TC_TY_GEN_PARAM && i; --i) {
        if (ctx->active_gens[i - 1u].id != type->as.gen_param.id) continue;
        uint32_t count = tc_bound_parts(ctx, ctx->active_gens[i - 1u].constraint, parts, 0, 16u);
        for (uint32_t k = 0; k < count; ++k) {
            if (parts[k]->kind == TYPE_NAMED && !parts[k]->as.named.base) {
                add_named(ctx, set, parts[k]->as.named.name.name);
            } else if (parts[k]->kind == TYPE_NAMED) {
                TcType *ty = tc_resolve_ast_type(ctx, parts[k]);
                ty = ty ? tc_unwrap_alias(ctx, tc_resolve(ctx, ty)) : NULL;
                if (ty && ty->kind == TC_TY_NOMINAL) add_all(ctx, set, ty->as.nominal.type_def_idx);
                else add_all(ctx, set, TC_NO_INDEX);
            } else {
                add_all(ctx, set, TC_NO_INDEX);
            }
        }
        return;
    }
}

/* What a library type demands of its parameters. */
const TcImageRules *tc_image_type_rules(TcContext *ctx, uint32_t owner) {
    if (!ctx->opts.image || owner >= ctx->typedef_count || !ctx->typedefs[owner].gen_param_count) return NULL;
    SdkDeclId id = tc_image_id(ctx, owner);
    if (id == SDK_NONE) return NULL;
    const TcImageRules **known = &facts(ctx)->conditions[id];
    if (!*known) *known = tc_image_rules(ctx, id, owner, NULL, 0);
    return *known;
}

/* The next rule from *at on that the declaration around the body has for this type. */
static const TcImageRule *body_rule(TcContext *ctx, TcType *type, SdkRequirementKind kind, uint32_t *at) {
    const TcImageRules *rules = ctx->body_rules;
    while (rules && type && *at < rules->count) {
        const TcImageRule *r = &rules->items[(*at)++];
        if (r->kind != kind || !r->subject || r->subject->kind != type->kind) continue;
        if (type->kind == TC_TY_GEN_PARAM ? tc_type_same(ctx, tc_apply_body_eqs(ctx, r->subject), type)
                                          : is_self_of_protocol(ctx, r->subject)) return r;
    }
    return NULL;
}

static void add_body_bounds(TcContext *ctx, TcType *type, ProtoSet *set) {
    const TcImageRule *r;
    for (uint32_t at = 0; (r = body_rule(ctx, type, SDK_REQ_CONFORMS, &at));) add_all(ctx, set, r->def);
    for (uint32_t at = 0; (r = body_rule(ctx, type, SDK_REQ_SUPERCLASS, &at));)
        add_all(ctx, set, r->other ? tc_get_type_def_for_type(ctx, r->other) : TC_NO_INDEX);
}

static uint64_t mix(uint64_t h, uint64_t v) {
    h = (h ^ v) * UINT64_C(0x9e3779b97f4a7c15);
    return h ^ h >> 29;
}

/* Changes with everything that the bounds of a parameter can come from. */
static uint64_t scope_stamp(const TcContext *ctx) {
    const TcType *self = ctx->cur_self_type;
    while (self && self->kind == TC_TY_METATYPE) self = self->as.inner;
    uint64_t h = mix(tc_import_key(ctx), self && self->kind == TC_TY_NOMINAL ? self->as.nominal.type_def_idx : (uintptr_t)self);
    /* Of Self only its protocol counts, however often the type is made. */
    h = mix(h, (uintptr_t)ctx->body_rules);
    h = mix(h, (uint64_t)(ctx->body_rules ? ctx->body_rules->count : 0) << 1 | ctx->members_entered);
    for (uint32_t i = 0; i < ctx->active_gen_count; ++i)
        h = mix(mix(h, ctx->active_gens[i].id), (uintptr_t)ctx->active_gens[i].constraint);
    for (uint32_t i = 0; i < ctx->body_eq_count; ++i)
        h = mix(mix(h, ctx->body_eqs[i].gen_id), (uintptr_t)ctx->body_eqs[i].replacement);
    return h;
}

/* The place where the protocols of a parameter, a member of one or Self are kept. */
static KnownParam *known_param(KnownParam *all, const TcType *type) {
    uint32_t id = type->kind == TC_TY_GEN_PARAM ? type->as.gen_param.id : type->as.nominal.type_def_idx | 1u << 31;
    KnownParam *k = &all[(id ^ id >> 23) & 255u];
    if (k->id != id) *k = (KnownParam){.id = id};
    return k;
}

static const ProtoSet *stated_protocols(TcContext *ctx, const Path *path, uint32_t count, uint64_t stamp) {
    TcType *here = count || path->root->kind == TC_TY_GEN_PARAM ? type_of_path(ctx, path, count) : path->root;
    KnownParam *k = here ? known_param(facts(ctx)->stated, here) : NULL;
    if (k && k->set && k->stamp == stamp) return k->set;
    ProtoSet *set = ARENA_ALLOC(&ctx->arena, ProtoSet);
    *set = (ProtoSet){0};
    if (!count && path->root->kind != TC_TY_GEN_PARAM) add_all(ctx, set, path->root->as.nominal.type_def_idx);
    if (here) add_body_bounds(ctx, here, set);
    if (count || path->root->kind == TC_TY_GEN_PARAM) add_direct_bounds(ctx, here, set);
    for (uint32_t k = 0; k < count; ++k) {
        const ProtoSet *owner = stated_protocols(ctx, path, k, stamp);
        for (uint32_t i = 0; i < owner->count; ++i) {
            const ProtoRules *rules = protocol_rules(ctx, owner->tids[i]);
            if (rules->unknown) set->unknown = true;
            for (uint32_t r = 0; r < rules->count; ++r) {
                const ProtoRule *q = &rules->items[r];
                if ((q->kind == SDK_REQ_CONFORMS || q->kind == SDK_REQ_SUPERCLASS) &&
                    same_names(q->subject.names, q->subject.count, path->names + k, count - k)) add_all(ctx, set, q->def);
            }
        }
    }
    if (here && !set->unknown) {
        k = known_param(facts(ctx)->stated, here);
        k->stamp = stamp;
        k->set = set;
    }
    return set;
}

/* All protocols of the first `count` steps of a path. */
static void path_protocols(TcContext *ctx, const Path *path, uint32_t count, ProtoSet *set) {
    const ProtoSet *stated = stated_protocols(ctx, path, count, scope_stamp(ctx));
    for (uint32_t i = 0; i < stated->count; ++i) add_def(ctx, set, stated->tids[i]);
    set->unknown |= stated->unknown;
    set->has_class |= stated->has_class;
}

/* ---- Equal paths ---- */

typedef struct Paths {
    Path items[24];
    uint32_t count;
} Paths;

/* The first `keep` names of `path`, or `start` for them, then `end`. */
static void add_path(Paths *all, const Path *start, uint32_t keep, const Path *end) {
    Path made = *start;
    if (all->count == 24u || keep + end->count > 6u) return;
    memcpy(made.names + keep, end->names, end->count * sizeof(StrView));
    made.count = keep + end->count;
    for (uint32_t i = 0; i < all->count; ++i) {
        const Path *p = &all->items[i];
        bool same_root = p->root == made.root || (p->root->kind == TC_TY_GEN_PARAM && made.root->kind == TC_TY_GEN_PARAM &&
                                                  p->root->as.gen_param.id == made.root->as.gen_param.id);
        if (same_root && same_names(p->names, p->count, made.names, made.count)) return;
    }
    all->items[all->count++] = made;
}

static Path end_of_path(const Path *path, uint32_t from) {
    Path end = {.count = path->count - from};
    memcpy(end.names, path->names + from, end.count * sizeof(StrView));
    return end;
}

static bool names_self(const AstType *at) {
    return at && (at->kind == TYPE_SELF || (at->kind == TYPE_NAMED && !at->as.named.base && sv_eq_cstr(at->as.named.name.name, "Self")));
}

/* `associatedtype Child: Node where Child.Tag == Tag`: Tag is Child.Tag, so what Node says of its Tag holds for it. */
static void add_equal_paths(TcContext *ctx, Paths *all, uint32_t at) {
    const uint64_t stamp = scope_stamp(ctx);
    const Path path = all->items[at];
    for (uint32_t k = 0; k <= path.count; ++k) {
        const Path end = end_of_path(&path, k);
        const ProtoSet owner = *stated_protocols(ctx, &path, k, stamp);
        for (uint32_t i = 0; i < owner.count; ++i) {
            const ProtoRules *rules = protocol_rules(ctx, owner.tids[i]);
            for (uint32_t r = 0; rules->equal && r < rules->count; ++r) {
                const ProtoRule *q = &rules->items[r];
                if (q->kind != SDK_REQ_SAME_TYPE || (!q->same.count && !names_self(q->other))) continue;
                if (same_names(q->subject.names, q->subject.count, end.names, end.count)) add_path(all, &path, k, &q->same);
                if (same_names(q->same.names, q->same.count, end.names, end.count)) add_path(all, &path, k, &q->subject);
            }
        }
    }
    /* What the clauses around the body equate, such as First.Item == Second.Item. */
    for (uint32_t k = 0; ctx->body_eq_count && k <= path.count; ++k) {
        TcType *start = type_of_path(ctx, &path, k);
        if (!start || start->kind != TC_TY_GEN_PARAM) continue;
        TcType *same = tc_apply_body_eqs(ctx, start);
        const Path end = end_of_path(&path, k);
        for (uint32_t i = 0; i < ctx->body_eq_count; ++i) {
            TcType *sides[2] = {tc_mk_gen(ctx, sv_empty(), ctx->body_eqs[i].gen_id), tc_resolve(ctx, ctx->body_eqs[i].replacement)};
            if (tc_apply_body_eqs(ctx, sides[0]) != same && !tc_type_same(ctx, tc_apply_body_eqs(ctx, sides[0]), same)) continue;
            for (uint32_t s = 0; s < 2u; ++s) {
                Path other;
                if (sides[s]->kind == TC_TY_GEN_PARAM && path_of(ctx, sides[s], &other)) add_path(all, &other, other.count, &end);
            }
        }
    }
}

/* What is known of a type under any of its names. */
static void add_from_equal_paths(TcContext *ctx, const Path *path, ProtoSet *set) {
    Paths *all = TC_SCRATCH_N(ctx, Paths, 1);
    all->count = 0;
    add_path(all, path, path->count, &(Path){0});
    for (uint32_t i = 0; i < all->count; ++i) {
        if (i) path_protocols(ctx, &all->items[i], all->items[i].count, set);
        add_equal_paths(ctx, all, i);
    }
}

static void enter_owner(TcContext *ctx, uint32_t tid, const TcGenParamInfo *own, uint32_t own_count);

static bool pair_same_in_body(TcContext *ctx, TcType *x, TcType *y, TcType *a, TcType *b, unsigned depth) {
    if (!x || !y || depth > 8u) return false;
    x = tc_unwrap_alias(ctx, tc_resolve(ctx, x));
    y = tc_unwrap_alias(ctx, tc_resolve(ctx, y));
    if (x == y) return false;
    if ((tc_type_same(ctx, x, a) && tc_type_same(ctx, y, b)) ||
        (tc_type_same(ctx, x, b) && tc_type_same(ctx, y, a)))
        return true;
    if (x->kind != y->kind) return false;
    switch (x->kind) {
        case TC_TY_OPTIONAL:
        case TC_TY_ARRAY:
        case TC_TY_SET:
            return pair_same_in_body(ctx, x->as.inner, y->as.inner, a, b, depth + 1u);
        case TC_TY_DICT:
            return pair_same_in_body(ctx, x->as.dict.key, y->as.dict.key, a, b, depth + 1u) ||
                   pair_same_in_body(ctx, x->as.dict.val, y->as.dict.val, a, b, depth + 1u);
        case TC_TY_TUPLE:
            if (x->as.tuple.count != y->as.tuple.count) return false;
            for (uint32_t i = 0; i < x->as.tuple.count; ++i)
                if (pair_same_in_body(ctx, x->as.tuple.elems[i].type, y->as.tuple.elems[i].type, a, b, depth + 1u))
                    return true;
            return false;
        case TC_TY_NOMINAL:
            if (x->as.nominal.type_def_idx != y->as.nominal.type_def_idx ||
                x->as.nominal.type_arg_count != y->as.nominal.type_arg_count)
                return false;
            for (uint32_t i = 0; i < x->as.nominal.type_arg_count; ++i)
                if (pair_same_in_body(ctx, x->as.nominal.type_args[i], y->as.nominal.type_args[i], a, b, depth + 1u))
                    return true;
            return false;
        default:
            return false;
    }
}

/* Whether a body same-type equality combined with a protocol same-type rule
 * structurally equates `a` and `b` (e.g. `X.Opt.Value == X?` and `Opt.Value == Rep.Value?`
 * imply `X.Rep.Value == X`). */
bool tc_image_same_in_body(TcContext *ctx, TcType *a, TcType *b) {
    if (!ctx->opts.image || !ctx->body_eq_count || facts(ctx)->depth >= 8u) return false;
    ++facts(ctx)->depth;
    const uint64_t stamp = scope_stamp(ctx);
    bool found = false;
    for (uint32_t i = 0; !found && i < ctx->body_eq_count; ++i) {
        TcType lhs = {.kind = TC_TY_GEN_PARAM, .as.gen_param.id = ctx->body_eqs[i].gen_id};
        TcType *rhs = tc_resolve(ctx, ctx->body_eqs[i].replacement);
        Path path;
        if (!path_of(ctx, &lhs, &path) || !path.count) continue;
        for (uint32_t k = 0; !found && k < path.count; ++k) {
            const Path end = end_of_path(&path, k);
            TcType *self_ty = type_of_path(ctx, &path, k);
            if (!self_ty) continue;
            const ProtoSet *owner = stated_protocols(ctx, &path, k, stamp);
            for (uint32_t p = 0; !found && p < owner->count; ++p) {
                const ProtoRules *rules = protocol_rules(ctx, owner->tids[p]);
                for (uint32_t r = 0; !found && rules->equal && r < rules->count; ++r) {
                    const ProtoRule *q = &rules->items[r];
                    if (q->kind != SDK_REQ_SAME_TYPE || !q->other) continue;
                    if (!same_names(q->subject.names, q->subject.count, end.names, end.count)) continue;
                    TcAside aside;
                    tc_step_aside(ctx, &aside);
                    enter_owner(ctx, owner->tids[p], NULL, 0);
                    TcType *raw = tc_resolve_ast_type(ctx, q->other);
                    tc_step_back(ctx, &aside);
                    if (!raw || raw->kind == TC_TY_ERROR) continue;
                    TcSubst sub = {.self_type = self_ty};
                    TcType *other = tc_subst(ctx, raw, &sub, 0);
                    if (pair_same_in_body(ctx, other, rhs, a, b, 0)) found = true;
                }
            }
        }
    }
    --facts(ctx)->depth;
    return found;
}

static void add_equal_bounds(TcContext *ctx, TcType *type, ProtoSet *set);

/* All protocols that a parameter or a member of one has here. */
static const ProtoSet *all_protocols(TcContext *ctx, TcType *type, const Path *path) {
    uint64_t stamp = scope_stamp(ctx);
    KnownParam *k = known_param(facts(ctx)->all, type);
    if (k->set && k->stamp == stamp) return k->set;
    ProtoSet *set = ARENA_ALLOC(&ctx->arena, ProtoSet);
    *set = (ProtoSet){0};
    path_protocols(ctx, path, path->count, set);
    add_equal_bounds(ctx, type, set);
    add_from_equal_paths(ctx, path, set);
    if (set->unknown) return set;
    k = known_param(facts(ctx)->all, type);
    k->stamp = stamp;
    k->set = set;
    return set;
}

/* A type written in a protocol, with `self` for its Self. */
static TcType *in_protocol(TcContext *ctx, uint32_t proto, const AstType *at, TcType *self) {
    struct TcImageFacts *f = facts(ctx);
    if (!at || f->in_proto_count >= 32u) return NULL;
    for (uint32_t i = 0; i < f->in_proto_count; ++i) {
        if (f->in_proto_active[i].proto == proto && f->in_proto_active[i].at == at) return NULL;
    }
    f->in_proto_active[f->in_proto_count].proto = proto;
    f->in_proto_active[f->in_proto_count].at = at;
    ++f->in_proto_count;
    TcAside aside;
    tc_step_aside(ctx, &aside);
    ctx->cur_self_type = tc_image_self(ctx, proto);
    ctx->cur_owner_idx = proto;
    ctx->cur_file = proto < ctx->typedef_count && ctx->typedefs[proto].ast_decl ? ctx->typedefs[proto].file : aside.file;
    TcType *type = tc_resolve_ast_type(ctx, at);
    tc_step_back(ctx, &aside);
    --f->in_proto_count;
    if (!type) return NULL;
    TcSubst sub = {.self_type = self};
    return tc_subst(ctx, type, &sub, 0);
}

/* Replaces the end of the path by something simpler that a protocol says is the same type.
 * True when it did; `fixed` is set when that is a type and no path. */
static bool rewrite(TcContext *ctx, Path *path, TcType **fixed) {
    const uint64_t stamp = scope_stamp(ctx);
    for (uint32_t k = 0; k < path->count; ++k) {
        const ProtoSet owner = *stated_protocols(ctx, path, k, stamp);
        Path end = {.count = path->count - k};
        memcpy(end.names, path->names + k, end.count * sizeof(StrView));
        for (uint32_t i = 0; i < owner.count; ++i) {
            const ProtoRules *rules = protocol_rules(ctx, owner.tids[i]);
            for (uint32_t r = 0; rules->equal && r < rules->count; ++r) {
                const ProtoRule *q = &rules->items[r];
                if (q->kind != SDK_REQ_SAME_TYPE) continue;
                const Path *to = same_names(q->subject.names, q->subject.count, end.names, end.count) ? &q->same
                    : same_names(q->same.names, q->same.count, end.names, end.count) ? &q->subject : NULL;
                if (!to) continue;
                if (to == &q->same && !to->count) {
                    TcType *resolved = in_protocol(ctx, owner.tids[i], q->other, type_of_path(ctx, path, k));
                    if (!resolved) continue;
                    *fixed = resolved;
                    return true;
                }
                if (!simpler(to, &end)) continue;
                memcpy(path->names + k, to->names, to->count * sizeof(StrView));
                path->count = k + to->count;
                return true;
            }
        }
    }
    return false;
}

static TcType *simplify(TcContext *ctx, Path *path) {
    TcType *fixed = NULL;
    for (unsigned guard = 0; guard < 32u && !fixed && rewrite(ctx, path, &fixed); ++guard) {}
    return fixed;
}

/* With Index == Indices.Element, a protocol that fixes Indices fixes Index too. */
static TcType *fixed_by_longer(TcContext *ctx, const Path *path) {
    struct TcImageFacts *f = facts(ctx);
    if (path->count != 1u || f->settle_depth > 16u) return NULL;
    ++f->settle_depth;
    TcType *result = NULL;
    const uint64_t stamp = scope_stamp(ctx);
    const ProtoSet owner = *stated_protocols(ctx, path, 0, stamp);
    for (uint32_t i = 0; !result && i < owner.count; ++i) {
        const ProtoRules *rules = protocol_rules(ctx, owner.tids[i]);
        for (uint32_t r = 0; !result && rules->equal && r < rules->count; ++r) {
            const ProtoRule *q = &rules->items[r];
            if (q->kind != SDK_REQ_SAME_TYPE) continue;
            const Path *to = same_names(q->subject.names, q->subject.count, path->names, 1u) ? &q->same
                : same_names(q->same.names, q->same.count, path->names, 1u) ? &q->subject : NULL;
            if (!to || to->count < 2u) continue;
            Path first = {.root = path->root, .count = 1u, .names = {to->names[0]}};
            TcType *type = simplify(ctx, &first);
            if (!type && ctx->body_eq_count) {
                /* A same-type requirement of this body can fix the first
                 * component even when the protocol leaves it abstract. */
                TcType *component = type_of_path(ctx, &first, first.count);
                TcType *known = tc_apply_body_eqs(ctx, component);
                if (known && known->kind != TC_TY_GEN_PARAM && known->kind != TC_TY_ERROR) type = known;
            }
            for (uint32_t k = 1; type && k < to->count; ++k) type = tc_image_project(ctx, type, to->names[k]);
            if (type && type->kind != TC_TY_GEN_PARAM && type->kind != TC_TY_ERROR) result = type;
        }
    }
    --f->settle_depth;
    return result;
}

/* T == U.Part lets a requirement of U fix T.Item. Look back through
 * the equalities that chose T as representative and retry that projection
 * without asking for the same representative again. */
static TcType *fixed_by_equivalent_root(TcContext *ctx, const Path *path) {
    if (!path->count || path->root->kind != TC_TY_GEN_PARAM) return NULL;
    for (uint32_t i = 0; i < ctx->body_eq_count; ++i) {
        const TcSubstPair eq = ctx->body_eqs[i];
        TcType *rhs = tc_resolve(ctx, eq.replacement);
        if (rhs->kind != TC_TY_GEN_PARAM || rhs->as.gen_param.id != path->root->as.gen_param.id) continue;
        Path other;
        TcType *lhs = tc_mk_gen(ctx, sv_empty(), eq.gen_id);
        if (!path_of(ctx, lhs, &other) || other.count + path->count > 12u) continue;
        for (uint32_t k = 0; k < path->count; ++k) push_name(&other, path->names[k]);
        TcType *fixed = simplify(ctx, &other);
        if (fixed) return fixed;
    }
    return NULL;
}

static TcType *settle_path(TcContext *ctx, Path *path) {
    struct TcImageFacts *f = facts(ctx);
    if (f->settle_depth > 16u) return NULL;
    ++f->settle_depth;
    TcType *fixed = simplify(ctx, path);
    if (!fixed) fixed = fixed_by_longer(ctx, path);
    if (!fixed) fixed = fixed_by_equivalent_root(ctx, path);
    if (!fixed && ctx->body_eq_count && !f->in_settle_eq) {
        f->in_settle_eq = true;
        Paths *all = TC_SCRATCH_N(ctx, Paths, 1);
        all->count = 0;
        add_path(all, path, path->count, &(Path){0});
        for (uint32_t i = 0; !fixed && i < all->count; ++i) {
            if (i) {
                Path copy = all->items[i];
                TcType *cand = simplify(ctx, &copy);
                if (!cand) cand = fixed_by_longer(ctx, &copy);
                if (cand) {
                    fixed = cand;
                } else if (copy.count < all->items[i].count) {
                    cand = type_of_path(ctx, &copy, copy.count);
                    if (cand && cand->kind != TC_TY_ERROR) {
                        TcType *rep = tc_apply_body_eqs(ctx, cand);
                        if (rep && rep->kind != TC_TY_ERROR &&
                            (rep->kind != TC_TY_GEN_PARAM || !tc_type_same(ctx, rep, type_of_path(ctx, path, path->count))))
                            fixed = rep;
                    }
                }
            }
            if (!fixed) add_equal_paths(ctx, all, i);
        }
        f->in_settle_eq = false;
    }
    --f->settle_depth;
    return fixed ? fixed : type_of_path(ctx, path, path->count);
}

/* An alias that one of the protocols declares, for a type that conforms to it. */
static TcType *protocol_alias(TcContext *ctx, const ProtoSet *set, StrView name, TcType *self) {
    if (!set->count) return NULL;
    const uint32_t nh = sv_hash(name);
    struct TcImageFacts *f = facts(ctx);
    uint32_t scope_key = (ctx->opts.members_need_import && ctx->cur_file < ctx->own_file_count &&
                          !tc_image_in_aside(ctx)) ? (ctx->cur_file + 1u) : 0u;
    uint32_t op = (scope_key << 2) | 1u;
    uint32_t h = 0;
    if (set->made) {
        h = pm_hash(set, set->stamp, op, nh);
        const ProtoMemberCache *hit = pm_get(f, set, set->stamp, op, name, h);
        if (hit) {
            if (hit->result_tid == TC_NO_INDEX) return NULL;
            return in_protocol(ctx, hit->result_tid, hit->decl->as.alias_decl.aliased_type, self);
        }
    }
    for (uint32_t i = 0; i < set->count; ++i) {
        SdkDeclId id;
        const AstDecl *d = member_type_h(ctx, set->tids[i], name, nh, DECL_TYPEALIAS, &id);
        if (d && !d->as.alias_decl.generics.param_count) {
            if (set->made) pm_put(ctx, f, set, set->stamp, op, name, h, set->tids[i], d);
            return in_protocol(ctx, set->tids[i], d->as.alias_decl.aliased_type, self);
        }
    }
    if (set->made) pm_put(ctx, f, set, set->stamp, op, name, h, TC_NO_INDEX, NULL);
    return NULL;
}

static TcType *member_of_path(TcContext *ctx, TcType *base, StrView name) {
    Path path;
    ProtoSet set = {0};
    if (!path_of(ctx, base, &path)) return tc_mk_error(ctx);
    path_protocols(ctx, &path, path.count, &set);
    if (declaring_protocol(ctx, &set, name) == TC_NO_INDEX) {
        TcType *alias = protocol_alias(ctx, &set, name, base);
        if (alias || (set.count && !set.unknown)) return alias;
        if (base->kind != TC_TY_GEN_PARAM) return NULL;
        return tc_intern_projection(ctx, base, name);
    }
    /* Where T is a Box<Int>, its members are those of the class. */
    bool unknown = false;
    TcType *class = set.has_class ? class_bound(ctx, base, &unknown) : NULL;
    if (class && class->kind == TC_TY_NOMINAL && declares_member_type(ctx, class->as.nominal.type_def_idx, name)) {
        TcType *own = tc_image_project(ctx, class, name);
        if (own && own->kind != TC_TY_ERROR) return tc_apply_body_eqs(ctx, own);
    }
    if (!push_name(&path, name)) return tc_mk_error(ctx);
    TcType *type = settle_path(ctx, &path);
    return type ? tc_apply_body_eqs(ctx, type) : tc_mk_error(ctx);
}

/* ---- Associated types of a concrete type ---- */

static void arguments_subst(TcContext *ctx, TcSubst *sub, TcType *type, uint32_t tid) {
    *sub = (TcSubst){.self_type = type};
    tc_bind_type_args(ctx, sub, type, tid);
}

static void enter_owner(TcContext *ctx, uint32_t tid, const TcGenParamInfo *own, uint32_t own_count) {
    if (tid != TC_NO_INDEX) {
        TcTypeScope unused;
        tc_enter_type(ctx, tid, &unused);
        if (ctx->typedefs[tid].kind == TC_NOM_PROTOCOL) ctx->cur_self_type = tc_image_self(ctx, tid);
    }
    tc_push_gen_params(ctx, own, own_count);
}

/* The superclass that a class of the image states, in the parameters of the class. */
static TcType *stated_superclass(TcContext *ctx, uint32_t tid, SdkDeclId id) {
    SdkDeclId super = sdk_superclass(ctx->opts.image, id);
    uint32_t def = super != SDK_NONE ? tc_image_typedef(ctx, super) : TC_NO_INDEX;
    if (super == SDK_NONE) return NULL;
    if (def == TC_NO_INDEX) return tc_mk_error(ctx);
    if (!ctx->typedefs[def].gen_param_count) return tc_build_owner_self_type(ctx, &ctx->typedefs[def], def);
    const AstDecl *d = sdk_ast(ctx->opts.image, id);
    for (uint32_t i = 0; d && d->kind == DECL_CLASS && i < d->as.type_decl.inherit_count; ++i) {
        const AstType *at = d->as.type_decl.inherits[i];
        SdkDeclId named = sdk_type_decl(ctx->opts.image, at);
        if (named != super && (named == SDK_NONE || sdk_alias_target(ctx->opts.image, named) != super)) continue;
        TcAside aside;
        tc_step_aside(ctx, &aside);
        enter_owner(ctx, tid, NULL, 0);
        TcType *type = tc_resolve_ast_type(ctx, at);
        tc_step_back(ctx, &aside);
        return type;
    }
    return tc_mk_error(ctx);
}

/* The superclass of a class of the program or of the image, with the arguments of `type` put
 * in. NULL for a root class, the error type when the arguments are not known. */
/* A module file has the superclass among the names after the class, without its arguments. */
static TcType *module_superclass(TcContext *ctx, uint32_t tid) {
    for (uint32_t i = 0; i < ctx->typedefs[tid].inherit_count; ++i) {
        uint32_t def = inherit_def(ctx, ctx->typedefs[tid].inherits[i], ctx->typedefs[tid].inherit_tids, i);
        if (def == TC_NO_INDEX) return tc_mk_error(ctx);
        if (def == tid || ctx->typedefs[def].kind != TC_NOM_CLASS) continue;
        return ctx->typedefs[def].gen_param_count ? tc_mk_error(ctx) : tc_build_owner_self_type(ctx, &ctx->typedefs[def], def);
    }
    return NULL;
}

TcType *tc_image_superclass(TcContext *ctx, TcType *type, uint32_t tid) {
    if (tid >= ctx->typedef_count || ctx->typedefs[tid].kind != TC_NOM_CLASS) return NULL;
    SdkDeclId id = tc_image_id(ctx, tid);
    TcType *super = id != SDK_NONE ? stated_superclass(ctx, tid, id) : tc_superclass(ctx, tid);
    if (!super && ctx->typedefs[tid].is_from_rmod) super = module_superclass(ctx, tid);
    if (!super || super->kind == TC_TY_ERROR) return super;
    TcSubst sub;
    arguments_subst(ctx, &sub, type, tid);
    return tc_subst(ctx, super, &sub, 0);
}

static TcImageAnswer clause_holds(TcContext *ctx, const AstWhereClause *where, TcType *type, uint32_t tid);
static bool has_param(TcContext *ctx, TcType *t, unsigned depth);

/* An alias in an extension is a member only for arguments satisfying that
 * extension. A different conformance may supply its own inferred witness. */
TcImageAnswer tc_image_alias_applies(TcContext *ctx, TcType *type, uint32_t tid, StrView name) {
    if (tid >= ctx->typedef_count || !type) return TC_IMAGE_YES;
    TcAssociated *a = tc_visible_associated(ctx, tid, name);
    if (!a || a->decl->kind != DECL_TYPEALIAS || !a->where || !a->where->req_count) return TC_IMAGE_YES;
    /* A function signature can infer these bounds from the alias itself.
     * The declaration pass checks dependent uses under the finished signature. */
    if (has_param(ctx, type, 0)) return TC_IMAGE_YES;
    return clause_holds(ctx, a->where, type, tid);
}

/* A body can see aliases inferred from conformances checked in this file or
 * an earlier one. A later file contributes only its explicit declarations. */
TcType *tc_image_inferred_alias(TcContext *ctx, TcType *type, uint32_t tid, StrView name) {
    ProtoSet here = {0};
    TcType *other = NULL;
    for (TcAssociated *a = ctx->typedefs[tid].associated; a; a = a->next) {
        if (a->decl->kind != DECL_TYPEALIAS || !sv_eq(a->decl->as.alias_decl.name.name, name) ||
            tc_hidden_associated(ctx, a, tid)) continue;
        if (a->where && a->where->req_count && clause_holds(ctx, a->where, type, tid) != TC_IMAGE_YES) continue;
        TcNameRef ref = {.tid = TC_NO_INDEX, .alias = tc_associated_type(ctx, tid, a), .decl = a->decl};
        if (!ref.alias || a->generic || other) return tc_mk_error(ctx);
        bool missing = false;
        other = tc_named_type(ctx, &ref, type, NULL, 0, &missing);
        if (missing || !other) return tc_mk_error(ctx);
    }
    if (other) return other;
    const TcTypeDef *td = &ctx->typedefs[tid];
    if (td->ast_decl && td->file <= ctx->cur_file) {
        find_beside(ctx, tid, td->ast_decl, &here);
        if (declaring_protocol(ctx, &here, name) != TC_NO_INDEX) return tc_image_project(ctx, type, name);
    }
    for (const SourceExtension *e = facts(ctx)->extensions[tid]; e; e = e->next) {
        if (e->file > ctx->cur_file || !e->decl->as.type_decl.inherit_count) continue;
        find_beside(ctx, tid, e->decl, &here);
        if (declaring_protocol(ctx, &here, name) == TC_NO_INDEX) continue;
        const AstWhereClause *where = &e->decl->as.type_decl.where_clause;
        if (where->req_count && clause_holds(ctx, where, type, tid) != TC_IMAGE_YES) continue;
        return tc_image_project(ctx, type, name);
    }
    return NULL;
}

/* A written type or alias wins. A same-named parameter of the source type is
 * a fallback after inference from members and same-type requirements. */
static TcType *stated_witness(TcContext *ctx, TcType *type, uint32_t tid, StrView name, TcType **parameter) {
    TcSubst sub;
    arguments_subst(ctx, &sub, type, tid);
    SdkDeclId id = tc_image_id(ctx, tid);
    SdkDecl owner_d = {0};
    if (id != SDK_NONE) (void)sdk_decl(ctx->opts.image, id, &owner_d);
    SdkIds ids = id != SDK_NONE ? sdk_members(ctx->opts.image, id, name) : (SdkIds){0};
    TcType *found = NULL;
    SdkDeclId found_id = SDK_NONE;
    bool found_ext = false;
    for (uint32_t i = 0; i < ids.count; ++i) {
        SdkDecl d;
        if (!tc_image_sees_member(ctx, id, ids.ids[i])) continue;
        if (!sdk_decl(ctx->opts.image, ids.ids[i], &d) || (d.flags & SDK_DECL_UNAVAILABLE)) continue;
        if (d.kind != DECL_TYPEALIAS && d.kind != DECL_STRUCT && d.kind != DECL_CLASS && d.kind != DECL_ENUM) continue;
        /* A nested type supplied by the program takes precedence over an
         * extension seen only through the imports of another source file. */
        if (!tc_image_file_sees(ctx, ids.ids[i])) {
            uint32_t local = tc_child_type(ctx, tid, name);
            if (local < ctx->typedef_count && tc_is_program_type(&ctx->typedefs[local])) continue;
        }
        uint32_t inner = tc_image_typedef(ctx, ids.ids[i]);
        if (inner == TC_NO_INDEX) return tc_mk_error(ctx);
        TcType *target = d.kind == DECL_TYPEALIAS ? tc_image_alias_target(ctx, inner)
                                                  : tc_build_owner_self_type(ctx, &ctx->typedefs[inner], inner);
        struct TcImageFacts *f = facts(ctx);
        const bool saved_hit = f->assumed_hit;
        f->assumed_hit = false;
        target = target ? tc_subst(ctx, target, &sub, 0) : tc_mk_error(ctx);
        const bool hit = f->assumed_hit;
        f->assumed_hit = saved_hit || hit;
        if (hit) return NULL;
        if (found && !tc_type_same(ctx, found, target)) return tc_mk_error(ctx);
        found = target;
        found_id = ids.ids[i];
        found_ext = id != SDK_NONE && d.module != owner_d.module;
    }
    if (found && (!found_ext || tc_image_file_sees_member(ctx, found_id))) return found;
    TcNameRef ref;
    /* The program can add the alias to a type of the library in an extension. */
    if (tc_own_nested_type(ctx, tid, name, &ref) &&
        (id == SDK_NONE || ref.alias || (ref.tid < ctx->typedef_count && tc_is_program_type(&ctx->typedefs[ref.tid])))) {
        if (ref.decl) {
            const TcImageAnswer applies = tc_image_alias_applies(ctx, type, tid, name);
            if (applies == TC_IMAGE_UNKNOWN) return tc_mk_error(ctx);
            if (applies == TC_IMAGE_NO) return found;
        }
        bool missing;
        return tc_named_type(ctx, &ref, type, NULL, 0, &missing);
    }
    if (found) return found;
    if (has_raw_type(ctx, tid) && sv_eq_cstr(name, "RawValue")) return ctx->typedefs[tid].raw_type;
    for (uint32_t i = 0; i < ctx->typedefs[tid].gen_param_count; ++i) {
        if (!sv_eq(ctx->typedefs[tid].gen_params[i].name, name)) continue;
        TcType *arg = tc_subst_lookup(&sub, ctx->typedefs[tid].gen_params[i].id);
        if (id != SDK_NONE || !ctx->typedefs[tid].ast_decl) return arg;
        *parameter = arg;
        break;
    }
    return NULL;
}

/* Whether a member can be the one that a requirement asks for, going by the form of its types.
 * `self` is the struct or enum that conforms, or no index where that is not known. */
static bool fits(TcContext *ctx, uint32_t self, TcType *want, TcType *have, unsigned depth) {
    if (!want || !have) return want == have;
    want = tc_unwrap_alias(ctx, tc_resolve(ctx, want));
    have = tc_unwrap_alias(ctx, tc_resolve(ctx, have));
    if (depth > 24u || want->kind == TC_TY_GEN_PARAM || want->kind == TC_TY_ERROR || have->kind == TC_TY_ERROR) return true;
    if (want->kind == TC_TY_NOMINAL && is_self_of_protocol(ctx, want))
        return self == TC_NO_INDEX || have->kind != TC_TY_NOMINAL || is_self_of_protocol(ctx, have) || have->as.nominal.type_def_idx == self;
    if (have->kind == TC_TY_VAR || want->kind != have->kind) return have->kind == TC_TY_VAR;
    switch (want->kind) {
        case TC_TY_PRIM: return want->as.prim == have->as.prim;
        case TC_TY_OPTIONAL: case TC_TY_ARRAY: case TC_TY_SET: case TC_TY_METATYPE:
            return fits(ctx, self, want->as.inner, have->as.inner, depth + 1u);
        case TC_TY_DICT:
            return fits(ctx, self, want->as.dict.key, have->as.dict.key, depth + 1u) &&
                   fits(ctx, self, want->as.dict.val, have->as.dict.val, depth + 1u);
        case TC_TY_TUPLE:
            if (want->as.tuple.count != have->as.tuple.count) return false;
            for (uint32_t i = 0; i < want->as.tuple.count; ++i)
                if (!fits(ctx, self, want->as.tuple.elems[i].type, have->as.tuple.elems[i].type, depth + 1u)) return false;
            return true;
        case TC_TY_FUNC:
            if (want->as.func.param_count != have->as.func.param_count) return false;
            for (uint32_t i = 0; i < want->as.func.param_count; ++i)
                if (!fits(ctx, self, want->as.func.params[i].type, have->as.func.params[i].type, depth + 1u)) return false;
            return fits(ctx, self, want->as.func.ret, have->as.func.ret, depth + 1u);
        case TC_TY_NOMINAL:
            if (want->as.nominal.type_def_idx != have->as.nominal.type_def_idx ||
                want->as.nominal.type_arg_count != have->as.nominal.type_arg_count) return false;
            for (uint32_t i = 0; i < want->as.nominal.type_arg_count; ++i)
                if (!fits(ctx, self, want->as.nominal.type_args[i], have->as.nominal.type_args[i], depth + 1u)) return false;
            return true;
        default: return true;
    }
}

static bool member_fits(TcContext *ctx, uint32_t self, const TcMemberDef *want, const TcMemberDef *have) {
    if (have->is_static != want->is_static || !sv_eq(have->name, want->name) || have->param_count != want->param_count ||
        (want->kind == TC_MEM_FUNC) != (have->kind == TC_MEM_FUNC) || want->not_known || have->not_known) return false;
    for (uint32_t i = 0; i < want->param_count; ++i)
        if (!sv_eq(want->params[i].label, have->params[i].label) ||
            !fits(ctx, self, want->params[i].type, have->params[i].type, 0)) return false;
    if (want->kind == TC_MEM_INIT || have->kind == TC_MEM_INIT) return want->kind == have->kind;
    return fits(ctx, self, want->ret_type, have->ret_type, 0);
}

bool tc_may_satisfy(TcContext *ctx, const TcMemberDef *want, const TcMemberDef *have) {
    return member_fits(ctx, TC_NO_INDEX, want, have);
}

/* What stands in `have` where the requirement has the associated type `id`. */
static TcType *match_member(TcContext *ctx, uint32_t self, const TcMemberDef *want, const TcMemberDef *have, uint32_t id) {
    if (!member_fits(ctx, self, want, have)) return NULL;
    TcType *match = tc_witness_argument(ctx, want->ret_type, have->ret_type, id, 0);
    for (uint32_t i = 0; !match && i < want->param_count; ++i)
        match = tc_witness_argument(ctx, want->params[i].type, have->params[i].type, id, 0);
    return match && match->kind != TC_TY_ERROR && match->kind != TC_TY_VAR ? match : NULL;
}

/* The k-th requirement of a protocol. False after the last one. */
static bool requirement_at(TcContext *ctx, uint32_t proto, uint32_t k, const TcMemberDef **out) {
    *out = NULL;
    SdkDeclId id = tc_image_id(ctx, proto);
    if (id == SDK_NONE) {
        if (k >= ctx->typedefs[proto].member_count) return false;
        if (!ctx->typedefs[proto].members[k].is_protocol_default) *out = &ctx->typedefs[proto].members[k];
        return true;
    }
    SdkDecl d;
    if (!sdk_decl(ctx->opts.image, id, &d) || k >= d.members.count) return false;
    *out = tc_image_member(ctx, d.members.ids[k]);
    return true;
}

typedef struct Search {
    TcType *type;
    uint32_t tid, proto, id;
    StrView name;
    bool unknown;
} Search;

static bool mentions(TcContext *ctx, const TcMemberDef *want, uint32_t id) {
    if (tc_witness_argument(ctx, want->ret_type, want->ret_type, id, 0)) return true;
    for (uint32_t i = 0; i < want->param_count; ++i)
        if (tc_witness_argument(ctx, want->params[i].type, want->params[i].type, id, 0)) return true;
    return false;
}

/* What a function can throw, in the names of the type that declares it. */
static TcType *thrown_by(TcContext *ctx, const TcMemberDef *m, uint32_t owner) {
    const AstDecl *d = m->ast_decl;
    if (!d || d->kind != DECL_FUNC) return NULL;
    if (!d->as.func_decl.throws_type)
        return m->is_throws || m->is_rethrows || (d->mods & MOD_RETHROWS) ? tc_error_existential(ctx) : tc_mk_never(ctx);
    TcAside aside;
    tc_step_aside(ctx, &aside);
    ctx->cur_file = m->file;
    enter_owner(ctx, owner, m->gen_params, m->gen_param_count);
    TcType *type = tc_resolve_ast_type(ctx, d->as.func_decl.throws_type);
    tc_step_back(ctx, &aside);
    return type;
}

/* `throws(Failure)` in the requirement: Failure is what the member throws. */
static bool thrown_is(TcContext *ctx, const Search *s, const TcMemberDef *want) {
    if (!want->ast_decl || want->ast_decl->kind != DECL_FUNC || !want->ast_decl->as.func_decl.throws_type) return false;
    const TcType *error = thrown_by(ctx, want, s->proto);
    return error && error->kind == TC_TY_GEN_PARAM && error->as.gen_param.id == s->id;
}

static TcType *match_thrown(TcContext *ctx, const Search *s, const TcMemberDef *want, const TcMemberDef *have) {
    return thrown_is(ctx, s, want) ? thrown_by(ctx, have, s->tid) : NULL;
}

/* A member can spell Self by the name of its type. Check in the declaring scope,
 * and leave explicit specializations alone since they may project another witness. */
static bool names_member_owner(TcContext *ctx, const TcMemberDef *have, const AstType *at) {
    if (!at || at->kind == TYPE_SELF) return true;
    const uint32_t tid = have->owner_type_idx;
    if (tid >= ctx->typedef_count || !ctx->typedefs[tid].ast_decl || at->kind != TYPE_NAMED ||
        !sv_eq(tc_last_name(ctx->typedefs[tid].name), at->as.named.name.name)) return false;
    for (const AstType *part = at; part; part = part->as.named.base)
        if (part->kind != TYPE_NAMED || part->as.named.generic_arg_count) return false;

    TcAside aside;
    tc_step_aside(ctx, &aside);
    ctx->cur_file = have->file;
    ctx->cur_owner_idx = tid;
    ctx->in_extension = have->extension_where != NULL;
    tc_push_gen_params(ctx, ctx->typedefs[tid].gen_params, ctx->typedefs[tid].gen_param_count);
    tc_push_gen_params(ctx, have->gen_params, have->gen_param_count);
    TcNameRef ref;
    TcType *outer;
    bool same = tc_lookup_written_type(ctx, at, &ref, &outer) && ref.tid == tid;
    tc_step_back(ctx, &aside);
    return same;
}

static bool mentions_self_name(TcContext *ctx, const TcMemberDef *have, const AstType *at, StrView name, unsigned depth) {
    if (!at || depth > 16u) return false;
    switch (at->kind) {
        case TYPE_NAMED:
            if (!at->as.named.generic_arg_count && sv_eq(at->as.named.name.name, name) &&
                names_member_owner(ctx, have, at->as.named.base))
                return true;
            for (uint32_t i = 0; i < at->as.named.generic_arg_count; ++i)
                if (mentions_self_name(ctx, have, at->as.named.generic_args[i], name, depth + 1u)) return true;
            return false;
        case TYPE_TUPLE:
            for (uint32_t i = 0; i < at->as.tuple.elem_count; ++i)
                if (mentions_self_name(ctx, have, at->as.tuple.elems[i].type, name, depth + 1u)) return true;
            return false;
        case TYPE_OPTIONAL:
        case TYPE_IUO:
        case TYPE_ARRAY:
            return mentions_self_name(ctx, have, at->as.unary.inner, name, depth + 1u);
        case TYPE_FUNC:
            for (uint32_t i = 0; i < at->as.func.param_count; ++i)
                if (mentions_self_name(ctx, have, at->as.func.params[i], name, depth + 1u)) return true;
            return mentions_self_name(ctx, have, at->as.func.ret_type, name, depth + 1u);
        case TYPE_DICT:
            return mentions_self_name(ctx, have, at->as.dict.key, name, depth + 1u) ||
                   mentions_self_name(ctx, have, at->as.dict.value, name, depth + 1u);
        case TYPE_ATTRIBUTED:
            return mentions_self_name(ctx, have, at->as.attributed.inner, name, depth + 1u);
        default:
            return false;
    }
}

/* `var storage: Storage` or `func f() -> (Iterator, Int)` asks what the associated type is, so it cannot decide it. */
static bool asks_itself(TcContext *ctx, const TcMemberDef *have, StrView name) {
    const AstDecl *d = have->ast_decl;
    if (!d) return false;
    if (d->kind == DECL_FUNC || d->kind == DECL_INIT || d->kind == DECL_SUBSCRIPT) {
        for (uint32_t i = 0; i < d->as.func_decl.param_count; ++i)
            if (mentions_self_name(ctx, have, d->as.func_decl.params[i].type, name, 0)) return true;
        return mentions_self_name(ctx, have, d->as.func_decl.ret_type, name, 0);
    }
    if (d->kind != DECL_LET && d->kind != DECL_VAR) return false;
    for (uint32_t i = 0; i < d->as.var_decl.binding_count; ++i) {
        const AstPattern *p = d->as.var_decl.bindings[i].pattern;
        if (p && p->kind == PAT_IDENT && sv_eq(p->as.ident.name, have->name))
            return mentions_self_name(ctx, have, d->as.var_decl.bindings[i].type, name, 0);
    }
    return false;
}

/* A class may have the member from its superclass, whose Self is another. */
static uint32_t value_type_of(const TcContext *ctx, const Search *s) {
    const uint32_t kind = s->tid < ctx->typedef_count ? ctx->typedefs[s->tid].kind : TC_NOM_PROTOCOL;
    return kind == TC_NOM_STRUCT || kind == TC_NOM_ENUM ? s->tid : TC_NO_INDEX;
}

static bool path_has_name(const Path *p, StrView name) {
    for (uint32_t i = 0; i < p->count; ++i)
        if (sv_eq(p->names[i], name)) return true;
    return false;
}

static TcType *project_path(TcContext *ctx, TcType *base, const Path *p, uint32_t from) {
    TcType *at = base;
    for (uint32_t k = from; at && at->kind != TC_TY_ERROR && k < p->count; ++k)
        at = tc_image_project(ctx, at, p->names[k]);
    return at;
}

/* Reject a candidate inferred associated type that violates direct protocol requirements
 * on Self.<Assoc> (e.g. Index == Indices.Element), so defaults can still be selected. */
static bool witness_allowed(TcContext *ctx, const Search *s, TcType *candidate) {
    if (!candidate || candidate->kind == TC_TY_ERROR || candidate->kind == TC_TY_VAR ||
        candidate->kind == TC_TY_GEN_PARAM || !s->type || s->proto == TC_NO_INDEX)
        return true;
    const ProtoRules *rules = protocol_rules(ctx, s->proto);
    if (!rules) return true;
    /* Temporarily assume this candidate for (s->type, s->name) so sibling requirements such as
     * Failure == AsyncIterator.Failure do not fall back to protocol defaults while checking it. */
    struct TcImageFacts *f = facts(ctx);
    int assumed_idx = -1;
    TcType *saved_val = NULL;
    bool pushed = false;
    for (uint32_t i = f->assumed_count; i; --i) {
        if (f->assumed[i - 1u].type == s->type && sv_eq(f->assumed[i - 1u].name, s->name)) {
            assumed_idx = (int)(i - 1u);
            saved_val = f->assumed[assumed_idx].value;
            f->assumed[assumed_idx].value = candidate;
            break;
        }
    }
    if (assumed_idx < 0 && f->assumed_count < 32u) {
        assumed_idx = (int)f->assumed_count;
        f->assumed[f->assumed_count++] = (Assumed){.type = s->type, .name = s->name, .value = candidate};
        pushed = true;
    }
    bool ok = true;
    TcSubst sub;
    arguments_subst(ctx, &sub, s->type, s->tid);
    TcType *check = tc_subst(ctx, candidate, &sub, 0);
    if (!check || check->kind == TC_TY_ERROR) check = candidate;
    for (uint32_t r = 0; ok && r < rules->count; ++r) {
        const ProtoRule *q = &rules->items[r];
        if (q->kind == SDK_REQ_CONFORMS && q->subject.count == 1 &&
            sv_eq(q->subject.names[0], s->name) && q->def != TC_NO_INDEX) {
            if (conforms(ctx, check, q->def) == TC_IMAGE_NO) ok = false;
        }
        if (!ok || q->kind != SDK_REQ_SAME_TYPE || !q->subject.count || !q->same.count) continue;
        const bool l_root = sv_eq(q->subject.names[0], s->name);
        const bool r_root = sv_eq(q->same.names[0], s->name);
        if (!l_root && !r_root) continue;
        if ((!l_root && path_has_name(&q->subject, s->name)) || (!r_root && path_has_name(&q->same, s->name)))
            continue;
        const bool saved_hit = f->assumed_hit;
        f->assumed_hit = false;
        /* When projecting the conforming type while a candidate for one of its
         * associated types is still tentative, do not treat another associated
         * type's protocol default as contradicting the candidate. */
        TcType *lhs = NULL, *rhs = NULL;
        if (l_root) {
            lhs = project_path(ctx, check, &q->subject, 1);
        } else {
            uint32_t saved = f->no_default_witness;
            f->no_default_witness = 1;
            lhs = project_path(ctx, s->type, &q->subject, 0);
            f->no_default_witness = saved;
        }
        if (r_root) {
            rhs = project_path(ctx, check, &q->same, 1);
        } else {
            uint32_t saved = f->no_default_witness;
            f->no_default_witness = 1;
            rhs = project_path(ctx, s->type, &q->same, 0);
            f->no_default_witness = saved;
        }
        const bool hit = f->assumed_hit;
        f->assumed_hit = saved_hit;
        if (hit) continue;
        if (!lhs || !rhs || lhs->kind == TC_TY_ERROR || rhs->kind == TC_TY_ERROR) continue;
        if (lhs->kind == TC_TY_VAR || rhs->kind == TC_TY_VAR ||
            lhs->kind == TC_TY_GEN_PARAM || rhs->kind == TC_TY_GEN_PARAM) continue;
        if (!tc_type_same(ctx, lhs, rhs)) ok = false;
    }
    if (pushed) --f->assumed_count;
    else if (assumed_idx >= 0) f->assumed[assumed_idx].value = saved_val;
    return ok;
}

/* A subscript can supply an associated result only at the right position.
 * Check independently known key types before accepting an overload. */
static bool subscript_keys_fit(TcContext *ctx, const Search *s, const TcMemberDef *want, const TcMemberDef *have) {
    if (want->kind != TC_MEM_SUBSCRIPT) return true;
    for (uint32_t i = 0; i < want->param_count; ++i) {
        TcType *key = want->params[i].type;
        if (!key || key->kind != TC_TY_GEN_PARAM || key->as.gen_param.id == s->id ||
            key->as.gen_param.id >= ctx->gen_slot_cap) continue;
        const TcAssociated *a = ctx->gen_slots[key->as.gen_param.id].associated;
        if (!a) continue;
        /* Choose an unconditional witness before specialization can make
         * two unrelated keys coincide. */
        const TcTypeDef *td = &ctx->typedefs[s->tid];
        bool generic = (td->ast_decl || td->image_id) && td->gen_param_count && !have->extension_where;
        TcType *base = generic && !td->conditional && !tc_names_a_param(ctx, s->type)
                           ? tc_build_owner_self_type(ctx, td, s->tid) : s->type;
        struct TcImageFacts *f = facts(ctx);
        ++f->no_default_witness;
        TcType *known = tc_image_project(ctx, base, a->decl->as.alias_decl.name.name);
        --f->no_default_witness;
        if (!known || tc_names_a_param(ctx, known)) continue;
        TcSubst sub;
        arguments_subst(ctx, &sub, base, s->tid);
        TcType *given = tc_subst(ctx, have->params[i].type, &sub, 0);
        if (!given || (tc_names_a_param(ctx, given) && !(generic && given->kind == TC_TY_GEN_PARAM))) continue;
        if (!tc_type_same(ctx, known, given)) return false;
    }
    return true;
}

/* What `have` gives for the associated type. One that fits but whose type is not known leaves
 * the answer open: nothing else may be taken in its place. */
static TcType *take_match(TcContext *ctx, Search *s, const TcMemberDef *want, const TcMemberDef *have) {
    if (have->is_protocol_default || !sv_eq(have->name, want->name)) return NULL;
    if (have->not_known || (!have->ret_type && have->kind != TC_MEM_INIT)) {
        s->unknown = s->unknown || (mentions(ctx, want, s->id) && have->param_count == want->param_count);
        return NULL;
    }
    const uint32_t self = value_type_of(ctx, s);
    TcType *match = match_member(ctx, self, want, have, s->id);
    if (match) return subscript_keys_fit(ctx, s, want, have) && witness_allowed(ctx, s, match) ? match : NULL;
    if (!member_fits(ctx, self, want, have)) return NULL;
    match = match_thrown(ctx, s, want, have);
    if (match && match->kind != TC_TY_ERROR) return match;
    if (asks_itself(ctx, have, s->name)) return NULL;
    bool open = tc_witness_argument(ctx, want->ret_type, want->ret_type, s->id, 0) &&
                (tc_type_has_unknown(ctx, have->ret_type, 0) || tc_type_has_variable(ctx, have->ret_type, 0));
    for (uint32_t i = 0; !open && i < want->param_count; ++i)
        open = tc_witness_argument(ctx, want->params[i].type, want->params[i].type, s->id, 0) &&
               (tc_type_has_unknown(ctx, have->params[i].type, 0) || tc_type_has_variable(ctx, have->params[i].type, 0));
    if (open) s->unknown = true;
    return NULL;
}

static bool declares(const AstDecl *d, StrView name) {
    if (d->kind == DECL_FUNC) return sv_eq(d->as.func_decl.name.name, name);
    if (d->kind == DECL_SUBSCRIPT) return sv_eq_cstr(name, "subscript");
    if (d->kind == DECL_INIT) return sv_eq_cstr(name, "init");
    if (d->kind != DECL_LET && d->kind != DECL_VAR) return false;
    for (uint32_t i = 0; i < d->as.var_decl.binding_count; ++i) {
        const AstPattern *p = d->as.var_decl.bindings[i].pattern;
        if (p && p->kind == PAT_IDENT && sv_eq(p->as.ident.name, name)) return true;
    }
    return false;
}

static TcType *source_witness(TcContext *ctx, Search *s, const TcMemberDef *want, const AstDecl *type, uint32_t file) {
    for (uint32_t i = 0; i < type->as.type_decl.member_count; ++i) {
        const AstDecl *d = type->as.type_decl.members[i];
        if (!d || !declares(d, want->name)) continue;
        TcMemberDef have = tc_image_read_source(ctx, s->tid, d, file, want->name, NULL);
        TcType *match = take_match(ctx, s, want, &have);
        if (match) return match;
    }
    return NULL;
}

/* The members that the language adds to an enum, before they are entered. */
static TcType *added_witness(TcContext *ctx, Search *s, const TcMemberDef *want) {
    const TcTypeDef *td = &ctx->typedefs[s->tid];
    if (td->kind != TC_NOM_ENUM || want->kind == TC_MEM_FUNC) return NULL;
    TcMemberDef have = {.name = want->name, .kind = TC_MEM_VAR};
    if (sv_eq_cstr(want->name, "rawValue") && td->raw_type) {
        have.type = td->raw_type;
    } else if (sv_eq_cstr(want->name, "allCases") && td->ast_decl && has_plain_cases(td->ast_decl, true)) {
        have.is_static = true;
        have.type = tc_mk_array(ctx, tc_build_owner_self_type(ctx, td, s->tid));
    } else {
        return NULL;
    }
    have.ret_type = have.type;
    return take_match(ctx, s, want, &have);
}

/* An alias can ask before the members of the program are entered: they are read here then. */
static TcType *own_member_witness(TcContext *ctx, Search *s, const TcMemberDef *want) {
    TcMemberDef req = *want;
    TcType *match = NULL;
    for (uint32_t i = 0; !match && i < ctx->typedefs[s->tid].member_count; ++i) {
        TcMemberDef have = ctx->typedefs[s->tid].members[i];
        if (have.ast_decl || tc_is_program_type(&ctx->typedefs[s->tid])) match = take_match(ctx, s, &req, &have);
    }
    SdkDeclId id = tc_image_id(ctx, s->tid);
    SdkIds ids = id != SDK_NONE ? sdk_members(ctx->opts.image, id, req.name) : (SdkIds){0};
    for (uint32_t i = 0; !match && i < ids.count; ++i) {
        const TcMemberDef *have = tc_image_sees_member(ctx, id, ids.ids[i]) ? tc_image_member(ctx, ids.ids[i]) : NULL;
        if (have) match = take_match(ctx, s, &req, have);
    }
    if (match || ctx->members_entered) return match;
    const AstDecl *d = ctx->typedefs[s->tid].ast_decl;
    if (d) match = source_witness(ctx, s, &req, d, ctx->typedefs[s->tid].file);
    for (const SourceExtension *e = facts(ctx)->extensions[s->tid]; !match && e; e = e->next)
        match = source_witness(ctx, s, &req, e->decl, e->file);
    return match ? match : added_witness(ctx, s, &req);
}

static TcImageRules *clause_rules(TcContext *ctx, const AstWhereClause *where, uint32_t owner);

/* What a member of an extension gives, if the rules of the extension hold with the type. */
static TcType *default_match(TcContext *ctx, Search *s, const TcMemberDef *want, const TcMemberDef *have,
                             const TcImageRules *rules) {
    struct TcImageFacts *f = facts(ctx);
    if (have->not_known) {
        s->unknown = s->unknown || (mentions(ctx, want, s->id) && have->is_static == want->is_static &&
                                    have->param_count == want->param_count);
        return NULL;
    }
    TcType *match = match_member(ctx, value_type_of(ctx, s), want, have, s->id);
    if (!match || f->assumed_count == 32u) return NULL;
    TcSubst sub = {.self_type = s->type};
    Assumed *a = &f->assumed[f->assumed_count++];
    *a = (Assumed){.type = s->type, .name = s->name};
    match = tc_subst(ctx, match, &sub, 0);
    a->value = match;
    TcImageAnswer holds = match->kind == TC_TY_ERROR ? TC_IMAGE_UNKNOWN : check_rules(ctx, rules, &sub, RULES_ASK);
    --f->assumed_count;
    if (holds == TC_IMAGE_UNKNOWN) s->unknown = true;
    return holds == TC_IMAGE_YES ? match : NULL;
}

static TcType *source_default(TcContext *ctx, Search *s, const TcMemberDef *want, uint32_t proto) {
    TcType *match = NULL;
    for (const SourceExtension *e = facts(ctx)->extensions[proto]; !match && !s->unknown && e; e = e->next) {
        const AstWhereClause *where = &e->decl->as.type_decl.where_clause;
        for (uint32_t i = 0; !match && !s->unknown && i < e->decl->as.type_decl.member_count; ++i) {
            const AstDecl *d = e->decl->as.type_decl.members[i];
            if (!d || !declares(d, want->name)) continue;
            const TcImageRules *rules = where->req_count ? clause_rules(ctx, where, proto) : NULL;
            const TcMemberDef have = tc_image_read_source(ctx, proto, d, e->file, want->name, rules);
            match = default_match(ctx, s, want, &have, rules);
        }
    }
    return match;
}

/* A member of an extension that the type gets, if the rules of the extension hold with it. The
 * most refined protocol comes first; when one there cannot be judged, no later one is taken. */
static TcType *default_member_witness(TcContext *ctx, Search *s, const TcMemberDef *want) {
    const ProtoSet *set = protocols_of(ctx, s->tid);
    for (uint32_t i = 0; i < set->count; ++i) {
        SdkDeclId id = tc_image_id(ctx, set->tids[i]);
        SdkIds ids = id != SDK_NONE ? sdk_members(ctx->opts.image, id, want->name) : (SdkIds){0};
        for (uint32_t k = 0; k < ids.count; ++k) {
            const TcMemberDef *have = tc_image_member(ctx, ids.ids[k]);
            if (!have || !have->is_protocol_default || !tc_image_sees_member(ctx, id, ids.ids[k])) continue;
            TcType *match = default_match(ctx, s, want, have, have->rules);
            if (match || s->unknown) return match;
        }
        TcType *match = source_default(ctx, s, want, set->tids[i]);
        if (match || s->unknown) return match;
    }
    return NULL;
}

/* Looks through the requirements that mention the associated type. */
static TcType *member_witness(TcContext *ctx, TcType *type, uint32_t tid, StrView name, bool defaults, bool *unknown) {
    const ProtoSet *set = protocols_of(ctx, tid);
    Search s = {.type = type, .tid = tid, .name = name};
    for (uint32_t i = 0; i < set->count; ++i) {
        TcAssociated *a = tc_image_associated(ctx, set->tids[i], name);
        if (!a) continue;
        s.proto = set->tids[i];
        s.id = a->type->as.gen_param.id;
        const TcMemberDef *want;
        for (uint32_t k = 0; requirement_at(ctx, s.proto, k, &want); ++k) {
            if (!want || (!want->ret_type && want->kind != TC_MEM_INIT)) continue;
            if (want->kind == TC_MEM_FUNC && lexer_is_operator_name(want->name)) continue;     /* measured: never read off one */
            TcType *found = defaults ? default_member_witness(ctx, &s, want) : own_member_witness(ctx, &s, want);
            if (found && !(defaults && found->kind == TC_TY_GEN_PARAM && found->as.gen_param.id == s.id)) return found;
            if (s.unknown) break;
        }
    }
    *unknown = *unknown || s.unknown;
    return NULL;
}

/* An iterator that only has next() throws what that throws: `next(isolation:)`, which says it, comes from the protocol. */
static TcType *plain_next_witness(TcContext *ctx, TcType *type, uint32_t tid, StrView name, bool *unknown) {
    const ProtoSet *set = protocols_of(ctx, tid);
    Search s = {.type = type, .tid = tid, .name = name};
    for (uint32_t i = 0; i < set->count; ++i) {
        TcAssociated *a = tc_is_asynchronous(ctx, set->tids[i]) ? tc_image_associated(ctx, set->tids[i], name) : NULL;
        if (!a) continue;
        s.proto = set->tids[i];
        s.id = a->type->as.gen_param.id;
        const TcMemberDef *want;
        for (uint32_t k = 0; requirement_at(ctx, s.proto, k, &want); ++k) {
            if (!want || want->param_count != 1 || !thrown_is(ctx, &s, want)) continue;
            TcMemberDef plain = *want;
            plain.param_count = 0;
            TcType *found = own_member_witness(ctx, &s, &plain);
            if (found) return found;
        }
    }
    *unknown = *unknown || s.unknown;
    return NULL;
}

/* Self.Element == Self.Iterator.Element */
static TcType *equal_witness(TcContext *ctx, TcType *type, uint32_t tid, const ProtoSet *set, StrView name) {
    for (uint32_t i = 0; i < set->count; ++i) {
        const ProtoRules *rules = protocol_rules(ctx, set->tids[i]);
        for (uint32_t r = 0; r < rules->count; ++r) {
            const ProtoRule *q = &rules->items[r];
            if (q->kind != SDK_REQ_SAME_TYPE) continue;
            const Path *to = NULL;
            if (same_names(q->subject.names, q->subject.count, &name, 1)) to = &q->same;
            else if (same_names(q->same.names, q->same.count, &name, 1)) to = &q->subject;
            if (!to) continue;
            if (ctx->typedefs[tid].conditional) {
                const AstWhereClause *where = tc_image_stated_where(ctx, tid, set->tids[i]);
                if (where) {
                    const TcImageAnswer applies = clause_holds(ctx, where, type, tid);
                    if (applies == TC_IMAGE_UNKNOWN) return tc_mk_error(ctx);
                    if (applies == TC_IMAGE_NO) continue;
                }
            }
            /* In Self == Item the empty subject path denotes the conforming type. */
            if (!to->count && to == &q->same) return in_protocol(ctx, set->tids[i], q->other, type);
            TcType *at = type;
            struct TcImageFacts *f = facts(ctx);
            const bool saved_hit = f->assumed_hit;
            f->assumed_hit = false;
            for (uint32_t k = 0; at && at->kind != TC_TY_ERROR && k < to->count; ++k) at = tc_image_project(ctx, at, to->names[k]);
            const bool hit = f->assumed_hit;
            f->assumed_hit = saved_hit;
            if (hit) continue;
            if (at && at->kind != TC_TY_ERROR) return at;
        }
    }
    return NULL;
}

static TcType *default_witness(TcContext *ctx, TcType *type, const ProtoSet *set, StrView name) {
    struct TcImageFacts *f = facts(ctx);
    for (uint32_t i = 0; i < set->count; ++i) {
        const uint32_t proto = set->tids[i];
        for (const SourceExtension *e = f->extensions[proto]; e; e = e->next) {
            const AstWhereClause *where = &e->decl->as.type_decl.where_clause;
            for (uint32_t m = 0; m < e->decl->as.type_decl.member_count; ++m) {
                const AstDecl *d = e->decl->as.type_decl.members[m];
                if (!d || d->kind != DECL_TYPEALIAS || d->as.alias_decl.generics.param_count ||
                    !d->as.alias_decl.aliased_type || !sv_eq(d->as.alias_decl.name.name, name)) continue;
                if (where->req_count) {
                    const TcImageRules *rules = clause_rules(ctx, where, proto);
                    TcSubst sub = {.self_type = type};
                    if (check_rules(ctx, rules, &sub, RULES_ASK) != TC_IMAGE_YES) continue;
                }
                TcType *target = in_protocol(ctx, proto, d->as.alias_decl.aliased_type, type);
                if (target && target->kind != TC_TY_ERROR) return target;
            }
        }
        SdkDeclId id;
        const AstDecl *d = member_type(ctx, proto, name, DECL_ASSOCIATEDTYPE, &id);
        if (d && d->as.alias_decl.aliased_type) return in_protocol(ctx, proto, d->as.alias_decl.aliased_type, type);
    }
    return NULL;
}

static bool has_param(TcContext *ctx, TcType *t, unsigned depth) {
    t = t ? tc_resolve(ctx, t) : NULL;
    if (!t || depth > 24u) return t != NULL;
    switch (t->kind) {
        case TC_TY_GEN_PARAM: return true;
        case TC_TY_OPTIONAL: case TC_TY_ARRAY: case TC_TY_SET: case TC_TY_METATYPE:
            return has_param(ctx, t->as.inner, depth + 1u);
        case TC_TY_DICT: return has_param(ctx, t->as.dict.key, depth + 1u) || has_param(ctx, t->as.dict.val, depth + 1u);
        case TC_TY_TUPLE:
            for (uint32_t i = 0; i < t->as.tuple.count; ++i)
                if (has_param(ctx, t->as.tuple.elems[i].type, depth + 1u)) return true;
            return false;
        case TC_TY_FUNC:
            for (uint32_t i = 0; i < t->as.func.param_count; ++i)
                if (has_param(ctx, t->as.func.params[i].type, depth + 1u)) return true;
            return has_param(ctx, t->as.func.ret, depth + 1u);
        case TC_TY_NOMINAL:
            for (uint32_t i = 0; i < t->as.nominal.type_arg_count; ++i)
                if (has_param(ctx, t->as.nominal.type_args[i], depth + 1u)) return true;
            return false;
        default: return false;
    }
}

static TcType *stated_member(TcContext *ctx, TcType *type, StrView name);

/* What `struct S: P<Int>` says of a member that P lists, in the clause of `place`. It counts where the conformance to the
 * protocol that declares the member belongs to that clause. An error: two answers, or none that is known. */
static TcType *clause_argument(TcContext *ctx, uint32_t tid, const AstDecl *place, uint32_t file, StrView name) {
    TcType *found = NULL;
    const bool extension = place->kind == DECL_EXTENSION;
    for (uint32_t i = 0; i < place->as.type_decl.inherit_count; ++i) {
        const AstType *at = place->as.type_decl.inherits[i];
        while (at && at->kind == TYPE_ATTRIBUTED) at = at->as.attributed.inner;
        if (!at || (at->kind != TYPE_NAMED && at->kind != TYPE_COMPOSITION)) continue;
        if (at->kind == TYPE_NAMED) {
            const uint32_t def = tc_image_named_def(ctx, at->as.named.name.name);
            if (def != TC_NO_INDEX && ctx->typedefs[def].kind != TC_NOM_PROTOCOL && !ctx->typedefs[def].part_count) continue;
            const uint32_t written = tc_find_typedef_idx(ctx, at->as.named.name.name);
            if (!at->as.named.generic_arg_count && written == def) continue;
        }
        TcType *type = tc_unwrap_alias(ctx, tc_resolve(ctx, tc_clause_type(ctx, tid, at, file, extension)));
        const uint32_t parts = type->kind == TC_TY_NOMINAL ? ctx->typedefs[type->as.nominal.type_def_idx].part_count : 0;
        for (uint32_t k = 0; k < (parts ? parts : 1u); ++k) {
            TcType *part = parts ? ctx->typedefs[type->as.nominal.type_def_idx].parts[k] : type;
            TcType *said = part->kind == TC_TY_NOMINAL ? stated_member(ctx, part, name) : NULL;
            if (!said) continue;
            ProtoSet here = {0};
            const uint32_t root = declaring_protocol(ctx, protocols_of(ctx, part->as.nominal.type_def_idx), name);
            find_beside(ctx, tid, place, &here);
            if (!has_def(here.tids, here.count, root)) continue;
            if (found && !tc_type_same(ctx, found, said)) return tc_mk_error(ctx);
            found = said;
        }
    }
    return found;
}

static TcType *argument_witness(TcContext *ctx, uint32_t tid, StrView name) {
    const AstDecl *d = ctx->typedefs[tid].ast_decl;
    TcType *found = d && d->kind != DECL_TYPEALIAS ? clause_argument(ctx, tid, d, ctx->typedefs[tid].file, name) : NULL;
    for (const SourceExtension *e = facts(ctx)->extensions[tid]; e; e = e->next) {
        TcType *said = clause_argument(ctx, tid, e->decl, e->file, name);
        if (said && found && !tc_type_same(ctx, found, said)) return tc_mk_error(ctx);
        if (said) found = said;
    }
    return found;
}

static TcType *inferred_witness(TcContext *ctx, TcType *type, uint32_t tid, StrView name, TcType *parameter) {
    const ProtoSet *set = protocols_of(ctx, tid);
    bool unknown = set->unknown;
    if (declaring_protocol(ctx, set, name) == TC_NO_INDEX) {
        TcType *alias = protocol_alias(ctx, set, name, type);
        return alias || !unknown ? alias : tc_mk_error(ctx);
    }
    TcType *found = argument_witness(ctx, tid, name);
    if (!found) found = member_witness(ctx, type, tid, name, false, &unknown);
    if (found) {
        TcSubst sub;
        arguments_subst(ctx, &sub, type, tid);
        return tc_subst(ctx, found, &sub, 0);
    }
    if (!unknown) found = plain_next_witness(ctx, type, tid, name, &unknown);
    if (found) {
        TcSubst sub;
        arguments_subst(ctx, &sub, type, tid);
        return tc_subst(ctx, found, &sub, 0);
    }
    if (unknown) return tc_mk_error(ctx);
    found = equal_witness(ctx, type, tid, set, name);
    if (!found) found = member_witness(ctx, type, tid, name, true, &unknown);
    if (!found && unknown) return tc_mk_error(ctx);
    if (!found) found = parameter;
    if (!found && !facts(ctx)->no_default_witness) found = default_witness(ctx, type, set, name);
    /* A member of a protocol that is left in the result is one that was not found. */
    if (found && has_param(ctx, found, 0) && !has_param(ctx, type, 0)) return tc_mk_error(ctx);
    return found || !unknown ? found : tc_mk_error(ctx);
}

static TcType *concrete_member(TcContext *ctx, TcType *type, StrView name) {
    struct TcImageFacts *f = facts(ctx);
    for (uint32_t i = f->assumed_count; i; --i)
        if (f->assumed[i - 1u].type == type && sv_eq(f->assumed[i - 1u].name, name)) {
            if (!f->assumed[i - 1u].value) f->assumed_hit = true;
            return f->assumed[i - 1u].value;
        }
    uint32_t tid = tc_get_type_def_for_type(ctx, type);
    if (tid >= ctx->typedef_count) return NULL;
    TcType *parameter = NULL;
    TcType *found = stated_witness(ctx, type, tid, name, &parameter);
    if (found) return found;
    if (f->assumed_count == 32u) return tc_mk_error(ctx);
    f->assumed[f->assumed_count++] = (Assumed){.type = type, .name = name};
    /* An inherited conformance keeps the witness selected on the superclass,
     * even when that witness was inferred from Self. */
    TcType *super = tc_image_superclass(ctx, type, tid);
    if (super && super->kind == TC_TY_NOMINAL && super->as.nominal.type_def_idx < ctx->typedef_count &&
        declaring_protocol(ctx, protocols_of(ctx, super->as.nominal.type_def_idx), name) != TC_NO_INDEX)
        found = tc_image_project(ctx, super, name);
    if (!found) found = inferred_witness(ctx, type, tid, name, parameter);
    --f->assumed_count;
    if (found) return found;
    return super ? tc_image_project(ctx, super, name) : NULL;
}

/* Whether a part of the type is a parameter, or not known. */
bool tc_names_a_param(TcContext *ctx, TcType *type) {
    if (!type) return false;
    type = tc_unwrap_alias(ctx, tc_resolve(ctx, type));
    switch (type->kind) {
        case TC_TY_GEN_PARAM: case TC_TY_ERROR: case TC_TY_VAR: return true;
        case TC_TY_OPTIONAL: case TC_TY_ARRAY: case TC_TY_SET: case TC_TY_METATYPE: return tc_names_a_param(ctx, type->as.inner);
        case TC_TY_PRIM: case TC_TY_ANY: return false;
        case TC_TY_NOMINAL:
            for (uint32_t i = 0; i < type->as.nominal.type_arg_count; ++i)
                if (tc_names_a_param(ctx, type->as.nominal.type_args[i])) return true;
            return false;
        default: return true;
    }
}

/* `any P<Int>` and `some P<Int>` fix the members that P lists after its name. */
static TcType *stated_member(TcContext *ctx, TcType *type, StrView name) {
    if (type->kind != TC_TY_NOMINAL) return NULL;
    uint32_t tid = type->as.nominal.type_def_idx;
    for (uint32_t i = 0; i < type->as.nominal.type_arg_count; ++i)
        if (sv_eq(tc_image_primary(ctx, tid, i), name)) return type->as.nominal.type_args[i];
    TcType *found = NULL;
    for (uint32_t i = 0; i < ctx->typedefs[tid].part_count && !found; ++i) found = stated_member(ctx, ctx->typedefs[tid].parts[i], name);
    return found;
}

static TcType *type_with_bound(TcContext *ctx, uint32_t bound) {
    if (bound == TC_NO_INDEX) return tc_mk_any(ctx);
    return tc_mk_nominal(ctx, ctx->typedefs[bound].module, ctx->typedefs[bound].name, NULL, 0, bound);
}

/* (some P).A is a hidden type as well, one for each `some P` and name. */
static TcType *hidden_member(TcContext *ctx, TcType *base, StrView name, uint32_t bound) {
    struct TcImageFacts *f = facts(ctx);
    for (struct HiddenMember *h = f->hidden; h; h = h->next)
        if (tc_same_hidden(ctx, h->of, base->opaque) && sv_eq(h->name, name)) return h->type;
    TcOpaque *opaque = ARENA_ALLOC(&ctx->arena, TcOpaque);
    *opaque = (TcOpaque){.base = base, .member = name};
    struct HiddenMember *h = ARENA_ALLOC(&ctx->arena, struct HiddenMember);
    *h = (struct HiddenMember){base->opaque, name, tc_own(ctx, type_with_bound(ctx, bound)), f->hidden};
    h->type->opaque = opaque;
    tc_note_shape(ctx, h->type);
    f->hidden = h;
    return h->type;
}

/* The names from a hidden type down to one of its members; returns the type at the start. */
static TcType *hidden_root(TcType *type, Path *path) {
    if (!type->opaque || !type->opaque->base) return type;
    TcType *root = hidden_root((TcType *)(uintptr_t)type->opaque->base, path);
    return push_name(path, type->opaque->member) ? root : NULL;
}

/* Whether the type is the same in every type that conforms, so that it names neither Self nor a member of it. */
static bool is_settled(TcContext *ctx, TcType *type) {
    if (!type || type->kind == TC_TY_GEN_PARAM || type->kind == TC_TY_ERROR || tc_names_a_param(ctx, type)) return false;
    TcSubst other = {.self_type = tc_mk_int(ctx)};
    return tc_subst(ctx, type, &other, 0) == type;
}

/* The type of names[0].names[1]... of the type inside of `box` where it is the same for every value
 * of the box, as with any P<Int>, or `A == Int` in P. NULL if the box does not say. */
TcType *tc_image_fixed_member(TcContext *ctx, TcType *box, const StrView *names, uint32_t count) {
    if (box->kind != TC_TY_NOMINAL || !count) return NULL;
    TcType *type = stated_member(ctx, box, names[0]);
    Path path = {.root = tc_image_self(ctx, box->as.nominal.type_def_idx)}, same;
    if (type ? false : !push_name(&path, names[0])) return NULL;
    for (uint32_t i = 0; i < count; ++i) {
        if (i && type) {
            if (!(type = tc_image_project(ctx, type, names[i]))) return NULL;
            continue;
        }
        if (type || (i && !push_name(&path, names[i]))) continue;
        TcType *settled = settle_path(ctx, &path);
        if (is_settled(ctx, settled)) type = settled;
        /* S.Element == Element, and the box states Element. */
        else if (settled && settled->kind == TC_TY_GEN_PARAM && path_of(ctx, settled, &same) && same.count)
            type = same.count == 1u ? stated_member(ctx, box, same.names[0]) : NULL;
    }
    return type;
}

/* `any Q<Int>` where the member at the end of the path is a Q and P says that the members which Q lists
 * after its name are known types, else `any Q`. */
static TcType *member_box(TcContext *ctx, TcType *root, const Path *path, uint32_t bound) {
    TcType *box = type_with_bound(ctx, bound), *args[TC_MAX_PRIMARY];
    uint32_t count = 0;
    if (bound == TC_NO_INDEX || ctx->typedefs[bound].part_count) return box;
    for (StrView name; count < TC_MAX_PRIMARY && (name = tc_image_primary(ctx, bound, count)).len; ++count) {
        Path longer = *path;
        if (!push_name(&longer, name)) return box;
        if (!(args[count] = tc_image_fixed_member(ctx, root, longer.names, longer.count))) return box;
    }
    return count ? tc_mk_nominal(ctx, box->as.nominal.module, box->as.nominal.name, args, count, bound) : box;
}

/* A member type of the type behind `any P` or `some P`, as far as P describes it. For `any P` it is
 * what holds any such type: `any Q` with A: Q. An error stands for one that is not known. */
static TcType *member_behind(TcContext *ctx, TcType *type, StrView name) {
    Path path = {0};
    TcType *root = hidden_root(type, &path);
    if (!root || root->kind != TC_TY_NOMINAL || !push_name(&path, name)) return tc_mk_error(ctx);
    path.root = tc_image_self(ctx, root->as.nominal.type_def_idx);
    TcType *settled = settle_path(ctx, &path);
    if (!settled) return tc_mk_error(ctx);
    if (is_settled(ctx, settled)) return settled; /* `where A == Int` */
    if (settled->kind != TC_TY_GEN_PARAM) { /* `where A == [B]` */
        TcSubst inside = {.self_type = root};
        return tc_can_box_again(ctx, settled, root) ? tc_subst(ctx, settled, &inside, 0) : tc_mk_error(ctx);
    }
    TcType *at = root;
    for (uint32_t i = 0; i < path.count; ++i) {
        bool behind = at->opaque || (at->kind == TC_TY_NOMINAL && ctx->typedefs[at->as.nominal.type_def_idx].kind == TC_NOM_PROTOCOL);
        TcType *stated = behind ? stated_member(ctx, at, path.names[i]) : tc_image_project(ctx, at, path.names[i]);
        if (!behind && !stated) return tc_mk_error(ctx);
        if (!stated) {
            ProtoSet set = {0};
            path_protocols(ctx, &path, i + 1u, &set);
            if (set.unknown) return tc_mk_error(ctx);
            uint32_t bound = composed_bound(ctx, type_of_path(ctx, &path, i + 1u), &set);
            Path here = path;
            here.count = i + 1u;
            stated = at->opaque ? hidden_member(ctx, at, path.names[i], bound) : member_box(ctx, root, &here, bound);
        }
        at = tc_unwrap_alias(ctx, tc_resolve(ctx, stated));
        if (at->kind == TC_TY_ERROR) return at;
    }
    return at;
}

static TcType *boxed_member(TcContext *ctx, TcType *type, StrView name) {
    TcType *stated = stated_member(ctx, type, name);
    if (stated) return stated;
    if (!declares_member_type(ctx, type->as.nominal.type_def_idx, name)) return NULL;
    return member_behind(ctx, type, name);
}

/* What a member type of the type inside of `any P` is in the box. */
TcType *tc_image_boxed_member(TcContext *ctx, TcType *type, StrView name) {
    TcType *stated = stated_member(ctx, type, name);
    return stated ? stated : member_behind(ctx, type, name);
}

TcType *tc_image_project(TcContext *ctx, TcType *base, StrView name) {
    if (!base) return NULL;
    struct TcImageFacts *f = facts(ctx);
    base = tc_unwrap_alias(ctx, tc_resolve(ctx, base));
    if (base->kind == TC_TY_METATYPE) base = tc_unwrap_alias(ctx, tc_resolve(ctx, base->as.inner));
    if (base->kind == TC_TY_GEN_PARAM) base = tc_apply_body_eqs(ctx, base);
    if (base->kind == TC_TY_ERROR) return base;
    if (base->kind == TC_TY_VAR || base->kind == TC_TY_ANY) return NULL;
    if (f->depth >= 48u) return tc_mk_error(ctx);
    ++f->depth;
    TcType *found;
    if (base->kind == TC_TY_GEN_PARAM || is_self_of_protocol(ctx, base)) found = member_of_path(ctx, base, name);
    else if (base->kind == TC_TY_NOMINAL && base->as.nominal.type_def_idx < ctx->typedef_count &&
             ctx->typedefs[base->as.nominal.type_def_idx].kind == TC_NOM_PROTOCOL) found = boxed_member(ctx, base, name);
    else found = concrete_member(ctx, base, name);
    --f->depth;
    return found;
}

TcType *tc_image_project_args(TcContext *ctx, TcType *base, StrView name, TcType *const *args, uint32_t arg_count) {
    if (!base || !arg_count) return tc_image_project(ctx, base, name);
    struct TcImageFacts *f = facts(ctx);
    base = tc_unwrap_alias(ctx, tc_resolve(ctx, base));
    if (base->kind == TC_TY_METATYPE) base = tc_unwrap_alias(ctx, tc_resolve(ctx, base->as.inner));
    if (base->kind == TC_TY_GEN_PARAM) base = tc_apply_body_eqs(ctx, base);
    if (base->kind == TC_TY_ERROR || base->kind == TC_TY_VAR || base->kind == TC_TY_ANY || f->depth >= 48u) return NULL;
    if (base->kind != TC_TY_GEN_PARAM && !is_self_of_protocol(ctx, base) && base->kind != TC_TY_NOMINAL) return NULL;
    ProtoSet set = {0};
    if (base->kind == TC_TY_GEN_PARAM || is_self_of_protocol(ctx, base)) {
        Path path;
        if (!path_of(ctx, base, &path)) return NULL;
        path_protocols(ctx, &path, path.count, &set);
    } else {
        uint32_t tid = base->as.nominal.type_def_idx;
        if (tid >= ctx->typedef_count) return NULL;
        set = *protocols_of(ctx, tid);
    }
    const uint32_t nh = sv_hash(name);
    for (uint32_t i = 0; i < set.count; ++i) {
        SdkDeclId id;
        const AstDecl *d = member_type_h(ctx, set.tids[i], name, nh, DECL_TYPEALIAS, &id);
        uint32_t dfile = set.tids[i] < ctx->typedef_count && ctx->typedefs[set.tids[i]].ast_decl
                             ? ctx->typedefs[set.tids[i]].file : UINT32_MAX;
        if (!d || d->as.alias_decl.generics.param_count != arg_count) {
            d = NULL;
            for (uint32_t k = 0; k < ctx->typedef_count; ++k) {
                const TcTypeDef *td = &ctx->typedefs[k];
                if (td->parent == set.tids[i] + 1u && td->kind == TC_NOM_TYPEALIAS && td->ast_decl &&
                    td->ast_decl->as.alias_decl.generics.param_count == arg_count &&
                    sv_eq(td->ast_decl->as.alias_decl.name.name, name)) {
                    d = td->ast_decl;
                    dfile = td->file;
                    break;
                }
            }
        }
        if (!d || !d->as.alias_decl.aliased_type || f->in_proto_count >= 32u) continue;
        uint32_t proto = set.tids[i];
        f->in_proto_active[f->in_proto_count].proto = proto;
        f->in_proto_active[f->in_proto_count].at = d->as.alias_decl.aliased_type;
        ++f->in_proto_count;
        ++f->depth;
        TcAside aside;
        tc_step_aside(ctx, &aside);
        ctx->cur_self_type = tc_image_self(ctx, proto);
        ctx->cur_owner_idx = proto;
        ctx->cur_file = dfile != UINT32_MAX ? dfile : aside.file;
        uint32_t gn = 0;
        TcGenParamInfo *gps = tc_collect_gen_params(ctx, &d->as.alias_decl.generics, &gn);
        (void)tc_push_gen_params(ctx, gps, gn);
        TcType *type = tc_resolve_ast_type(ctx, d->as.alias_decl.aliased_type);
        tc_step_back(ctx, &aside);
        --f->depth;
        --f->in_proto_count;
        if (!type || gn != arg_count) return NULL;
        TcSubst sub = {.self_type = base};
        for (uint32_t j = 0; j < gn && j < TC_MAX_SUBSTITUTIONS; ++j) {
            sub.pairs[sub.count++] = (TcSubstPair){.gen_id = gps[j].id, .replacement = args[j]};
        }
        return tc_subst(ctx, type, &sub, 0);
    }
    return NULL;
}

/* ---- Rules of a use ---- */

static void add_image_rule(TcImageRules *rules, TcImageRule rule) {
    if (!rule.subject || rule.subject->kind == TC_TY_ERROR || (rule.other && rule.other->kind == TC_TY_ERROR) ||
        (rule.kind == SDK_REQ_CONFORMS && rule.def == TC_NO_INDEX)) rules->unknown = true;
    rules->items[rules->count++] = rule;
}

/* The image calls the `some P` of the parameters "$0", "$1", ... in the order of their places. */
static const TcGenParamInfo *named_like_image(TcContext *ctx, const TcGenParamInfo *own, uint32_t count) {
    TcGenParamInfo *named = NULL;
    for (uint32_t i = 0, k = 0; i < count; ++i) {
        if (!own[i].written) continue;
        if (!named) {
            named = ARENA_ALLOC_N(&ctx->arena, TcGenParamInfo, count);
            memcpy(named, own, count * sizeof(*named));
        }
        named[i].name = sv_from_cstr(tc_arena_printf(&ctx->arena, "$%u", k++));
    }
    return named ? named : own;
}

static const TcImageRules *condition(TcContext *ctx, SdkDeclId extension, uint32_t owner);

/* Whether a declaration demands nothing itself. The parameters of a function can be there, but
 * without bounds. */
static bool demands_nothing(const AstDecl *d) {
    const AstGenericClause *gens;
    const AstWhereClause *where;
    switch (d->kind) {
        case DECL_VAR: case DECL_LET: return true;
        case DECL_FUNC: case DECL_INIT: case DECL_SUBSCRIPT:
            gens = &d->as.func_decl.generics;
            where = &d->as.func_decl.where_clause;
            break;
        case DECL_STRUCT: case DECL_ENUM: case DECL_CLASS:
            gens = &d->as.type_decl.generics;
            where = &d->as.type_decl.where_clause;
            if (gens->param_count) return false;
            break;
        default: return false;
    }
    for (uint32_t i = 0; i < gens->param_count; ++i)
        if (gens->params[i].constraint || gens->params[i].is_pack || gens->params[i].is_suppressed) return false;
    return !where->req_count;
}

/* An extension without a where clause adds nothing, unless it is written for an alias that does. */
static bool adds_nothing(TcContext *ctx, const AstDecl *extension) {
    SdkDecl d;
    const AstType *of = extension->as.type_decl.ext_type;
    return !extension->as.type_decl.where_clause.req_count && of &&
           sdk_decl(ctx->opts.image, sdk_type_decl(ctx->opts.image, of), &d) && d.kind != DECL_TYPEALIAS;
}

/* The rules of a declaration that the image could not read. One that demands nothing itself has
 * those of the type around it and of the extension it stands in. NULL for any other. */
static const TcImageRules *rules_around(TcContext *ctx, const SdkDecl *d, SdkDeclId id) {
    const AstDecl *tree = sdk_ast(ctx->opts.image, id), *around = sdk_ast(ctx->opts.image, d->parent);
    uint32_t outer = d->nominal != SDK_NONE ? tc_image_typedef(ctx, d->nominal) : TC_NO_INDEX;
    if (!tree || !around || outer == TC_NO_INDEX || around->kind == DECL_PROTOCOL || !demands_nothing(tree)) return NULL;
    static const TcImageRules none = {0};
    const TcImageRules *added = around->kind != DECL_EXTENSION || adds_nothing(ctx, around) ? &none : condition(ctx, d->parent, outer);
    bool protocol = ctx->typedefs[outer].kind == TC_NOM_PROTOCOL;
    const TcImageRules *of_type = protocol ? NULL : tc_image_rules(ctx, d->nominal, outer, NULL, 0);
    if (added->unknown || (of_type && of_type->unknown) || (protocol && !added->count)) return NULL;
    TcImageRules *rules = ARENA_ALLOC(&ctx->arena, TcImageRules);
    uint32_t count = of_type ? of_type->count : 0;
    rules->items = ARENA_ALLOC_N(&ctx->arena, TcImageRule, count + added->count + 1u);
    for (uint32_t i = 0; i < count; ++i) add_image_rule(rules, of_type->items[i]);
    for (uint32_t i = 0; i < added->count; ++i) add_image_rule(rules, added->items[i]);
    return rules;
}

const TcImageRules *tc_image_rules(TcContext *ctx, SdkDeclId id, uint32_t owner, const TcGenParamInfo *own, uint32_t own_count) {
    SdkGenerics g;
    SdkDecl d;
    if (!sdk_decl(ctx->opts.image, id, &d)) return NULL;
    /* What a protocol gives needs the conformance to it, which can have conditions. */
    bool member = owner != TC_NO_INDEX && ctx->typedefs[owner].kind == TC_NOM_PROTOCOL;
    bool known = sdk_generics(ctx->opts.image, id, &g);
    /* A header has no where clauses: a method in it demands what the type around it does. */
    bool unread = !known && (d.flags & SDK_DECL_GENERICS_UNKNOWN) && !((d.flags & SDK_DECL_FROM_CLANG) && d.kind == DECL_FUNC);
    if (!known && !member && !unread) return NULL;
    if (unread && owner != TC_NO_INDEX && d.parent != SDK_NONE) {
        const TcImageRules *outer = rules_around(ctx, &d, id);
        if (outer) return outer;
    }
    TcImageRules *rules = ARENA_ALLOC(&ctx->arena, TcImageRules);
    rules->unknown = unread;
    if (!known) g.requirement_count = 0;
    rules->items = ARENA_ALLOC_N(&ctx->arena, TcImageRule, g.requirement_count + 1u);
    if (member)
        add_image_rule(rules, (TcImageRule){.kind = SDK_REQ_CONFORMS, .subject = tc_image_self(ctx, owner), .def = owner});
    TcAside aside;
    tc_step_aside(ctx, &aside);
    enter_owner(ctx, owner, named_like_image(ctx, own, own_count), own_count);
    /* `Index: Strideable, Index.Stride == Int`: a rule can name what an earlier one gives. */
    const TcImageRules *around = ctx->body_rules;
    ctx->body_rules = rules;
    for (uint32_t i = 0; i < g.requirement_count; ++i) {
        const SdkRequirement *q = &g.requirements[i];
        TcImageRule r = {.kind = q->kind, .subject = tc_resolve_ast_type(ctx, q->subject), .def = TC_NO_INDEX};
        if (q->other) r.other = tc_resolve_ast_type(ctx, q->other);
        if (q->decl != SDK_NONE) r.def = tc_image_typedef(ctx, q->decl);
        add_image_rule(rules, r);
    }
    ctx->body_rules = around;
    tc_step_back(ctx, &aside);
    return rules;
}

static uint32_t count_bound_rules(TcContext *ctx, const AstType *bounds) {
    const AstType *parts[16];
    uint32_t n = tc_bound_parts(ctx, bounds, parts, 0, 16u);
    uint32_t extra = 0;
    for (uint32_t k = 0; k < n; ++k)
        if (parts[k]->kind == TYPE_NAMED) extra += parts[k]->as.named.generic_arg_count;
    return 2u + n + extra;
}

static uint32_t count_parts(TcContext *ctx, const AstWhereClause *where) {
    uint32_t n = 1;
    for (uint32_t i = 0; i < where->req_count; ++i) n += count_bound_rules(ctx, where->reqs[i].rhs);
    return n;
}

/* Whether `~name` is written in a bound. */
static bool suppresses(const AstType *at, const char *name) {
    if (at && at->kind == TYPE_COMPOSITION) {
        for (uint32_t i = 0; i < at->as.comp.type_count; ++i)
            if (suppresses(at->as.comp.types[i], name)) return true;
        return false;
    }
    const AstType *inner = at && at->kind == TYPE_SUPPRESSED ? at->as.unary.inner : NULL;
    return inner && inner->kind == TYPE_NAMED && sv_eq_cstr(inner->as.named.name.name, name);
}

static void add_bound_rules(TcContext *ctx, TcImageRules *rules, TcType *subject, const AstType *bounds) {
    const AstType *parts[16];
    uint32_t n = tc_bound_parts(ctx, bounds, parts, 0, 16u);
    if (n == 16u) rules->unknown = true;
    if (suppresses(bounds, "Copyable"))
        add_image_rule(rules, (TcImageRule){.kind = SDK_REQ_NOT_COPYABLE, .subject = subject, .def = TC_NO_INDEX});
    if (suppresses(bounds, "Escapable"))
        add_image_rule(rules, (TcImageRule){.kind = SDK_REQ_NOT_ESCAPABLE, .subject = subject, .def = TC_NO_INDEX});
    for (uint32_t k = 0; k < n; ++k) {
        TcType *bound = tc_resolve_ast_type(ctx, parts[k]);
        TcImageRule r = {.kind = SDK_REQ_CONFORMS, .subject = subject, .def = TC_NO_INDEX};
        if (bound->kind == TC_TY_ANY) r.kind = SDK_REQ_CLASS_BOUND;
        else if (bound->kind == TC_TY_NOMINAL) r.def = bound->as.nominal.type_def_idx;
        if (r.def != TC_NO_INDEX && ctx->typedefs[r.def].kind != TC_NOM_PROTOCOL) {
            r.kind = SDK_REQ_SUPERCLASS;
            r.other = bound;
        }
        add_image_rule(rules, r);
        if (bound->kind == TC_TY_NOMINAL && bound->as.nominal.type_arg_count && r.kind == SDK_REQ_CONFORMS) {
            StrView names[TC_MAX_PRIMARY];
            uint32_t primary = r.def != TC_NO_INDEX
                ? tc_protocol_primary(ctx, r.def, bound->as.nominal.type_arg_count, names) : 0;
            if (primary != bound->as.nominal.type_arg_count) {
                rules->unknown = true;
                continue;
            }
            for (uint32_t p = 0; p < primary; ++p) {
                TcType *member = tc_image_project(ctx, subject, names[p]);
                TcType *fixed = bound->as.nominal.type_args[p];
                if (!member || member->kind == TC_TY_ERROR || !fixed || fixed->kind == TC_TY_ERROR || tc_is_pack(fixed)) {
                    rules->unknown = true;
                    continue;
                }
                add_image_rule(rules, (TcImageRule){.kind = SDK_REQ_SAME_TYPE, .subject = member,
                                                      .other = fixed, .def = TC_NO_INDEX});
            }
        }
    }
}

static void add_clause_rules(TcContext *ctx, TcImageRules *rules, const AstWhereClause *where) {
    /* Register bare parameter conformances first so associated types in
     * same-type requirements resolve against them regardless of order. */
    for (uint32_t i = 0; i < where->req_count; ++i) {
        const AstGenericReq *q = &where->reqs[i];
        if (q->kind != REQ_CONFORM || !q->lhs || q->lhs->kind != TYPE_NAMED || q->lhs->as.named.base) continue;
        add_bound_rules(ctx, rules, tc_repeated(tc_resolve_ast_type(ctx, q->lhs)), q->rhs);
    }
    for (uint32_t i = 0; i < where->req_count; ++i) {
        const AstGenericReq *q = &where->reqs[i];
        if (q->kind == REQ_SAME_TYPE) {
            TcType *subject = tc_repeated(tc_resolve_ast_type(ctx, q->lhs));
            add_image_rule(rules, (TcImageRule){.kind = SDK_REQ_SAME_TYPE, .subject = subject,
                                                  .other = tc_resolve_ast_type(ctx, q->rhs), .def = TC_NO_INDEX});
            continue;
        }
        if (q->lhs && q->lhs->kind == TYPE_NAMED && !q->lhs->as.named.base) continue;
        add_bound_rules(ctx, rules, tc_repeated(tc_resolve_ast_type(ctx, q->lhs)), q->rhs);
    }
}

/* The bounds and equalities of a where clause, in the parameters of `owner`. */
static TcImageRules *clause_rules(TcContext *ctx, const AstWhereClause *where, uint32_t owner) {
    const AstWhereClause *outer_clauses[16];
    uint32_t outer_n = 0;
    if (owner != TC_NO_INDEX && ctx->typedefs[owner].outer_gens) {
        uint32_t t = owner;
        for (unsigned guard = 0; t < ctx->typedef_count && guard < 16u; ++guard) {
            if (ctx->typedefs[t].where_around && ctx->typedefs[t].where_around != where && outer_n < 16u)
                outer_clauses[outer_n++] = ctx->typedefs[t].where_around;
            if (!ctx->typedefs[t].outer_gens) break;
            uint32_t next = ctx->typedefs[t].parent ? ctx->typedefs[t].parent : ctx->typedefs[t].lexical;
            if (!next) break;
            t = next - 1u;
            const AstDecl *od = ctx->typedefs[t].ast_decl;
            if (od && od->kind != DECL_TYPEALIAS && od->as.type_decl.where_clause.req_count &&
                &od->as.type_decl.where_clause != where && outer_n < 16u)
                outer_clauses[outer_n++] = &od->as.type_decl.where_clause;
        }
    }
    TcImageRules *rules = ARENA_ALLOC(&ctx->arena, TcImageRules);
    uint32_t room = count_parts(ctx, where) + 1u;
    for (uint32_t i = 0; i < outer_n; ++i) room += count_parts(ctx, outer_clauses[i]);
    rules->items = ARENA_ALLOC_N(&ctx->arena, TcImageRule, room);
    if (ctx->typedefs[owner].kind == TC_NOM_PROTOCOL)
        add_image_rule(rules, (TcImageRule){.kind = SDK_REQ_CONFORMS, .subject = tc_image_self(ctx, owner), .def = owner});
    TcAside aside;
    tc_step_aside(ctx, &aside);
    enter_owner(ctx, owner, NULL, 0);
    ctx->cur_file = tc_is_imported(aside.file) && !tc_is_imported(ctx->typedefs[owner].file)
                        ? ctx->typedefs[owner].file
                        : aside.file;
    const AstWhereClause *saved_self_where = ctx->self_where;
    ctx->body_rules = rules; /* `Index: Strideable, Index.Stride == Int` */
    for (uint32_t i = outer_n; i; --i) {
        ctx->self_where = outer_clauses[i - 1u];
        add_clause_rules(ctx, rules, outer_clauses[i - 1u]);
    }
    ctx->self_where = where;
    add_clause_rules(ctx, rules, where);
    ctx->self_where = saved_self_where;
    tc_step_back(ctx, &aside);
    return rules;
}

static bool states(const AstDecl *type, const AstDecl *member) {
    for (uint32_t i = 0; type && type->kind != DECL_TYPEALIAS && i < type->as.type_decl.member_count; ++i)
        if (type->as.type_decl.members[i] == member) return true;
    return false;
}

/* An extension has to repeat `~Copyable`. */
static void drop_suppressed(TcImageRules *rules) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < rules->count; ++i)
        if (rules->items[i].kind != SDK_REQ_NOT_COPYABLE && rules->items[i].kind != SDK_REQ_NOT_ESCAPABLE)
            rules->items[n++] = rules->items[i];
    rules->count = n;
}

static bool is_own(const TcSpecCand *c, uint32_t id) {
    for (uint32_t i = 0; i < c->gen_param_count; ++i)
        if (c->gen_params[i].id == id) return true;
    return false;
}

static void add_param_rules(TcContext *ctx, TcImageRules *rules, const TcSpecCand *c, bool own) {
    for (uint32_t i = 0; i < ctx->active_gen_count; ++i) {
        TcGenParamInfo g = ctx->active_gens[i];
        if (g.constraint && is_own(c, g.id) == own) add_bound_rules(ctx, rules, tc_mk_gen(ctx, g.name, g.id), g.constraint);
    }
}

const TcImageRules *tc_candidate_rules(TcContext *ctx, const TcSpecCand *c) {
    const AstDecl *d = c->declaration;
    if (c->image_id || !d) return c->rules;
    uint32_t owner = c->declared_in ? c->declared_in - 1u : TC_NO_INDEX;
    const AstDecl *type = owner != TC_NO_INDEX ? ctx->typedefs[owner].ast_decl : NULL;
    const SdkDeclId owner_id = !type && owner != TC_NO_INDEX && ctx->opts.image ? tc_image_id(ctx, owner) : SDK_NONE;
    const TcImageRules *owner_rules = owner_id != SDK_NONE ? tc_image_rules(ctx, owner_id, owner, NULL, 0) : NULL;
    const AstWhereClause *outer_clauses[16];
    uint32_t outer_n = 0;
    if (owner != TC_NO_INDEX && ctx->typedefs[owner].outer_gens) {
        uint32_t t = owner;
        for (unsigned guard = 0; t < ctx->typedef_count && guard < 16u; ++guard) {
            if (ctx->typedefs[t].where_around && outer_n < 16u) outer_clauses[outer_n++] = ctx->typedefs[t].where_around;
            if (!ctx->typedefs[t].outer_gens) break;
            uint32_t next = ctx->typedefs[t].parent ? ctx->typedefs[t].parent : ctx->typedefs[t].lexical;
            if (!next) break;
            t = next - 1u;
            const AstDecl *od = ctx->typedefs[t].ast_decl;
            if (od && od->kind != DECL_TYPEALIAS && od->as.type_decl.where_clause.req_count && outer_n < 16u)
                outer_clauses[outer_n++] = &od->as.type_decl.where_clause;
        }
    }
    const AstWhereClause *clauses[3] = {
        type && type->kind != DECL_TYPEALIAS ? &type->as.type_decl.where_clause : NULL, c->extension_where,
        d->kind == DECL_FUNC || d->kind == DECL_INIT || d->kind == DECL_SUBSCRIPT ? &d->as.func_decl.where_clause : NULL};
    TcImageRules *rules = ARENA_ALLOC(&ctx->arena, TcImageRules);
    TcAside aside;
    tc_step_aside(ctx, &aside);
    enter_owner(ctx, owner, c->gen_params, c->gen_param_count);
    ctx->cur_file = c->ext_file ? c->ext_file - 1u
                  : owner != TC_NO_INDEX && ctx->typedefs[owner].ast_decl ? ctx->typedefs[owner].file
                  : aside.file;
    uint32_t room = 2u + (owner_rules ? owner_rules->count : 0);
    for (uint32_t i = 0; i < ctx->active_gen_count; ++i)
        if (ctx->active_gens[i].constraint) room += count_bound_rules(ctx, ctx->active_gens[i].constraint);
    for (uint32_t i = 0; i < outer_n; ++i) room += count_parts(ctx, outer_clauses[i]);
    for (uint32_t i = 0; i < 3u; ++i) room += clauses[i] ? count_parts(ctx, clauses[i]) : 0;
    rules->items = ARENA_ALLOC_N(&ctx->arena, TcImageRule, room);
    rules->unknown = owner_rules && owner_rules->unknown;
    ctx->body_rules = rules;
    if (owner != TC_NO_INDEX && ctx->typedefs[owner].kind == TC_NOM_PROTOCOL && !owner_rules)
        add_image_rule(rules, (TcImageRule){.kind = SDK_REQ_CONFORMS, .subject = tc_image_self(ctx, owner), .def = owner});
    add_param_rules(ctx, rules, c, false);
    if (owner_rules)
        for (uint32_t i = 0; i < owner_rules->count; ++i)
            add_image_rule(rules, owner_rules->items[i]);
    while (outer_n) add_clause_rules(ctx, rules, outer_clauses[--outer_n]);
    if (clauses[0]) add_clause_rules(ctx, rules, clauses[0]);
    if (!states(type, d)) drop_suppressed(rules);
    add_param_rules(ctx, rules, c, true);
    for (uint32_t i = 1; i < 3u; ++i)
        if (clauses[i]) add_clause_rules(ctx, rules, clauses[i]);
    tc_step_back(ctx, &aside);
    return rules;
}

/* Whether only classes can conform to a protocol. */
static TcImageAnswer takes_classes_only(TcContext *ctx, uint32_t proto) {
    const ProtoSet *set = protocols_of(ctx, proto);
    TcImageAnswer none = set->unknown ? TC_IMAGE_UNKNOWN : TC_IMAGE_NO;
    for (uint32_t i = 0; i < ctx->typedefs[proto].part_count; ++i) { /* `P & C` */
        uint32_t part = tc_get_type_def_for_type(ctx, ctx->typedefs[proto].parts[i]);
        if (part != TC_NO_INDEX && ctx->typedefs[part].kind == TC_NOM_CLASS) return TC_IMAGE_YES;
    }
    for (uint32_t i = 0; i < set->count; ++i) {
        const ProtoRules *rules = protocol_rules(ctx, set->tids[i]);
        for (uint32_t k = 0; k < rules->count; ++k)
            if (!rules->items[k].subject.count && (rules->items[k].kind == SDK_REQ_CLASS_BOUND ||
                                                   rules->items[k].kind == SDK_REQ_SUPERCLASS)) return TC_IMAGE_YES;
        const bool ours = tc_image_id(ctx, set->tids[i]) == SDK_NONE;
        const AstDecl *d = ours ? ctx->typedefs[set->tids[i]].ast_decl : NULL;
        if (d && has_attribute(&d->attrs, "@objc")) return TC_IMAGE_YES;
        if (ours && !d && !ctx->typedefs[set->tids[i]].part_count) none = TC_IMAGE_UNKNOWN;
        for (uint32_t k = 0; d && k < d->as.type_decl.inherit_count; ++k) {
            const AstType *t = d->as.type_decl.inherits[k];
            if (t->kind != TYPE_NAMED) continue;
            uint32_t def = tc_image_named_def(ctx, t->as.named.name.name);
            if (sv_eq_cstr(t->as.named.name.name, "AnyObject") ||
                (def != TC_NO_INDEX && ctx->typedefs[def].kind == TC_NOM_CLASS)) return TC_IMAGE_YES;
        }
        if (rules->unknown) none = TC_IMAGE_UNKNOWN;
    }
    return none;
}

static bool rules_bound_class(TcContext *ctx, const TcImageRules *rules, TcType *type) {
    for (uint32_t i = 0; rules && type && i < rules->count; ++i) {
        const TcImageRule *r = &rules->items[i];
        if (!r->subject || r->subject->kind != type->kind) continue;
        const bool same = type->kind == TC_TY_GEN_PARAM
                              ? tc_type_same(ctx, tc_apply_body_eqs(ctx, r->subject), type)
                              : is_self_of_protocol(ctx, r->subject);
        if (!same) continue;
        if (r->kind == SDK_REQ_CLASS_BOUND || r->kind == SDK_REQ_SUPERCLASS) return true;
        if (r->kind == SDK_REQ_CONFORMS && r->def < ctx->typedef_count && takes_classes_only(ctx, r->def) == TC_IMAGE_YES)
            return true;
    }
    return false;
}

/* Whether the declaration of the library around the body says that a parameter, or Self, is a class. */
static bool bound_by_rules(TcContext *ctx, TcType *type) {
    if (rules_bound_class(ctx, ctx->body_rules, type)) return true;
    if (type && type->kind == TC_TY_GEN_PARAM) {
        uint32_t t = ctx->cur_owner_idx;
        for (unsigned guard = 0; t < ctx->typedef_count && guard < 16u; ++guard) {
            if (tc_image_id(ctx, t) != SDK_NONE && rules_bound_class(ctx, tc_image_type_rules(ctx, t), type))
                return true;
            if (!ctx->typedefs[t].outer_gens) break;
            uint32_t next = ctx->typedefs[t].parent ? ctx->typedefs[t].parent : ctx->typedefs[t].lexical;
            if (!next) break;
            t = next - 1u;
        }
    }
    return false;
}

bool tc_image_bounds_class(TcContext *ctx, const AstType *bounds) {
    const AstType *parts[16];
    uint32_t count = bounds ? tc_bound_parts(ctx, bounds, parts, 0, 16u) : 0;
    for (uint32_t k = 0; k < count; ++k)
        if (is_class(ctx, tc_unwrap_alias(ctx, tc_resolve(ctx, tc_resolve_ast_type(ctx, parts[k])))) == TC_IMAGE_YES) return true;
    return false;
}

/* No is said only of a parameter whose bounds are all in scope and that is not equal to something else. */
static TcImageAnswer param_is_class(TcContext *ctx, TcType *param) {
    if (bound_by_rules(ctx, param)) return TC_IMAGE_YES;
    const TcGenParamInfo *here = NULL;
    for (uint32_t i = ctx->active_gen_count; !here && i; --i)
        if (ctx->active_gens[i - 1u].id == param->as.gen_param.id) here = &ctx->active_gens[i - 1u];
    if (!here) return TC_IMAGE_UNKNOWN;
    if (tc_image_bounds_class(ctx, here->constraint)) return TC_IMAGE_YES;
    if (ctx->body_eq_count) return TC_IMAGE_UNKNOWN;
    for (uint32_t i = 0; ctx->body_rules && i < ctx->body_rules->count; ++i)
        if (ctx->body_rules->items[i].kind == SDK_REQ_SAME_TYPE) return TC_IMAGE_UNKNOWN;
    Path path;
    ProtoSet set = {0};
    if (!path_of(ctx, param, &path) || path.count) return TC_IMAGE_UNKNOWN;
    path_protocols(ctx, &path, 0, &set);
    TcImageAnswer none = set.unknown ? TC_IMAGE_UNKNOWN : TC_IMAGE_NO;
    for (uint32_t i = 0; i < set.count; ++i) {
        TcImageAnswer one = takes_classes_only(ctx, set.tids[i]);
        if (one == TC_IMAGE_YES) return one;
        if (one == TC_IMAGE_UNKNOWN) none = one;
    }
    return none;
}

static TcImageAnswer is_class(TcContext *ctx, TcType *type) {
    if (tc_type_has_unknown(ctx, type, 0)) {
        uint32_t outer = type->kind == TC_TY_NOMINAL ? type->as.nominal.type_def_idx : TC_NO_INDEX;
        if (outer >= ctx->typedef_count) return TC_IMAGE_UNKNOWN;
    }
    if (type->exist & TC_EXIST_ANY_OBJECT) return TC_IMAGE_YES;
    if (type->kind == TC_TY_GEN_PARAM) return param_is_class(ctx, type);
    if (type->kind != TC_TY_NOMINAL) return TC_IMAGE_NO;
    if (is_self_of_protocol(ctx, type) && (ctx->self_object || bound_by_rules(ctx, type))) return TC_IMAGE_YES;
    uint32_t tid = type->as.nominal.type_def_idx;
    if (tid >= ctx->typedef_count) return TC_IMAGE_UNKNOWN;
    SdkForeign foreign;
    if (ctx->typedefs[tid].kind == TC_NOM_PROTOCOL && tc_image_id(ctx, tid) != SDK_NONE &&
        sdk_foreign(ctx->opts.image, tc_image_id(ctx, tid), &foreign) && foreign.kind == SDK_FOREIGN_OBJC_PROTOCOL)
        return TC_IMAGE_YES;
    if (ctx->typedefs[tid].kind == TC_NOM_PROTOCOL) return takes_classes_only(ctx, tid);
    return ctx->typedefs[tid].kind == TC_NOM_CLASS || ctx->typedefs[tid].kind == TC_NOM_ACTOR ? TC_IMAGE_YES : TC_IMAGE_NO;
}

bool tc_image_is_self(TcContext *ctx, const TcType *type) { return is_self_of_protocol(ctx, type); }

TcImageAnswer tc_image_class(TcContext *ctx, TcType *type) { return is_class(ctx, type); }

bool tc_image_holds_object(TcContext *ctx, TcType *box) { return is_class(ctx, box) == TC_IMAGE_YES; }

static bool tuple_label_eq(StrView a, StrView b) {
    bool ae = !a.len || sv_eq_cstr(a, "_"), be = !b.len || sv_eq_cstr(b, "_");
    return ae && be ? true : (!ae && !be && sv_eq(a, b));
}

static bool same_tuple_labels(TcContext *ctx, TcType *a, TcType *b, unsigned depth) {
    if (!a || !b || depth > 24u) return true;
    a = tc_unwrap_alias(ctx, tc_resolve(ctx, a));
    b = tc_unwrap_alias(ctx, tc_resolve(ctx, b));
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

static bool is_array_projection(TcContext *ctx, TcType *written, const TcSubst *sub) {
    Path path;
    if (!written || !path_of(ctx, tc_resolve(ctx, written), &path) || !path.count || !path.root) return false;
    TcType *base = tc_unwrap_alias(ctx, tc_resolve(ctx, tc_subst(ctx, path.root, sub, 0)));
    return base->kind == TC_TY_ARRAY ||
           (base->kind == TC_TY_NOMINAL && sv_eq_cstr(base->as.nominal.name, "Array"));
}

static TcImageAnswer check_same(TcContext *ctx, TcType *a, TcType *b, RuleMode mode, bool allow_array_labels) {
    if (tc_type_has_unknown(ctx, a, 0) || tc_type_has_unknown(ctx, b, 0)) return TC_IMAGE_UNKNOWN;
    if (!tc_type_has_variable(ctx, a, 0) && !tc_type_has_variable(ctx, b, 0)) {
        if (tc_type_same(ctx, a, b)) return TC_IMAGE_YES;
        if (allow_array_labels && !same_tuple_labels(ctx, a, b, 0)) {
            uint32_t mark = tc_trail_mark(ctx);
            bool ok = tc_unify(ctx, a, b, NULL);
            tc_trail_rollback(ctx, mark);
            if (ok) return TC_IMAGE_YES;
        }
        return TC_IMAGE_NO;
    }
    if (mode == RULES_ASK) return TC_IMAGE_UNKNOWN;
    if (!allow_array_labels && !same_tuple_labels(ctx, a, b, 0)) return TC_IMAGE_NO;
    return tc_unify(ctx, a, b, NULL) ? TC_IMAGE_YES : TC_IMAGE_NO;
}

static TcType *class_in_bounds(TcContext *ctx, const TcType *param) {
    const AstType *parts[16];
    TcType *best = NULL;
    for (uint32_t i = ctx->active_gen_count; i; --i) {
        if (ctx->active_gens[i - 1u].id != param->as.gen_param.id) continue;
        uint32_t count = tc_bound_parts(ctx, ctx->active_gens[i - 1u].constraint, parts, 0, 16u);
        for (uint32_t k = 0; k < count; ++k) {
            uint32_t def = parts[k]->kind == TYPE_NAMED ? tc_image_named_def(ctx, parts[k]->as.named.name.name) : TC_NO_INDEX;
            if (def == TC_NO_INDEX || ctx->typedefs[def].kind != TC_NOM_CLASS) continue;
            TcType *next = tc_unwrap_alias(ctx, tc_resolve(ctx, tc_resolve_ast_type(ctx, parts[k])));
            if (!best || tc_as_superclass(ctx, next, tc_get_type_def_for_type(ctx, best))) best = next;
        }
        return best;
    }
    return NULL;
}

/* What the protocols on the way to a member, or to Self, demand. */
static TcType *class_in_protocols(TcContext *ctx, const Path *path, bool *unknown) {
    TcType *found = NULL;
    const uint64_t stamp = scope_stamp(ctx);
    for (uint32_t k = 0; k <= path->count; ++k) {
        const ProtoSet owner = *stated_protocols(ctx, path, k, stamp);
        *unknown = *unknown || owner.unknown;
        for (uint32_t i = 0; i < owner.count; ++i) {
            const ProtoRules *rules = protocol_rules(ctx, owner.tids[i]);
            *unknown = *unknown || rules->unknown;
            for (uint32_t r = 0; rules->classes && r < rules->count; ++r) {
                const ProtoRule *q = &rules->items[r];
                if (q->kind != SDK_REQ_SUPERCLASS || !q->other ||
                    !same_names(q->subject.names, q->subject.count, path->names + k, path->count - k)) continue;
                /* Of two classes the one that is below the other says more. */
                if (found && (found->kind != TC_TY_NOMINAL || q->def == TC_NO_INDEX || q->def == found->as.nominal.type_def_idx)) continue;
                TcType *type = in_protocol(ctx, owner.tids[i], q->other, type_of_path(ctx, path, k));
                if (!type) continue;
                if (!found || (type->kind == TC_TY_NOMINAL &&
                               superclass_state(ctx, type, found->as.nominal.type_def_idx, NULL) == TC_IMAGE_YES)) found = type;
            }
        }
    }
    return found;
}

/* `protocol P: X: Box<Int, A>` and `protocol Q: X: Box<B, String>`: the X of a type that is both
 * has one superclass, so A is String and B is Int. */
void tc_image_join_classes(TcContext *ctx, TcType *param) {
    Path path;
    ProtoSet set = {0};
    if (!path_of(ctx, param, &path)) return;
    path_protocols(ctx, &path, path.count, &set);
    for (uint32_t i = 0; i < set.count; ++i) {
        const ProtoRules *rules = protocol_rules(ctx, set.tids[i]);
        for (uint32_t r = 0; rules->classes && r < rules->count; ++r) {
            const ProtoRule *a = &rules->items[r];
            if (a->kind != SDK_REQ_SUPERCLASS || !a->other) continue;
            for (uint32_t k = i + 1u; k < set.count; ++k) {
                const ProtoRules *others = protocol_rules(ctx, set.tids[k]);
                for (uint32_t s = 0; s < others->count; ++s) {
                    const ProtoRule *b = &others->items[s];
                    if (b->kind != SDK_REQ_SUPERCLASS || !b->other ||
                        !same_names(a->subject.names, a->subject.count, b->subject.names, b->subject.count)) continue;
                    TcType *x = in_protocol(ctx, set.tids[i], a->other, param), *y = in_protocol(ctx, set.tids[k], b->other, param);
                    if (!x || !y || x->kind != TC_TY_NOMINAL || y->kind != TC_TY_NOMINAL) continue;
                    if (superclass_state(ctx, x, y->as.nominal.type_def_idx, &x) == TC_IMAGE_YES ||
                        superclass_state(ctx, y, x->as.nominal.type_def_idx, &y) == TC_IMAGE_YES) tc_body_match(ctx, x, y, 0);
                }
            }
        }
    }
}

/* The class that a type names besides its protocols: the one in the bounds of a parameter or of a
 * member of one, in `any C & P`, and the one that a protocol demands of its Self. */
static TcType *class_bound(TcContext *ctx, TcType *type, bool *unknown) {
    uint32_t tid = type->kind == TC_TY_NOMINAL ? type->as.nominal.type_def_idx : TC_NO_INDEX;
    bool boxed = tid < ctx->typedef_count && ctx->typedefs[tid].kind == TC_NOM_PROTOCOL;
    if (type->kind != TC_TY_GEN_PARAM && !boxed) return NULL;
    uint32_t at = 0;
    const TcImageRule *r = body_rule(ctx, type, SDK_REQ_SUPERCLASS, &at);
    if (r) return r->other;
    for (uint32_t i = 0; boxed && i < ctx->typedefs[tid].part_count; ++i) {
        TcType *part = ctx->typedefs[tid].parts[i];
        if (ctx->typedefs[part->as.nominal.type_def_idx].kind == TC_NOM_CLASS) return part;
    }
    TcType *written = boxed ? NULL : class_in_bounds(ctx, type);
    if (written) return written;
    Path path = {.root = type};
    if (!boxed && !path_of(ctx, type, &path)) {
        *unknown = true;
        return NULL;
    }
    return class_in_protocols(ctx, &path, unknown);
}

TcType *tc_image_class_bound(TcContext *ctx, TcType *type) {
    bool unknown = false;
    return class_bound(ctx, tc_unwrap_alias(ctx, tc_resolve(ctx, type)), &unknown);
}

/* Whether only objects can have what the type or protocol declares. */
TcImageAnswer tc_image_is_object(TcContext *ctx, uint32_t tid) {
    if (tid >= ctx->typedef_count) return TC_IMAGE_UNKNOWN;
    const TcNomKind kind = ctx->typedefs[tid].kind;
    if (kind != TC_NOM_PROTOCOL) return kind == TC_NOM_CLASS || kind == TC_NOM_ACTOR ? TC_IMAGE_YES : TC_IMAGE_NO;
    SdkForeign foreign;
    if (tc_image_id(ctx, tid) != SDK_NONE && sdk_foreign(ctx->opts.image, tc_image_id(ctx, tid), &foreign) &&
        foreign.kind == SDK_FOREIGN_OBJC_PROTOCOL) return TC_IMAGE_YES;
    return takes_classes_only(ctx, tid);
}

/* Whether a class is `def` or below it, and as which type. */
static TcImageAnswer superclass_state(TcContext *ctx, TcType *type, uint32_t def, TcType **as) {
    bool unknown = false;
    TcType *bound = class_bound(ctx, type, &unknown);
    if (bound) type = bound;
    else if (type->kind == TC_TY_GEN_PARAM || unknown) return unknown ? TC_IMAGE_UNKNOWN : TC_IMAGE_NO;
    for (unsigned guard = 0; type && guard < 64u; ++guard) {
        if (type->kind == TC_TY_ERROR) return TC_IMAGE_UNKNOWN;
        uint32_t tid = tc_get_type_def_for_type(ctx, type);
        if (tid == def) {
            if (as) *as = type;
            return TC_IMAGE_YES;
        }
        type = tc_image_superclass(ctx, type, tid);
    }
    return TC_IMAGE_NO;
}

static bool set_has(TcContext *ctx, uint32_t tid, uint32_t proto) {
    const ProtoSet *set = protocols_of(ctx, tid);
    return has_def(set->tids, set->count, proto);
}

/* A member used on a value of `any P` has the type inside for its Self, which conforms to all that P refines. */
static bool opened_self_conforms(TcContext *ctx, const TcImageRule *r, TcType *subject) {
    return r->kind == SDK_REQ_CONFORMS && subject->kind == TC_TY_NOMINAL && is_self_of_protocol(ctx, r->subject) &&
           subject->as.nominal.type_def_idx < ctx->typedef_count &&
           ctx->typedefs[subject->as.nominal.type_def_idx].kind == TC_NOM_PROTOCOL &&
           set_has(ctx, subject->as.nominal.type_def_idx, r->def);
}

/* A parameter that an argument of type `any P` opens stands for a type that conforms to P. */
static bool opened_box_conforms(TcContext *ctx, const TcImageRule *r, const TcSubst *sub, const TcType *subject) {
    if (!sub->opened || r->subject->kind != TC_TY_GEN_PARAM || subject->kind != TC_TY_NOMINAL ||
        subject->as.nominal.type_def_idx >= ctx->typedef_count) return false;
    for (uint32_t i = 0; i < sub->count; ++i)
        if ((sub->opened >> i & 1u) && sub->pairs[i].gen_id == r->subject->as.gen_param.id)
            return set_has(ctx, subject->as.nominal.type_def_idx, r->def);
    return false;
}

static TcImageAnswer all_of(TcImageAnswer a, TcImageAnswer b) {
    if (a == TC_IMAGE_NO || b == TC_IMAGE_NO) return TC_IMAGE_NO;
    return a == TC_IMAGE_YES ? b : a;
}

/* Element.Element of a list of literals has no type before the literals have one. */
static bool still_waits(TcContext *ctx, TcType *written, TcType *type, const TcSubst *sub) {
    written = tc_resolve(ctx, written);
    return written->kind == TC_TY_GEN_PARAM && type->kind == TC_TY_GEN_PARAM &&
           type->as.gen_param.id == written->as.gen_param.id && !tc_subst_lookup(sub, written->as.gen_param.id);
}

/* LHS.Output keeps its name while the argument for LHS is not known; it is no member of a parameter around the question. */
static bool of_open_argument(TcContext *ctx, TcType *written, TcType *type, const TcSubst *sub) {
    Path path;
    if (!still_waits(ctx, written, type, sub) || !path_of(ctx, tc_resolve(ctx, written), &path) || !path.root ||
        path.root->kind != TC_TY_GEN_PARAM) return false;
    TcType *given = tc_subst_lookup(sub, path.root->as.gen_param.id);
    return given && tc_resolve(ctx, given)->kind == TC_TY_VAR;
}

void tc_note_iuo_var(TcContext *ctx, uint32_t var_id, TcType *opt, bool from_iuo) {
    if (!ctx || (!from_iuo && !ctx->image_facts)) return;
    struct TcImageFacts *f = from_iuo ? facts(ctx) : ctx->image_facts;
    for (uint32_t i = 0; i < f->iuo_count; ++i) {
        if (f->iuo_vars[i].var_id == var_id) {
            if (!from_iuo) f->iuo_vars[i] = f->iuo_vars[--f->iuo_count];
            else {
                f->iuo_vars[i].opt = opt;
                f->iuo_vars[i].trail = ctx->trail_count;
            }
            return;
        }
    }
    if (!from_iuo || !opt) return;
    uint32_t kept = 0;
    for (uint32_t i = 0; i < f->iuo_count; ++i) {
        uint32_t v = f->iuo_vars[i].var_id;
        if (v < ctx->tvar_count && f->iuo_vars[i].trail <= ctx->trail_count &&
            ctx->tvars[v].bound == f->iuo_vars[i].opt)
            f->iuo_vars[kept++] = f->iuo_vars[i];
    }
    f->iuo_count = kept;
    if (f->iuo_count < 64u) {
        f->iuo_vars[f->iuo_count].var_id = var_id;
        f->iuo_vars[f->iuo_count].opt = opt;
        f->iuo_vars[f->iuo_count].trail = ctx->trail_count;
        ++f->iuo_count;
    }
}

static TcImageAnswer check_rule_type(TcContext *ctx, const TcImageRule *r, TcSubst *sub, TcType *subject, RuleMode mode) {
    if (r->kind == SDK_REQ_CONFORMS)
        return opened_self_conforms(ctx, r, subject) || opened_box_conforms(ctx, r, sub, subject) ? TC_IMAGE_YES
                                                                                                  : conforms(ctx, subject, r->def);
    if (r->kind == SDK_REQ_CLASS_BOUND) return is_class(ctx, subject);
    if (r->kind == SDK_REQ_SUPERCLASS) {
        TcType *want = tc_subst(ctx, r->other, sub, 0);
        TcType *super = NULL;
        TcImageAnswer is = superclass_state(ctx, subject, want->kind == TC_TY_NOMINAL ? want->as.nominal.type_def_idx : TC_NO_INDEX, &super);
        return super ? check_same(ctx, super, want, mode, false) : is;
    }
    return TC_IMAGE_UNKNOWN;
}

static TcImageAnswer force_iuo_rule(TcContext *ctx, const TcImageRule *r, TcSubst *sub, TcType *subject, RuleMode mode) {
    struct TcImageFacts *f = ctx->image_facts;
    if (!f || !f->iuo_count || !r->subject || r->subject->kind != TC_TY_GEN_PARAM) return TC_IMAGE_NO;
    TcType *cur = tc_subst_lookup(sub, r->subject->as.gen_param.id);
    for (uint32_t d = 0; cur && cur->kind == TC_TY_VAR && d < 16u; ++d) {
        uint32_t v = cur->as.var.id;
        TcType *bound = v < ctx->tvar_count ? ctx->tvars[v].bound : NULL;
        if (bound && tc_unwrap_alias(ctx, bound) == subject) {
            for (uint32_t i = 0; i < f->iuo_count; ++i) {
                if (f->iuo_vars[i].var_id == v && f->iuo_vars[i].opt == bound &&
                    f->iuo_vars[i].trail <= ctx->trail_count) {
                    TcType *inner = tc_unwrap_alias(ctx, tc_resolve(ctx, subject->as.inner));
                    TcImageAnswer res = check_rule_type(ctx, r, sub, inner, mode);
                    if (res == TC_IMAGE_YES) {
                        tc_trail_push(ctx, v);
                        ctx->tvars[v].bound = inner;
                    }
                    return res;
                }
            }
            return TC_IMAGE_NO;
        }
        cur = bound;
    }
    return TC_IMAGE_NO;
}

static TcImageAnswer check_rule(TcContext *ctx, const TcImageRule *r, TcSubst *sub, RuleMode mode) {
    TcType *subject = tc_unwrap_alias(ctx, tc_resolve(ctx, tc_subst(ctx, r->subject, sub, 0)));
    if (r->kind == SDK_REQ_NOT_COPYABLE || r->kind == SDK_REQ_NOT_ESCAPABLE) return TC_IMAGE_YES;
    if (r->kind == SDK_REQ_SAME_TYPE) {
        TcType *other = tc_subst(ctx, r->other, sub, 0);
        if (mode == RULES_BIND && (still_waits(ctx, r->subject, subject, sub) || still_waits(ctx, r->other, other, sub))) return TC_IMAGE_YES;
        if (mode == RULES_ASK && (of_open_argument(ctx, r->subject, subject, sub) || of_open_argument(ctx, r->other, other, sub)))
            return TC_IMAGE_UNKNOWN;
        /* Where Output.Failure is Never, a rule that names it is one about Never. */
        bool allow_array = is_array_projection(ctx, r->subject, sub) || is_array_projection(ctx, r->other, sub);
        return check_same(ctx, tc_body_type(ctx, subject), tc_body_type(ctx, other), mode, allow_array);
    }
    if (mode == RULES_FINAL) subject = tc_literal_default(ctx, subject);
    if (mode == RULES_BIND && subject->kind == TC_TY_VAR) return TC_IMAGE_YES;
    if (subject->kind == TC_TY_VAR || subject->kind == TC_TY_ERROR) return TC_IMAGE_UNKNOWN;
    if (mode == RULES_ASK && of_open_argument(ctx, r->subject, subject, sub)) return TC_IMAGE_UNKNOWN;
    TcImageAnswer ans = check_rule_type(ctx, r, sub, subject, mode);
    if (ans == TC_IMAGE_NO && mode == RULES_FINAL && subject->kind == TC_TY_OPTIONAL)
        return force_iuo_rule(ctx, r, sub, subject, mode);
    return ans;
}

/* A rule about `each T` is one about every element. */
static TcImageAnswer check_rule_of_pack(TcContext *ctx, const TcImageRule *r, const TcSubst *sub, RuleMode mode) {
    TcImageRule bare = *r;
    TcImageAnswer all = TC_IMAGE_YES;
    TcSubst one;
    bare.subject = tc_repeated(r->subject);
    if (r->other) bare.other = tc_repeated(r->other);
    for (uint32_t at = 0; tc_pack_round(ctx, bare.subject, bare.other, sub, at, &one) && all != TC_IMAGE_NO; ++at)
        all = all_of(all, check_rule(ctx, &bare, &one, mode));
    return all;
}

static TcImageAnswer check_rules(TcContext *ctx, const TcImageRules *rules, TcSubst *sub, RuleMode mode) {
    if (!rules) return TC_IMAGE_YES;
    TcImageAnswer all = rules->unknown ? TC_IMAGE_UNKNOWN : TC_IMAGE_YES;
    for (uint32_t i = 0; i < rules->count; ++i) {
        const TcImageRule *r = &rules->items[i];
        if (!r->subject || (r->kind == SDK_REQ_CONFORMS && r->def == TC_NO_INDEX)) continue;
        TcImageAnswer one = tc_names_pack(ctx, r->subject, r->other, sub) ? check_rule_of_pack(ctx, r, sub, mode)
                                                                           : check_rule(ctx, r, sub, mode);
        if (one == TC_IMAGE_NO && mode != RULES_ASK && r->kind == SDK_REQ_CONFORMS && tc_excuses(ctx, r->def)) {
            ++ctx->missing_sendable;
            continue;
        }
        if (one == TC_IMAGE_NO) {
            facts(ctx)->failed = r;
            facts(ctx)->failed_for = tc_subst(ctx, r->subject, sub, 0);
            return one;
        }
        if (one == TC_IMAGE_UNKNOWN) all = one;
    }
    return all;
}

const char *tc_image_failed_rule(TcContext *ctx) {
    const struct TcImageFacts *f = facts(ctx);
    const char *type = tc_ty_str(ctx, f->failed_for);
    if (f->failed->kind == SDK_REQ_CONFORMS)
        return tc_arena_printf(&ctx->arena, "it requires that '%s' conform to '%s'", type,
                               tc_sv_to_cstr(&ctx->arena, ctx->typedefs[f->failed->def].name));
    if (!f->failed->other) return tc_arena_printf(&ctx->arena, "it requires that '%s' be a class type", type);
    return tc_arena_printf(&ctx->arena, f->failed->kind == SDK_REQ_SUPERCLASS ? "it requires that '%s' inherit from '%s'"
                                                                             : "it requires the types '%s' and '%s' be equivalent",
                           type, tc_ty_str(ctx, f->failed->other));
}

TcImageAnswer tc_image_requirements(TcContext *ctx, const TcImageRules *rules, TcSubst *sub, bool final) {
    return check_rules(ctx, rules, sub, final ? RULES_FINAL : RULES_BIND);
}

/* ---- Rules that wait for the end of a chain ---- */

void tc_leave_rules(TcContext *ctx, const TcImageRules *rules, const TcSubst *sub, const AstExpr *call) {
    if (ctx->silent) return;
    TcSubst *kept = ARENA_ALLOC(&ctx->arena, TcSubst);
    *kept = *sub;
    kept->requested = NULL;
    tc_grow((void **)&ctx->left_rules, &ctx->left_rule_cap, sizeof(*ctx->left_rules), ctx->left_rule_count + 1u);
    ctx->left_rules[ctx->left_rule_count++] = (TcLeftRules){rules, kept, call, ctx->cur_file};
}

static bool is_still_open(TcContext *ctx, const TcSubst *sub) {
    for (uint32_t i = 0; i < sub->count; ++i)
        if (tc_type_is_open(ctx, sub->pairs[i].replacement)) return true;
    return false;
}

void tc_check_left_rules(TcContext *ctx, bool last) {
    if (ctx->silent) return;
    const uint32_t file = ctx->cur_file, count = ctx->left_rule_count;
    uint32_t kept = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const TcLeftRules left = ctx->left_rules[i];
        if (!last && is_still_open(ctx, left.sub)) {
            ctx->left_rules[kept++] = left;
            continue;
        }
        ctx->cur_file = left.file;
        const TcImageAnswer met = tc_image_requirements(ctx, left.rules, left.sub, true);
        if (met == TC_IMAGE_YES) continue;
        tc_ensure_expr_slot(ctx, left.call)->call = NULL;
        if (met == TC_IMAGE_NO) tc_diag_emit(ctx, TC_DIAG_ERROR, left.call->loc, "%s", tc_image_failed_rule(ctx));
    }
    ctx->left_rule_count = kept;
    ctx->cur_file = file;
}

/* ---- Conformance ---- */

static TcImageAnswer holds_for(TcContext *ctx, const TcImageRules *rules, TcType *type, uint32_t tid) {
    TcSubst sub;
    arguments_subst(ctx, &sub, type, tid);
    /* 0..<3 is a sequence, as its bounds are of Int when nothing else decides. */
    for (uint32_t i = 0; i < sub.count; ++i) sub.pairs[i].replacement = tc_literal_default(ctx, sub.pairs[i].replacement);
    TcImageAnswer answer = check_rules(ctx, rules, &sub, RULES_ASK);
    if (answer == TC_IMAGE_YES || !tc_type_has_variable(ctx, type, 0)) return answer;
    /* The same for a literal further inside: in Pair<Box<String>, Box<"a">> its elements are characters. */
    const uint32_t mark = tc_trail_mark(ctx);
    tc_image_settle_literals(ctx, type);
    if (tc_trail_mark(ctx) != mark && check_rules(ctx, rules, &sub, RULES_ASK) == TC_IMAGE_YES) answer = TC_IMAGE_YES;
    tc_trail_rollback(ctx, mark);
    return answer;
}

typedef struct Judged {
    const AstWhereClause *where;
    uint32_t parts;
    const struct Judged *outer;
} Judged;

/* Parts of a type, `limit` at most. */
static uint32_t count_type(TcContext *ctx, TcType *type, uint32_t limit) {
    if (!type || limit <= 1u) return limit;
    type = tc_unwrap_alias(ctx, tc_resolve(ctx, type));
    uint32_t sum = 1;
    if (type->kind == TC_TY_TUPLE) {
        for (uint32_t i = 0; i < type->as.tuple.count && sum < limit; ++i)
            sum += count_type(ctx, type->as.tuple.elems[i].type, limit - sum);
        return sum;
    }
    if (type->kind == TC_TY_VAR || type->kind == TC_TY_ERROR || type->kind == TC_TY_GEN_PARAM || type->kind == TC_TY_FUNC) return sum;
    TcTypeArgs args;
    tc_extract_type_args(ctx, type, &args);
    for (uint32_t i = 0; i < args.count && sum < limit; ++i) sum += count_type(ctx, args.items[i], limit - sum);
    return sum;
}

/* Whether a clause of the program holds for the type. `extension Box: P where Box<[T]>: P` asks for itself with a larger type
 * each time. That is an error where it is declared, and here there is no answer: a clause that comes back for types that do not
 * get smaller is followed a few times only. */
static TcImageAnswer clause_holds(TcContext *ctx, const AstWhereClause *where, TcType *type, uint32_t tid) {
    enum { LARGEST = 1024, FOLLOWED = 6 };
    struct TcImageFacts *f = facts(ctx);
    const Judged here = {.where = where, .parts = count_type(ctx, type, LARGEST), .outer = f->judged};
    uint32_t again = 0;
    for (const Judged *j = here.outer; j; j = j->outer) again += j->where == where && j->parts <= here.parts;
    if (again >= FOLLOWED) return TC_IMAGE_UNKNOWN;
    f->judged = &here;
    const TcImageAnswer holds = holds_for(ctx, clause_rules(ctx, where, tid), type, tid);
    f->judged = here.outer;
    return holds;
}

/* Whether every name was resolved when the image was made, or is a parameter of the type or
 * a member of one. The usual lookup would guess at any other. */
static bool names_resolved(TcContext *ctx, const AstType *at, uint32_t owner) {
    if (!at) return false;
    if (at->kind == TYPE_SELF || at->kind == TYPE_SUPPRESSED) return true;
    if (at->kind == TYPE_COMPOSITION) {
        for (uint32_t i = 0; i < at->as.comp.type_count; ++i)
            if (!names_resolved(ctx, at->as.comp.types[i], owner)) return false;
        return true;
    }
    if (at->kind != TYPE_NAMED) return false;
    for (uint32_t i = 0; i < at->as.named.generic_arg_count; ++i)
        if (!names_resolved(ctx, at->as.named.generic_args[i], owner)) return false;
    if (sdk_type_decl(ctx->opts.image, at) != SDK_NONE) return true;
    if (at->as.named.base) return names_resolved(ctx, at->as.named.base, owner);
    for (uint32_t i = 0; i < ctx->typedefs[owner].gen_param_count; ++i)
        if (sv_eq(ctx->typedefs[owner].gen_params[i].name, at->as.named.name.name)) return true;
    return false;
}

/* The condition of a conformance that an extension states: the signature of the extension.
 * An image without signatures of extensions leaves the where clause to be read; that way
 * goes when every image has them. */
static const TcImageRules *condition(TcContext *ctx, SdkDeclId extension, uint32_t owner) {
    struct TcImageFacts *f = facts(ctx);
    if (f->conditions[extension]) return f->conditions[extension];
    const TcImageRules *rules = tc_image_rules(ctx, extension, owner, NULL, 0);
    if (rules && rules->unknown) rules = NULL;
    const AstDecl *d = rules ? NULL : sdk_ast(ctx->opts.image, extension);
    if (!rules && d && d->kind == DECL_EXTENSION && d->as.type_decl.where_clause.req_count) {
        const AstWhereClause *where = &d->as.type_decl.where_clause;
        bool resolved = true;
        for (uint32_t i = 0; i < where->req_count; ++i)
            resolved = resolved && names_resolved(ctx, where->reqs[i].lhs, owner) &&
                       names_resolved(ctx, where->reqs[i].rhs, owner);
        if (resolved) rules = clause_rules(ctx, where, owner);
    }
    if (!rules) {
        TcImageRules *none = ARENA_ALLOC(&ctx->arena, TcImageRules);
        none->unknown = true;
        rules = none;
    }
    return f->conditions[extension] = rules;
}

const TcImageRules *tc_image_added_rules(TcContext *ctx, SdkDeclId parent, uint32_t owner) {
    const AstDecl *d = sdk_ast(ctx->opts.image, parent);
    if (!d || d->kind != DECL_EXTENSION || !d->as.type_decl.where_clause.req_count) return NULL;
    const TcImageRules *rules = condition(ctx, parent, owner);
    return rules->unknown ? NULL : rules;
}

const TcImageRules *tc_extension_rules(TcContext *ctx, const TcSpecCand *c) {
    static const AstWhereClause none = {0};
    SdkDecl d;
    if (c->image_id && sdk_decl(ctx->opts.image, c->image_id, &d) && d.parent != SDK_NONE)
        return condition(ctx, d.parent, c->declared_in - 1u);
    const uint32_t saved_file = ctx->cur_file;
    if (c->ext_file) ctx->cur_file = c->ext_file - 1u;
    const TcImageRules *rules = clause_rules(ctx, c->extension_where ? c->extension_where : &none, c->declared_in - 1u);
    ctx->cur_file = saved_file;
    return rules;
}

/* A parameter is copyable and escapable unless its declaration says otherwise. */
static TcImageAnswer plain_argument(TcContext *ctx, const TcImageRules *rules, uint32_t id, TcType *type, const char **missing) {
    const struct TcImageFacts *f = facts(ctx);
    bool copyable = true, escapable = true;
    for (uint32_t i = 0; rules && i < rules->count; ++i) {
        const TcImageRule *r = &rules->items[i];
        if (!r->subject || r->subject->kind != TC_TY_GEN_PARAM || r->subject->as.gen_param.id != id) continue;
        if (r->kind == SDK_REQ_NOT_COPYABLE) copyable = false;
        if (r->kind == SDK_REQ_NOT_ESCAPABLE) escapable = false;
    }
    TcImageAnswer answer = copyable ? conforms(ctx, type, f->copyable) : TC_IMAGE_YES;
    if (answer == TC_IMAGE_NO) {
        if (missing) *missing = "Copyable";
        return answer;
    }
    if (escapable) answer = all_of(answer, conforms(ctx, type, f->escapable));
    if (answer == TC_IMAGE_NO && missing) *missing = "Escapable";
    return answer;
}

TcImageAnswer tc_image_plain(TcContext *ctx, const TcImageRules *rules, TcType *param, TcType *type) {
    return plain_argument(ctx, rules, param->as.gen_param.id, type, NULL);
}

/* A generic receiver may find a member of a protocol extension. Only
 * parameters of the declaring type and the member carry these defaults. */
const char *tc_image_implicit_misfit(TcContext *ctx, const TcSpecCand *c, const TcSubst *sub) {
    if (!c->image_id || !c->rules || c->rules->unknown || !sub->count) return NULL;
    const TcTypeDef *td = c->declared_in ? &ctx->typedefs[c->declared_in - 1u] : NULL;
    const uint32_t outer = td ? td->gen_param_count : 0;
    const TcGenParamInfo *params = td ? td->gen_params : NULL;
    for (uint32_t i = 0; i < outer + c->gen_param_count; ++i) {
        const uint32_t id = i < outer ? params[i].id : c->gen_params[i - outer].id;
        TcType *type = tc_subst_lookup(sub, id);
        type = type ? tc_unwrap_alias(ctx, tc_resolve(ctx, type)) : NULL;
        if (!type || type->kind == TC_TY_VAR || type->kind == TC_TY_ERROR) continue;
        const char *missing = NULL;
        if (plain_argument(ctx, c->rules, id, type, &missing) == TC_IMAGE_NO)
            return tc_arena_printf(&ctx->arena, "it requires that '%s' conform to '%s'", tc_ty_str(ctx, type), missing);
    }
    return NULL;
}

void tc_image_enter(TcContext *ctx, uint32_t owner, const TcGenParamInfo *own, uint32_t own_count, const TcImageRules *rules) {
    enter_owner(ctx, owner, own, own_count);
    ctx->body_rules = rules;
    for (uint32_t i = 0; rules && i < rules->count; ++i)
        if (rules->items[i].kind == SDK_REQ_SAME_TYPE) tc_body_equal(ctx, rules->items[i].subject, rules->items[i].other);
}

/* What the image says about one of its types. */
static TcImageAnswer image_states(TcContext *ctx, TcType *type, uint32_t tid, SdkDeclId id, SdkDeclId proto) {
    SdkConformance c;
    if (!sdk_find_conformance(ctx->opts.image, id, proto, &c) || c.is_unavailable) return TC_IMAGE_NO;
    TcImageAnswer there = conformance_reachable(ctx, &c);
    if (there == TC_IMAGE_NO || !c.is_conditional) return there;
    return all_of(there, holds_for(ctx, condition(ctx, c.decl, tid), type, tid));
}

/* What the program says about a type, its own or one of a library. */
static TcImageAnswer program_states(TcContext *ctx, TcType *type, uint32_t tid, uint32_t proto) {
    TcImageAnswer answer = TC_IMAGE_NO;
    if (is_global_actor(ctx->typedefs[tid].ast_decl)) {
        uint32_t def = tc_image_type_in(ctx, sv_from_cstr("_Concurrency"), sv_from_cstr("GlobalActor"));
        if (def != TC_NO_INDEX && set_has(ctx, def, proto)) return TC_IMAGE_YES;
    }
    for (uint32_t i = first_own_name(ctx, tid); i < ctx->typedefs[tid].inherit_count; ++i) {
        uint32_t def = inherit_def(ctx, ctx->typedefs[tid].inherits[i], ctx->typedefs[tid].inherit_tids, i);
        if (def == TC_NO_INDEX) {
            if (!sv_eq_cstr(ctx->typedefs[tid].inherits[i], "AnyObject")) answer = TC_IMAGE_UNKNOWN;
        } else if (ctx->typedefs[def].kind == TC_NOM_PROTOCOL && set_has(ctx, def, proto)) {
            return TC_IMAGE_YES;
        }
    }
    for (const TcConditionalConformance *c = ctx->typedefs[tid].conditional; c; c = c->next) {
        const uint32_t saved_file = ctx->cur_file;
        for (const SourceExtension *e = facts(ctx)->extensions[tid]; e; e = e->next) {
            if (&e->decl->as.type_decl.where_clause == c->where) {
                ctx->cur_file = e->file;
                break;
            }
        }
        uint32_t def = tc_image_named_def(ctx, c->protocol);
        TcImageAnswer holds = def == TC_NO_INDEX || !set_has(ctx, def, proto)
                                  ? TC_IMAGE_NO
                                  : clause_holds(ctx, c->where, type, tid);
        ctx->cur_file = saved_file;
        if (holds == TC_IMAGE_YES) return holds;
        if (holds == TC_IMAGE_UNKNOWN) answer = holds;
    }
    for (const SourceExtension *e = facts(ctx)->extensions[tid]; e; e = e->next) {
        const TcNameList names = extension_names(ctx, e->decl, e->file);
        const AstWhereClause *where = &e->decl->as.type_decl.where_clause;
        const uint32_t saved_file = ctx->cur_file;
        ctx->cur_file = e->file;
        for (uint32_t i = 0; i < names.count; ++i) {
            uint32_t def = inherit_def(ctx, names.items[i], names.tids, i);
            if (def == TC_NO_INDEX) answer = TC_IMAGE_UNKNOWN;
            if (def == TC_NO_INDEX || !set_has(ctx, def, proto)) continue;
            TcImageAnswer holds = where->req_count ? clause_holds(ctx, where, type, tid) : TC_IMAGE_YES;
            if (holds == TC_IMAGE_YES) {
                ctx->cur_file = saved_file;
                return holds;
            }
            if (holds == TC_IMAGE_UNKNOWN) answer = holds;
        }
        ctx->cur_file = saved_file;
    }
    return answer;
}

/* `@available(*, unavailable) extension T: P {}` */
static bool is_revoked(TcContext *ctx, uint32_t tid, uint32_t proto) {
    for (const SourceExtension *e = facts(ctx)->extensions[tid]; e; e = e->next) {
        if (!is_unavailable(&e->decl->attrs)) continue;
        const TcNameList names = extension_names(ctx, e->decl, e->file);
        const uint32_t saved_file = ctx->cur_file;
        ctx->cur_file = e->file;
        for (uint32_t i = 0; i < names.count; ++i) {
            if (inherit_def(ctx, names.items[i], names.tids, i) == proto) {
                ctx->cur_file = saved_file;
                return true;
            }
        }
        ctx->cur_file = saved_file;
    }
    return false;
}

static bool is_suppressed(const AstDecl *d, const char *name) {
    for (uint32_t i = 0; d && d->kind != DECL_TYPEALIAS && i < d->as.type_decl.inherit_count; ++i)
        if (suppresses(d->as.type_decl.inherits[i], name)) return true;
    return false;
}

static bool before_mode_6(const TcContext *ctx) { return ctx->opts.language_mode && ctx->opts.language_mode < 6u; }

/* What a value type stores, by itself or in a tuple. One that stores itself, also through others, cannot be sent; one
 * that holds itself in an array or an Optional can. */
static TcImageAnswer stored_type_conforms(TcContext *ctx, TcType *type, uint32_t proto) {
    struct TcImageFacts *f = facts(ctx);
    TcImageAnswer all = TC_IMAGE_YES;
    if (proto != f->sendable || !type) return conforms(ctx, type, proto);
    type = tc_unwrap_alias(ctx, tc_resolve(ctx, type));
    if (type->kind == TC_TY_TUPLE) {
        for (uint32_t i = 0; i < type->as.tuple.count; ++i)
            all = all_of(all, stored_type_conforms(ctx, type->as.tuple.elems[i].type, proto));
        return all;
    }
    const uint32_t tid = type->kind == TC_TY_NOMINAL ? type->as.nominal.type_def_idx : TC_NO_INDEX;
    const bool own = tid < ctx->typedef_count && ctx->typedefs[tid].ast_decl;
    const Storing *around = f->storing;
    for (const Storing *s = own ? around : NULL; s; s = s->around)
        if (s->tid == tid && program_states(ctx, type, tid, proto) == TC_IMAGE_NO) return TC_IMAGE_NO;
    if (!own) f->storing = NULL;
    ++f->stored;
    all = conforms(ctx, type, proto);
    --f->stored;
    f->storing = around;
    return all;
}

static TcImageAnswer look_at_stored_types(TcContext *ctx, uint32_t tid, uint32_t proto) {
    TcImageAnswer all = TC_IMAGE_YES;
    TcAside aside;
    struct TcImageFacts *f = facts(ctx);
    const Storing here = {.tid = tid, .around = f->storing};
    f->storing = &here;
    tc_step_aside(ctx, &aside);
    enter_owner(ctx, tid, NULL, 0);
    TcBodyScope bounds;
    uint32_t bound_owner = tid;
    (void)tc_enter_bounds(ctx, &bounds, ctx->cur_self_type, &bound_owner, NULL, NULL, 0, NULL);
    for (uint32_t i = 0; all != TC_IMAGE_NO && i < ctx->typedefs[tid].member_count; ++i) {
        TcMemberDef m = ctx->typedefs[tid].members[i];
        if (m.kind == TC_MEM_CASE) {
            for (uint32_t k = 0; k < m.param_count; ++k) all = all_of(all, stored_type_conforms(ctx, m.params[k].type, proto));
        } else if ((m.kind == TC_MEM_VAR || m.kind == TC_MEM_LET) && !m.is_static && !m.is_computed && m.type &&
                   ctx->typedefs[tid].kind != TC_NOM_ENUM) {
            const uint64_t mods = m.ast_decl ? m.ast_decl->mods : 0;
            if (proto == f->sendable && (mods & MOD_NONISOLATED) && (mods & MOD_UNSAFE)) continue; /* its author vouches for it */
            all = all_of(all, stored_type_conforms(ctx, m.type, proto));
        }
    }
    tc_leave_bounds(ctx, &bounds);
    tc_step_back(ctx, &aside);
    f->storing = here.around;
    return all;
}

/* A value type is as safe to send as what it stores.
 * Decided once for the declaration, whatever its arguments are. One that holds itself in an array can be sent if the rest
 * of it can; its bits are not all there is to it. */
static TcImageAnswer stored_types_conform(TcContext *ctx, uint32_t tid, uint32_t proto) {
    if (!ctx->members_entered) return TC_IMAGE_UNKNOWN;
    struct TcImageFacts *f = facts(ctx);
    const uint32_t key = tid * 2u + (proto == f->sendable);
    uint8_t answer = TC_IMAGE_UNKNOWN;
    const TcOnceState known = tc_once_known(ctx, &f->settling, key, &answer);
    if (known == TC_ONCE_AROUND) return proto == f->sendable ? TC_IMAGE_YES : TC_IMAGE_NO;
    if (known == TC_ONCE_KNOWN) return (TcImageAnswer)answer;
    const TcOnceStep step = tc_once_begin(ctx, &f->settling, key);
    const uint32_t depth = f->depth;
    f->depth = 0; /* every declaration is entered once, so this does not need the limit */
    const TcImageAnswer all = look_at_stored_types(ctx, tid, proto);
    f->depth = depth;
    tc_once_end(ctx, &f->settling, &step, (uint8_t)all,
                  all == TC_IMAGE_YES ? TC_ONCE_YES : all == TC_IMAGE_NO ? TC_ONCE_NO : TC_ONCE_UNKNOWN);
    return all;
}

static bool has_payload(const TcTypeDef *td) {
    for (uint32_t i = 0; i < td->member_count; ++i)
        if (td->members[i].kind == TC_MEM_CASE && td->members[i].param_count) return true;
    return false;
}

/* The access words of a type, or those of the extension of `outer` that it is written in. */
static uint64_t access_words(TcContext *ctx, const AstDecl *d, uint32_t outer) {
    const uint64_t words = MOD_PUBLIC | MOD_OPEN | MOD_PACKAGE | MOD_INTERNAL | MOD_FILEPRIVATE | MOD_PRIVATE;
    if ((d->mods & words) || outer == TC_NO_INDEX) return d->mods & words;
    for (const SourceExtension *e = facts(ctx)->extensions[outer]; e; e = e->next)
        for (uint32_t i = 0; (e->decl->mods & words) && i < e->decl->as.type_decl.member_count; ++i)
            if (e->decl->as.type_decl.members[i] == d) return e->decl->mods & words;
    return 0;
}

/* Users of a public type can only rely on what it states, unless it is frozen. */
static bool may_change(TcContext *ctx, uint32_t tid) {
    const AstDecl *d = ctx->typedefs[tid].ast_decl;
    StrView name = ctx->typedefs[tid].name;
    if (!d || has_attribute(&d->attrs, "@frozen")) return false;
    for (;;) {
        while (name.len && name.ptr[name.len - 1u] != '.') --name.len;
        uint32_t outer = name.len ? tc_find_typedef_idx(ctx, sv_make(name.ptr, --name.len)) : TC_NO_INDEX;
        if (d && !(access_words(ctx, d, outer) & (MOD_PUBLIC | MOD_OPEN)) && !has_attribute(&d->attrs, "@usableFromInline"))
            return false;
        if (!name.len) return true;
        d = outer != TC_NO_INDEX ? ctx->typedefs[outer].ast_decl : NULL;
    }
}

/* The global actor that a type belongs to: the one written before it, else that of its superclass or of a protocol that
 * its declaration itself names. NO as well where two protocols belong to different ones. */
static TcImageAnswer on_global_actor(TcContext *ctx, uint32_t tid, TcIsolation *actor) {
    const AstDecl *d = ctx->typedefs[tid].ast_decl;
    if (!d) {
        SdkDecl image;
        const SdkDeclId id = tc_image_id(ctx, tid);
        if (id == SDK_NONE || !sdk_decl(ctx->opts.image, id, &image)) return TC_IMAGE_UNKNOWN;
        if (!(image.flags & SDK_DECL_MAIN_ACTOR)) return TC_IMAGE_NO;
        *actor = (TcIsolation){.kind = TC_ISOLATION_GLOBAL_ACTOR, .actor = tc_main_actor(ctx)};
        return TC_IMAGE_YES;
    }
    if (tc_written_isolation(ctx, &d->attrs, d->mods, actor))
        return actor->kind == TC_ISOLATION_GLOBAL_ACTOR ? TC_IMAGE_YES : TC_IMAGE_NO;
    if (facts(ctx)->depth >= 48u) return TC_IMAGE_UNKNOWN; /* protocols that refine each other */
    ++facts(ctx)->depth;
    const TcNameList names = extension_names(ctx, d, ctx->typedefs[tid].file);
    TcImageAnswer answer = TC_IMAGE_NO;
    for (uint32_t i = 0; i < names.count; ++i) {
        const uint32_t def = inherit_def(ctx, names.items[i], names.tids, i);
        TcIsolation one = {0};
        if (def == TC_NO_INDEX || def == tid ||
            (ctx->typedefs[def].kind != TC_NOM_PROTOCOL && ctx->typedefs[def].kind != TC_NOM_CLASS)) continue;
        const TcImageAnswer its = on_global_actor(ctx, def, &one);
        if (its == TC_IMAGE_YES && ctx->typedefs[def].kind == TC_NOM_CLASS) {
            *actor = one;
            --facts(ctx)->depth;
            return its;
        }
        if (its == TC_IMAGE_YES && answer == TC_IMAGE_YES && !tc_same_actor(actor, &one)) {
            --facts(ctx)->depth;
            return TC_IMAGE_NO;
        }
        if (its == TC_IMAGE_YES) *actor = one;
        if (its != TC_IMAGE_NO && answer != TC_IMAGE_YES) answer = its;
    }
    --facts(ctx)->depth;
    return answer;
}

/* Only that actor can use what is inside. A class that says so itself must not have inherited anything from one that others
 * can use, but for the root of the classes of Objective-C, which holds nothing. One that has its actor from elsewhere is
 * not asked. */
static TcImageAnswer kept_by_actor(TcContext *ctx, uint32_t tid, uint32_t proto) {
    const AstDecl *d = ctx->typedefs[tid].ast_decl;
    TcIsolation actor = {0}, written;
    const TcImageAnswer answer = on_global_actor(ctx, tid, &actor);
    if (answer != TC_IMAGE_YES || ctx->typedefs[tid].kind != TC_NOM_CLASS || !tc_written_isolation(ctx, &d->attrs, d->mods, &written))
        return answer;
    TcType *super = tc_image_superclass(ctx, tc_build_owner_self_type(ctx, &ctx->typedefs[tid], tid), tid);
    if (!super) return answer;
    if (super->kind == TC_TY_ERROR) return TC_IMAGE_UNKNOWN;
    const uint32_t above = tc_get_type_def_for_type(ctx, super);
    if (above < ctx->typedef_count && tc_image_id(ctx, above) != SDK_NONE && !tc_image_superclass(ctx, super, above)) return answer;
    return all_of(answer, conforms(ctx, super, proto));
}

/* What a type of the program conforms to without saying so. */
static TcImageAnswer implied(TcContext *ctx, uint32_t tid, uint32_t proto) {
    const struct TcImageFacts *f = facts(ctx);
    const TcTypeDef *td = &ctx->typedefs[tid];
    bool value = td->kind == TC_NOM_STRUCT || td->kind == TC_NOM_ENUM;
    if (proto == f->copyable) return is_suppressed(td->ast_decl, "Copyable") ? TC_IMAGE_NO : TC_IMAGE_YES;
    if (proto == f->escapable) return is_suppressed(td->ast_decl, "Escapable") ? TC_IMAGE_NO : TC_IMAGE_YES;
    if (td->kind == TC_NOM_ENUM && !ctx->members_entered && (proto == f->equatable || proto == f->hashable)) return TC_IMAGE_UNKNOWN;
    if (td->kind == TC_NOM_ENUM && (proto == f->equatable || proto == f->hashable) && td->member_count && !has_payload(td))
        return TC_IMAGE_YES;
    if (td->kind == TC_NOM_ENUM && proto == f->raw && td->raw_type) return TC_IMAGE_YES;
    if (proto == f->sendable) {
        if (td->kind == TC_NOM_ACTOR) return TC_IMAGE_YES;
        if (td->ast_decl && is_suppressed(td->ast_decl, "Sendable")) return TC_IMAGE_NO;
        const TcImageAnswer kept = td->ast_decl ? kept_by_actor(ctx, tid, proto) : TC_IMAGE_NO;
        if (kept != TC_IMAGE_NO) return kept;
        if (!value || may_change(ctx, tid)) return TC_IMAGE_NO;
        return stored_types_conform(ctx, tid, proto);
    }
    if (proto == f->bitwise && value) return stored_types_conform(ctx, tid, proto);
    if (td->kind == TC_NOM_ACTOR && set_has(ctx, tid, proto)) return TC_IMAGE_YES;
    return TC_IMAGE_NO;
}

static TcImageAnswer own_conforms(TcContext *ctx, TcType *type, uint32_t tid, uint32_t proto) {
    if (is_revoked(ctx, tid, proto)) return TC_IMAGE_NO;
    SdkDeclId id = tc_image_id(ctx, tid), want = tc_image_id(ctx, proto);
    TcImageAnswer answer = program_states(ctx, type, tid, proto);
    if (answer == TC_IMAGE_YES) return answer;
    if (id != SDK_NONE) {
        TcImageAnswer stated = want != SDK_NONE ? image_states(ctx, type, tid, id, want) : TC_IMAGE_NO;
        return stated == TC_IMAGE_NO ? answer : stated;
    }
    if (!ctx->typedefs[tid].ast_decl && !ctx->typedefs[tid].is_from_rmod) return TC_IMAGE_UNKNOWN;
    TcImageAnswer own = implied(ctx, tid, proto);
    return own == TC_IMAGE_NO ? answer : own;
}

/* A conformance is stated once, at the highest class that has it. */
static TcImageAnswer nominal_conforms(TcContext *ctx, TcType *type, uint32_t proto) {
    /* The metatype of every declared type can be sent. */
    if (proto == facts(ctx)->metatype) return TC_IMAGE_YES;
    TcImageAnswer answer = TC_IMAGE_NO;
    for (unsigned guard = 0; type && guard < 64u; ++guard) {
        uint32_t tid = type->kind == TC_TY_ERROR ? TC_NO_INDEX : tc_get_type_def_for_type(ctx, type);
        if (tid >= ctx->typedef_count) return TC_IMAGE_UNKNOWN;
        TcImageAnswer own = own_conforms(ctx, type, tid, proto);
        if (own == TC_IMAGE_YES) return own;
        if (own == TC_IMAGE_UNKNOWN) answer = own;
        type = tc_image_superclass(ctx, type, tid);
    }
    return answer;
}

/* Conformance requirements are checked against the class that supplied
 * them. A subclass may use the same conformance with a different Self. */
TcType *tc_image_conformance_owner(TcContext *ctx, TcType *type, uint32_t proto) {
    for (uint32_t depth = 0; depth < 64u && type->kind == TC_TY_NOMINAL; ++depth) {
        TcType *super = tc_image_superclass(ctx, type, type->as.nominal.type_def_idx);
        if (!super || conforms(ctx, super, proto) != TC_IMAGE_YES) break;
        type = super;
    }
    return type;
}

static void add_path_of(TcContext *ctx, TcType *type, ProtoSet *set) {
    Path path;
    if (path_of(ctx, type, &path)) path_protocols(ctx, &path, path.count, set);
}

/* With Bound == C.Index, what is known about C.Index holds for Bound. */
static void add_equal_bounds(TcContext *ctx, TcType *type, ProtoSet *set) {
    const TcImageRules *rules = ctx->body_rules;
    TcType *same = tc_apply_body_eqs(ctx, type);
    for (uint32_t i = 0; rules && i < rules->count; ++i) {
        const TcImageRule *r = &rules->items[i];
        if (r->kind != SDK_REQ_SAME_TYPE || !r->subject || !r->other) continue;
        TcType *sides[2] = {r->subject, r->other};
        for (uint32_t k = 0; k < 2u; ++k)
            if ((sides[k]->kind == TC_TY_GEN_PARAM || is_self_of_protocol(ctx, sides[k])) &&
                tc_apply_body_eqs(ctx, sides[k]) == same) add_path_of(ctx, sides[k], set);
    }
    /* The equalities that the program writes. */
    for (uint32_t i = 0; same->kind == TC_TY_GEN_PARAM && i < ctx->body_eq_count; ++i) {
        TcType side = {.kind = TC_TY_GEN_PARAM, .as.gen_param.id = ctx->body_eqs[i].gen_id};
        TcType *to = tc_apply_body_eqs(ctx, &side);
        if (to->kind == TC_TY_GEN_PARAM && to->as.gen_param.id == same->as.gen_param.id) add_path_of(ctx, &side, set);
    }
}

/* Image rules describe the enclosing type. In a source extension its parameters
 * regain the implicit requirements unless the extension suppresses them again. */
static bool param_suppresses(TcContext *ctx, TcType *type, SdkRequirementKind kind) {
    if (type->kind == TC_TY_GEN_PARAM && !tc_image_in_aside(ctx)) {
        const char *name = kind == SDK_REQ_NOT_COPYABLE ? "Copyable" : "Escapable";
        const uint32_t id = type->as.gen_param.id;
        const AstWhereClause *where = ctx->self_where;
        if (where && ctx->cur_owner_idx < ctx->typedef_count) {
            const TcTypeDef *td = &ctx->typedefs[ctx->cur_owner_idx];
            for (uint32_t i = 0; i < td->gen_param_count; ++i) {
                if (td->gen_params[i].id != id) continue;
                for (uint32_t k = 0; k < where->req_count; ++k) {
                    const AstGenericReq *r = &where->reqs[k];
                    if (r->kind == REQ_CONFORM && r->lhs && r->lhs->kind == TYPE_NAMED && !r->lhs->as.named.base &&
                        sv_eq(r->lhs->as.named.name.name, td->gen_params[i].name) && suppresses(r->rhs, name)) return true;
                }
                return false;
            }
        }
        for (uint32_t i = ctx->active_gen_count; i; --i) {
            const TcGenParamInfo *g = &ctx->active_gens[i - 1u];
            if (g->id == id && suppresses(g->constraint, name)) return true;
        }
    }
    uint32_t at = 0;
    return body_rule(ctx, type, kind, &at) != NULL;
}

static TcImageAnswer param_conforms(TcContext *ctx, TcType *type, uint32_t proto) {
    const struct TcImageFacts *f = facts(ctx);
    Path path;
    ProtoSet set = {0};
    if (proto == f->copyable || proto == f->escapable) {
        SdkRequirementKind kind = proto == f->copyable ? SDK_REQ_NOT_COPYABLE : SDK_REQ_NOT_ESCAPABLE;
        return param_suppresses(ctx, type, kind) ? TC_IMAGE_NO : TC_IMAGE_YES;
    }
    if (!path_of(ctx, type, &path)) return TC_IMAGE_UNKNOWN;
    path_protocols(ctx, &path, path.count, &set);
    if (has_def(set.tids, set.count, proto)) return TC_IMAGE_YES;
    const ProtoSet *all = all_protocols(ctx, type, &path);
    if (has_def(all->tids, all->count, proto)) return TC_IMAGE_YES;
    return all->unknown ? TC_IMAGE_UNKNOWN : TC_IMAGE_NO;
}

/* A Swift-source @objc protocol without static/init requirements needs no witness table, so its existential conforms. */
static bool source_objc_self_conforms(TcContext *ctx, uint32_t proto) {
    if (proto >= ctx->typedef_count) return false;
    const TcTypeDef *td = &ctx->typedefs[proto];
    if (td->kind != TC_NOM_PROTOCOL || !td->ast_decl) return false;
    bool has_objc = false;
    for (uint32_t i = 0; i < td->ast_decl->attrs.count; ++i)
        if (sv_eq_cstr(td->ast_decl->attrs.items[i].name, "@objc")) has_objc = true;
    if (!has_objc) return false;
    for (uint32_t i = 0; i < td->ast_decl->as.type_decl.member_count; ++i) {
        const AstDecl *md = td->ast_decl->as.type_decl.members[i];
        if (!md) continue;
        if (md->kind == DECL_INIT) return false;
        if ((md->kind == DECL_FUNC || md->kind == DECL_VAR || md->kind == DECL_LET || md->kind == DECL_SUBSCRIPT) &&
            (md->mods & (MOD_STATIC | MOD_CLASS))) return false;
    }
    const ProtoSet *bases = protocols_of(ctx, proto);
    for (uint32_t i = 0; i < bases->count; ++i) {
        if (bases->tids[i] == proto) continue;
        const TcTypeDef *bd = &ctx->typedefs[bases->tids[i]];
        if (bd->kind != TC_NOM_PROTOCOL) continue;
        if (sv_eq_cstr(bd->name, "Sendable") || sv_eq_cstr(bd->name, "Copyable") ||
            sv_eq_cstr(bd->name, "Escapable") || sv_eq_cstr(bd->name, "AnyObject")) continue;
        SdkForeign bf;
        SdkDeclId bid = tc_image_id(ctx, bases->tids[i]);
        if (bid != SDK_NONE && sdk_foreign(ctx->opts.image, bid, &bf) && bf.kind == SDK_FOREIGN_OBJC_PROTOCOL) continue;
        if (!source_objc_self_conforms(ctx, bases->tids[i])) return false;
    }
    return true;
}

/* A value of `any P` conforms to P only for a few protocols; one of `some P` always does. */
static TcImageAnswer boxed_conforms(TcContext *ctx, TcType *type, uint32_t proto) {
    const struct TcImageFacts *f = facts(ctx);
    if ((proto == f->sendable || proto == f->metatype) && (type->exist & TC_EXIST_SENDABLE)) return TC_IMAGE_YES;
    if (proto == f->copyable || proto == f->escapable)
        return type->exist & TC_EXIST_SUPPRESSED ? TC_IMAGE_UNKNOWN : TC_IMAGE_YES;
    if (type->kind == TC_TY_ANY) return proto == f->metatype ? TC_IMAGE_YES : TC_IMAGE_NO;
    /* `where Self: Sendable` is no part of the definition that stands for Self. A value of `any P` can be of another type. */
    if (!type->exist && sv_eq_cstr(type->as.nominal.name, "Self") && !type->as.nominal.module.len &&
        ((ctx->self_sendable && (proto == f->sendable || proto == f->metatype)) ||
         (ctx->self_sendable_metatype && proto == f->metatype))) return TC_IMAGE_YES;
    if (is_self_of_protocol(ctx, type)) return param_conforms(ctx, type, proto);
    uint32_t tid = type->as.nominal.type_def_idx;
    if (!set_has(ctx, tid, proto)) return protocols_of(ctx, tid)->unknown ? TC_IMAGE_UNKNOWN : TC_IMAGE_NO;
    if (type->opaque || proto == f->sendable || proto == f->metatype || (proto == f->error && tid == proto)) return TC_IMAGE_YES;
    SdkForeign foreign;
    SdkDeclId id = tc_image_id(ctx, proto);
    if (id != SDK_NONE && sdk_foreign(ctx->opts.image, id, &foreign) && foreign.kind == SDK_FOREIGN_OBJC_PROTOCOL) return TC_IMAGE_YES;
    if (source_objc_self_conforms(ctx, proto)) return TC_IMAGE_YES;
    return TC_IMAGE_NO;
}

/* The one definition for all that is known of a parameter: P, or P & Q. */
static uint32_t composed_bound(TcContext *ctx, TcType *param, const ProtoSet *set) {
    uint32_t parts[16], n = 0;
    bool unknown = false;
    TcType *class = param ? class_bound(ctx, param, &unknown) : NULL;
    if (class && class->kind == TC_TY_NOMINAL) parts[n++] = class->as.nominal.type_def_idx;
    for (uint32_t i = 0; i < set->count && n < 16u; ++i) {
        bool implied = false;
        for (uint32_t k = 0; !implied && k < set->count; ++k)
            implied = k != i && set_has(ctx, set->tids[k], set->tids[i]);
        for (uint32_t k = 0; !implied && k < n; ++k) implied = parts[k] == set->tids[i] || set_has(ctx, parts[k], set->tids[i]);
        if (!implied) parts[n++] = set->tids[i];
    }
    return tc_composed_typedef(ctx, parts, n);
}

uint32_t tc_image_param_def(TcContext *ctx, TcType *param) {
    Path path;
    if (!path_of(ctx, param, &path)) return TC_NO_INDEX;
    return composed_bound(ctx, param, all_protocols(ctx, param, &path));
}

static TcType *self_rule(TcContext *ctx, TcType *type, SdkRequirementKind kind) {
    if (!type || type->kind != TC_TY_NOMINAL || !ctx->body_rules || !is_self_of_protocol(ctx, type)) return NULL;
    uint32_t at = 0;
    const TcImageRule *r = body_rule(ctx, type, kind, &at);
    return r ? r->other : NULL;
}

TcType *tc_image_fixed_self(TcContext *ctx, TcType *type) { return self_rule(ctx, type, SDK_REQ_SAME_TYPE); }

TcType *tc_image_self_class(TcContext *ctx, TcType *type) { return self_rule(ctx, type, SDK_REQ_SUPERCLASS); }

uint32_t tc_image_self_def(TcContext *ctx, TcType *type) {
    uint32_t at = 0;
    if (!type || type->kind != TC_TY_NOMINAL || !ctx->body_rules || !is_self_of_protocol(ctx, type)) return TC_NO_INDEX;
    /* Every protocol member has the first rule, Self: P. */
    uint32_t extra = 0;
    for (const TcImageRule *r; (r = body_rule(ctx, type, SDK_REQ_CONFORMS, &at));)
        extra += r->def != type->as.nominal.type_def_idx;
    at = 0;
    if (!extra && !body_rule(ctx, type, SDK_REQ_SUPERCLASS, &at)) return TC_NO_INDEX;
    return tc_image_param_def(ctx, type);
}

/* Tuples, functions and metatypes conform to nothing but the marker protocols. */
static TcImageAnswer structure_conforms(TcContext *ctx, TcType *type, uint32_t proto) {
    const struct TcImageFacts *f = facts(ctx);
    if (proto != f->copyable && proto != f->escapable && proto != f->sendable && proto != f->bitwise && proto != f->metatype)
        return TC_IMAGE_NO;
    if (proto == f->metatype) return TC_IMAGE_YES;
    TcImageAnswer all = TC_IMAGE_YES;
    if (type->kind == TC_TY_TUPLE)
        for (uint32_t i = 0; i < type->as.tuple.count; ++i) all = all_of(all, conforms(ctx, type->as.tuple.elems[i].type, proto));
    if (type->kind == TC_TY_FUNC && (proto == f->sendable || proto == f->bitwise)) {
        if (proto == f->sendable && f->stored && before_mode_6(ctx)) return TC_IMAGE_YES; /* it would only be warned about */
        const bool on_actor = type->as.func.is_main_actor || type->as.func.global_actor;
        return proto == f->sendable && (type->as.func.is_sendable || type->as.func.convention == TC_CONVENTION_C ||
                                         (on_actor && !before_mode_6(ctx))) ? TC_IMAGE_YES : TC_IMAGE_NO;
    }
    return all;
}

static TcImageAnswer conforms(TcContext *ctx, TcType *type, uint32_t proto) {
    struct TcImageFacts *f = facts(ctx);
    if (!type || proto >= ctx->typedef_count || f->depth >= 48u) return TC_IMAGE_UNKNOWN;
    type = tc_unwrap_alias(ctx, tc_resolve(ctx, type));
    if (type->kind == TC_TY_GEN_PARAM) type = tc_apply_body_eqs(ctx, type);
    if (ctx->typedefs[proto].kind == TC_NOM_TYPEALIAS) {
        TcType *target = tc_image_id(ctx, proto) != SDK_NONE ? tc_image_alias_target(ctx, proto) : tc_alias_target(ctx, proto);
        target = target ? tc_unwrap_alias(ctx, tc_resolve(ctx, target)) : NULL;
        uint32_t target_def = target && target->kind == TC_TY_NOMINAL ? target->as.nominal.type_def_idx : TC_NO_INDEX;
        if (target_def != TC_NO_INDEX && target_def != proto) {
            ++f->depth;
            TcImageAnswer answer = conforms(ctx, type, target_def);
            --f->depth;
            return answer;
        }
    }
    if (ctx->typedefs[proto].kind == TC_NOM_CLASS)
        return type->kind == TC_TY_ERROR || type->kind == TC_TY_VAR ? TC_IMAGE_UNKNOWN : superclass_state(ctx, type, proto, NULL);
    /* `P & Q` as a bound. */
    if (ctx->typedefs[proto].part_count) {
        TcImageAnswer all = TC_IMAGE_YES;
        for (uint32_t i = 0; i < ctx->typedefs[proto].part_count; ++i)
            all = all_of(all, conforms(ctx, type, ctx->typedefs[proto].parts[i]->as.nominal.type_def_idx));
        return all;
    }
    ++f->depth;
    TcImageAnswer answer = TC_IMAGE_UNKNOWN;
    switch (type->kind) {
        case TC_TY_ERROR: case TC_TY_VAR: break;
        case TC_TY_GEN_PARAM: answer = param_conforms(ctx, type, proto); break;
        case TC_TY_TUPLE: case TC_TY_FUNC: case TC_TY_METATYPE: answer = structure_conforms(ctx, type, proto); break;
        case TC_TY_ANY: answer = boxed_conforms(ctx, type, proto); break;
        case TC_TY_PRIM:
            answer = type->as.prim == TC_PRIM_VOID ? structure_conforms(ctx, type, proto) : nominal_conforms(ctx, type, proto);
            break;
        case TC_TY_NOMINAL:
            if (type->as.nominal.type_def_idx < ctx->typedef_count &&
                ctx->typedefs[type->as.nominal.type_def_idx].kind == TC_NOM_PROTOCOL) {
                answer = boxed_conforms(ctx, type, proto);
                break;
            }
            /* fall through */
        default: answer = nominal_conforms(ctx, type, proto); break;
    }
    --f->depth;
    return answer;
}

TcImageAnswer tc_image_conforms(TcContext *ctx, TcType *type, SdkDeclId protocol) {
    if (!ctx->opts.image) return TC_IMAGE_UNKNOWN;
    return conforms(ctx, type, tc_image_typedef(ctx, protocol));
}

const AstWhereClause *tc_image_stated_where(TcContext *ctx, uint32_t tid, uint32_t proto) {
    const AstWhereClause *where = NULL;
    SdkDeclId id = tc_image_id(ctx, tid), want = tc_image_id(ctx, proto);
    SdkIds all = id != SDK_NONE ? sdk_all_protocols(ctx->opts.image, id) : (SdkIds){0};
    for (uint32_t i = 0; i < all.count; ++i)
        if (all.ids[i] == want) return NULL;
    for (uint32_t i = first_own_name(ctx, tid); i < ctx->typedefs[tid].inherit_count; ++i) {
        uint32_t def = inherit_def(ctx, ctx->typedefs[tid].inherits[i], ctx->typedefs[tid].inherit_tids, i);
        if (def != TC_NO_INDEX && set_has(ctx, def, proto)) return NULL;
    }
    for (const TcConditionalConformance *c = ctx->typedefs[tid].conditional; c && !where; c = c->next) {
        uint32_t def = tc_image_named_def(ctx, c->protocol);
        if (def != TC_NO_INDEX && set_has(ctx, def, proto)) where = c->where;
    }
    return where;
}

static TcType *element_from_rules(TcContext *ctx, uint32_t array_tid, const TcImageRules *rules) {
    if (!rules || !ctx->typedefs[array_tid].gen_param_count) return NULL;
    uint32_t elem_id = ctx->typedefs[array_tid].gen_params[0].id;
    TcType *found = NULL;
    for (uint32_t i = 0; i < rules->count; ++i) {
        const TcImageRule *r = &rules->items[i];
        if (r->kind != SDK_REQ_SAME_TYPE || !r->subject || !r->other) continue;
        TcType *a = tc_unwrap_alias(ctx, tc_resolve(ctx, r->subject));
        TcType *b = tc_unwrap_alias(ctx, tc_resolve(ctx, r->other));
        TcType *cand = NULL;
        if (a->kind == TC_TY_GEN_PARAM && a->as.gen_param.id == elem_id) cand = b;
        else if (b->kind == TC_TY_GEN_PARAM && b->as.gen_param.id == elem_id) cand = a;
        if (!cand || cand->kind == TC_TY_GEN_PARAM || cand->kind == TC_TY_VAR || cand->kind == TC_TY_ERROR) continue;
        if (found && !tc_type_same(ctx, found, cand)) return NULL;
        found = cand;
    }
    return found;
}

static bool merge_array_element(TcContext *ctx, TcType **found, TcType *elem) {
    if (!elem) return true;
    if (*found && !tc_type_same(ctx, *found, elem)) return false;
    *found = elem;
    return true;
}

TcType *tc_image_array_element(TcContext *ctx, uint32_t proto) {
    if (!ctx->opts.image || proto >= ctx->typedef_count || ctx->typedefs[proto].kind != TC_NOM_PROTOCOL) return NULL;
    uint32_t array_tid = tc_image_type_in(ctx, sv_from_cstr("Swift"), sv_from_cstr("Array"));
    if (array_tid == TC_NO_INDEX) return NULL;
    SdkDeclId array_id = tc_image_id(ctx, array_tid);
    SdkDeclId proto_id = tc_image_id(ctx, proto);
    TcType *found = NULL;
    if (array_id != SDK_NONE && proto_id != SDK_NONE) {
        SdkConformance c;
        SdkDecl by, own, of;
        if (sdk_find_conformance(ctx->opts.image, array_id, proto_id, &c) && !c.is_unavailable) {
            bool visible = true;
            if (sdk_decl(ctx->opts.image, c.decl, &by) && sdk_decl(ctx->opts.image, array_id, &own) &&
                sdk_decl(ctx->opts.image, proto_id, &of) && by.module != own.module && by.module != of.module)
                visible = tc_image_reads_module(ctx, by.module) != TC_IMAGE_NO;
            if (visible) {
                if (!c.is_conditional) return NULL;
                if (!merge_array_element(ctx, &found, element_from_rules(ctx, array_tid, condition(ctx, c.decl, array_tid))))
                    return NULL;
            }
        }
    }
    for (const TcConditionalConformance *c = ctx->typedefs[array_tid].conditional; c; c = c->next) {
        uint32_t def = tc_image_named_def(ctx, c->protocol);
        if (def == TC_NO_INDEX || !set_has(ctx, def, proto)) continue;
        if (!merge_array_element(ctx, &found, element_from_rules(ctx, array_tid, clause_rules(ctx, c->where, array_tid))))
            return NULL;
    }
    for (const SourceExtension *e = facts(ctx)->extensions[array_tid]; e; e = e->next) {
        const TcNameList names = extension_names(ctx, e->decl, e->file);
        const AstWhereClause *where = &e->decl->as.type_decl.where_clause;
        const uint32_t saved_file = ctx->cur_file;
        ctx->cur_file = e->file;
        for (uint32_t i = 0; i < names.count; ++i) {
            uint32_t def = inherit_def(ctx, names.items[i], names.tids, i);
            if (def == TC_NO_INDEX || !set_has(ctx, def, proto)) continue;
            if (!where->req_count) {
                ctx->cur_file = saved_file;
                return NULL;
            }
            if (!merge_array_element(ctx, &found, element_from_rules(ctx, array_tid, clause_rules(ctx, where, array_tid)))) {
                ctx->cur_file = saved_file;
                return NULL;
            }
        }
        ctx->cur_file = saved_file;
    }
    return found;
}

uint32_t tc_image_protocols(TcContext *ctx, uint32_t tid, const uint32_t **out, bool *unknown) {
    if (tid >= ctx->typedef_count) {
        *out = NULL;
        *unknown = true;
        return 0;
    }
    const ProtoSet *set = protocols_of(ctx, tid);
    *out = set->tids;
    *unknown = set->unknown;
    return set->count;
}

/* ---- Names of types inside a type ---- */

bool tc_image_requires(TcContext *ctx, uint32_t tid, StrView name) {
    return tid < ctx->typedef_count && declares_member_type(ctx, tid, name);
}

static TcImageAnswer type_in_protocol(TcContext *ctx, uint32_t proto, StrView name, bool aliases, TcNameRef *out) {
    TcAssociated *a = tc_image_associated(ctx, proto, name);
    if (a) {
        out->decl = a->decl;
        TcType *settled = aliases ? NULL : tc_image_project(ctx, tc_image_self(ctx, proto), name);
        out->alias = aliases ? NULL : settled && settled->kind != TC_TY_ERROR ? settled : a->type;
    } else {
        out->alias = protocol_alias(ctx, protocols_of(ctx, proto), name, tc_image_self(ctx, proto));
    }
    if (out->alias) return TC_IMAGE_YES;
    return ctx->typedefs[proto].ast_decl && tc_image_id(ctx, proto) == SDK_NONE ? TC_IMAGE_NO : TC_IMAGE_UNKNOWN;
}

/* YES: `out` says what the name is. UNKNOWN: there is no such type, and no need to look on.
 * NO: the type is one of the program, so its clauses decide. */
TcImageAnswer tc_image_nested_type(TcContext *ctx, uint32_t tid, StrView name, bool aliases, TcNameRef *out) {
    if (ctx->typedefs[tid].kind == TC_NOM_PROTOCOL) return type_in_protocol(ctx, tid, name, aliases, out);
    SdkDeclId id = tc_image_id(ctx, tid);
    if (id == SDK_NONE) return TC_IMAGE_NO;
    SdkIds supers = sdk_superclasses(ctx->opts.image, id);
    for (uint32_t s = 0; s <= supers.count; ++s) {
        const SdkDeclId in = s ? supers.ids[s - 1u] : id;
        SdkIds ids = sdk_members(ctx->opts.image, in, name);
        for (uint32_t i = 0; i < ids.count; ++i) {
            if (!tc_image_sees_member(ctx, in, ids.ids[i])) continue;
            uint32_t inner = tc_image_typedef(ctx, ids.ids[i]);
            if (inner == TC_NO_INDEX) continue;
            if (ctx->typedefs[inner].kind == TC_NOM_TYPEALIAS) (void)tc_image_alias_target(ctx, inner);
            out->tid = inner;
            return TC_IMAGE_YES;
        }
    }
    out->alias = tc_image_project(ctx, tc_build_owner_self_type(ctx, &ctx->typedefs[tid], tid), name);
    return out->alias ? TC_IMAGE_YES : TC_IMAGE_UNKNOWN;
}

/* ---- Questions by name, from the older parts of the checker ---- */

/* A protocol that cannot be found, or an answer that is not known, makes the file refused. */
static bool settle(TcContext *ctx, TcImageAnswer answer) {
    if (answer == TC_IMAGE_UNKNOWN) (void)tc_mk_unknown(ctx);
    return answer != TC_IMAGE_NO;
}

bool tc_image_conforms_to_def(TcContext *ctx, TcType *type, uint32_t def) {
    type = tc_unwrap_alias(ctx, tc_resolve(ctx, type));
    if (def == TC_NO_INDEX || def >= ctx->typedef_count) return settle(ctx, TC_IMAGE_UNKNOWN);
    if (ctx->typedefs[def].kind == TC_NOM_CLASS) return settle(ctx, superclass_state(ctx, type, def, NULL));
    return settle(ctx, conforms(ctx, type, def));
}

bool tc_image_conforms_to(TcContext *ctx, TcType *type, StrView protocol) {
    type = tc_unwrap_alias(ctx, tc_resolve(ctx, type));
    if (sv_eq_cstr(protocol, "AnyObject")) return settle(ctx, is_class(ctx, type));
    uint32_t def = tc_image_named_def(ctx, protocol);
    /* `T: C & P` names a class in the same place. */
    return tc_image_conforms_to_def(ctx, type, def);
}

bool tc_excuses_sendable(const TcContext *ctx) {
    return ctx->opts.image && !ctx->comparing &&
           (ctx->silent || ctx->legacy_setter || (ctx->opts.language_mode && ctx->opts.language_mode < 6u));
}

bool tc_excuses(TcContext *ctx, uint32_t protocol) {
    return tc_excuses_sendable(ctx) && protocol != TC_NO_INDEX &&
           (protocol == facts(ctx)->sendable || protocol == facts(ctx)->metatype);
}

/* Whether the type is, inherits from or refines what the name means, for all its arguments. */
bool tc_image_is_kind_of_def(TcContext *ctx, uint32_t tid, uint32_t def) {
    if (def == TC_NO_INDEX) return settle(ctx, TC_IMAGE_UNKNOWN);
    if (def == tid) return true;
    TcType *self = tc_build_owner_self_type(ctx, &ctx->typedefs[tid], tid);
    if (ctx->typedefs[def].kind == TC_NOM_CLASS) return settle(ctx, superclass_state(ctx, self, def, NULL));
    if (ctx->typedefs[tid].kind == TC_NOM_PROTOCOL) {
        for (uint32_t i = 0; i < ctx->typedefs[def].part_count; ++i)
            if (!set_has(ctx, tid, ctx->typedefs[def].parts[i]->as.nominal.type_def_idx)) return false;
        return ctx->typedefs[def].part_count || set_has(ctx, tid, def);
    }
    return ctx->typedefs[def].kind == TC_NOM_PROTOCOL && settle(ctx, conforms(ctx, self, def));
}

bool tc_image_is_kind_of(TcContext *ctx, uint32_t tid, StrView name) {
    if (sv_eq_cstr(name, "AnyObject"))
        return ctx->typedefs[tid].kind == TC_NOM_CLASS || ctx->typedefs[tid].kind == TC_NOM_ACTOR;
    return tc_image_is_kind_of_def(ctx, tid, tc_image_named_def(ctx, name));
}
