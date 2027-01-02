#define _POSIX_C_SOURCE 200809L

#include "typecheck_image.h"
#include "avail_words.h"

/* From a declaration of the SDK image to an entry of the checker. See typecheck_image.h. */

typedef struct TcImageAccess {
    SdkDeclId id;
    SdkModuleId module;            /* TC_NO_INDEX if unavailable to this compilation */
} TcImageAccess;

struct TcImage {
    SdkImage *sdk;
    uint32_t *types;               /* entry in the type table + 1, by id */
    const TcMemberDef **members;   /* by id */
    TcSymbol **symbols;            /* by id */
    uint32_t count;
    /* What the imports name, and all that is there because a module of the build brought it in. */
    struct { SdkScope *scope; uint32_t imports; } named, loaded;
    TcImageAccess access[1024];         /* declarations can be checked under many different imports */
    SdkScope **by_file;            /* per own file, under MemberImportVisibility */
    uint32_t by_file_count, by_file_imports, aside_depth;
    bool *read;                    /* by module: read for this program; see tc_image_reads_module */
    uint32_t read_for;
    SdkModuleId inside;            /* opts.inside, or SDK_NONE */
    TcScope functions;             /* owns the symbols; never searched */
    void *operators;
};

/* ---- The image and what a file can see ---- */

static void find_builtin_types(TcContext *ctx);

static struct TcImage *reader(const TcContext *ctx) { return ctx->image; }

static struct TcImage *open_reader(TcContext *ctx) {
    if (ctx->image || !ctx->opts.image) return ctx->image;
    struct TcImage *im = calloc(1, sizeof(*im));
    if (!im) abort();
    im->sdk = ctx->opts.image;
    im->count = sdk_decl_count(im->sdk) + 1u;
    /* Pages that nothing touches cost nothing. */
    im->types = calloc(im->count, sizeof(*im->types));
    im->members = calloc(im->count, sizeof(*im->members));
    im->symbols = calloc(im->count, sizeof(*im->symbols));
    if (!im->types || !im->members || !im->symbols) abort();
    ctx->image = im;
    if (ctx->opts.inside) im->inside = sdk_find_module(im->sdk, sv_from_cstr(ctx->opts.inside));
    find_builtin_types(ctx);
    return im;
}

SdkImage *tc_image(const TcContext *ctx) { return ctx->opts.image; }

void **tc_image_operator_tables(TcContext *ctx) { return &open_reader(ctx)->operators; }

void tc_image_free(TcContext *ctx) {
    struct TcImage *im = ctx->image;
    if (!im) return;
    sdk_scope_free(im->named.scope);
    sdk_scope_free(im->loaded.scope);
    for (uint32_t i = 0; i < im->by_file_count; ++i) sdk_scope_free(im->by_file[i]);
    free(im->by_file);
    free(im->read);
    free(im->types);
    free(im->members);
    free(im->symbols);
    free(im);
    ctx->image = NULL;
}

/* `import struct M.S` and `import M.Sub` name M first. */
static StrView module_of_import(StrView path) {
    for (uint32_t i = 0; i < path.len; ++i)
        if (path.ptr[i] == '.') return sv_make(path.ptr, i);
    return path;
}

static void push_sdk_id(SdkModuleId **ids, uint32_t *n, uint32_t *cap, SdkModuleId id) {
    if (id == SDK_NONE) return;
    if (*n == *cap) {
        *cap = *cap ? *cap * 2u : 16u;
        *ids = realloc(*ids, sizeof(**ids) * *cap);
        if (!*ids) abort();
    }
    (*ids)[(*n)++] = id;
}

/* Adds any SDK module named by `path`, plus SDK modules transitively re-exported by a build module that `path` names. */
static void add_exported_sdk(const TcContext *ctx, const struct TcImage *im, StrView path, bool *seen,
                             SdkModuleId **ids, uint32_t *n, uint32_t *cap) {
    /* A source module can take precedence over a library beside the SDK. Its own re-exports
     * still count, but importing it does not import another library of the same name. */
    const StrView top = module_of_import(path);
    const TcModule *local = tc_source_module(ctx, top);
    if (!local || local->source.from_c) {
        SdkModuleId m = sdk_find_module(im->sdk, path);
        if (m == SDK_NONE) m = sdk_find_module(im->sdk, top);
        if (m != SDK_NONE) push_sdk_id(ids, n, cap, m);
    }
    for (uint32_t i = 0; i < ctx->module_count; ++i) {
        if (seen[i] || !tc_path_names(path, ctx->modules[i].source.name)) continue;
        seen[i] = true;
        const TcSourceModule *mod = &ctx->modules[i].source;
        for (size_t f = 0; f < mod->file_count; ++f) {
            for (uint32_t k = 0; mod->files[f] && k < mod->files[f]->decl_count; ++k) {
                const AstDecl *d = mod->files[f]->decls[k];
                if (d && d->kind == DECL_IMPORT && tc_exports_again(d))
                    add_exported_sdk(ctx, im, d->as.import_decl.path, seen, ids, n, cap);
            }
        }
    }
}

static const SdkScope *visible_modules(TcContext *ctx, bool loaded) {
    struct TcImage *im = open_reader(ctx);
    SdkScope **scope = loaded ? &im->loaded.scope : &im->named.scope;
    uint32_t *made_for = loaded ? &im->loaded.imports : &im->named.imports;
    if (*scope && *made_for == tc_import_key(ctx)) return *scope;
    /* A body of a library sees what the interface of its module imports, which a program that imports the module does not. */
    SdkModule own = {0};
    if (im->inside != SDK_NONE && !sdk_module(im->sdk, im->inside, &own)) own = (SdkModule){0};
    SdkModuleId *ids = NULL;
    uint32_t n = 0, cap = 0;
    bool *seen = calloc(ctx->module_count + 1u, sizeof(*seen));
    if (!seen) abort();
    push_sdk_id(&ids, &n, &cap, im->inside);
    for (uint32_t i = 0; i < own.imports.count; ++i) push_sdk_id(&ids, &n, &cap, own.imports.ids[i]);
    for (uint32_t i = 0; i < ctx->import_count; ++i) add_exported_sdk(ctx, im, ctx->imports[i], seen, &ids, &n, &cap);
    for (uint32_t i = 0; i < ctx->module_count; ++i)
        if (ctx->modules[i].source.everywhere) add_exported_sdk(ctx, im, ctx->modules[i].source.name, seen, &ids, &n, &cap);
    for (uint32_t i = 0; loaded && i < ctx->module_count; ++i)
        if (ctx->modules[i].ordered)
            for (uint32_t k = 0; k < ctx->modules[i].import_count; ++k)
                add_exported_sdk(ctx, im, ctx->modules[i].imports[k], seen, &ids, &n, &cap);
    sdk_scope_free(*scope);
    *scope = sdk_scope_create(im->sdk, ids, n);
    free(ids);
    free(seen);
    if (!*scope) abort();
    *made_for = tc_import_key(ctx);
    return *scope;
}

/* What one own file sees under MemberImportVisibility: its own imports, sibling @_exported imports, and bridging header. */
static const SdkScope *file_modules(TcContext *ctx, uint32_t file) {
    struct TcImage *im = open_reader(ctx);
    const uint32_t key = tc_import_key(ctx);
    if (im->by_file && (im->by_file_imports != key || im->by_file_count < ctx->own_file_count)) {
        for (uint32_t i = 0; i < im->by_file_count; ++i) sdk_scope_free(im->by_file[i]);
        free(im->by_file);
        im->by_file = NULL;
        im->by_file_count = 0;
    }
    if (!im->by_file) {
        im->by_file = calloc(ctx->own_file_count, sizeof(*im->by_file));
        if (!im->by_file) abort();
        im->by_file_count = (uint32_t)ctx->own_file_count;
        im->by_file_imports = key;
    }
    if (!im->by_file[file]) {
        SdkModule own = {0};
        if (im->inside != SDK_NONE && !sdk_module(im->sdk, im->inside, &own)) own = (SdkModule){0};
        SdkModuleId *ids = NULL;
        uint32_t n = 0, cap = 0;
        bool *seen = calloc(ctx->module_count + 1u, sizeof(*seen));
        if (!seen) abort();
        push_sdk_id(&ids, &n, &cap, im->inside);
        for (uint32_t i = 0; i < own.imports.count; ++i) push_sdk_id(&ids, &n, &cap, own.imports.ids[i]);
        for (uint32_t i = 0; i < ctx->module_count; ++i)
            if (ctx->modules[i].source.everywhere) add_exported_sdk(ctx, im, ctx->modules[i].source.name, seen, &ids, &n, &cap);
        for (size_t i = 0; i < ctx->own_file_count; ++i) {
            const SourceFile *f = ctx->own_files[i];
            for (uint32_t k = 0; f && k < f->decl_count; ++k) {
                const AstDecl *d = f->decls[k];
                if (d && d->kind == DECL_IMPORT && (i == file || tc_exports_again(d)))
                    add_exported_sdk(ctx, im, d->as.import_decl.path, seen, &ids, &n, &cap);
            }
        }
        im->by_file[file] = sdk_scope_create(im->sdk, ids, n);
        free(ids);
        free(seen);
        if (!im->by_file[file]) abort();
    }
    return im->by_file[file];
}

/* The target and access level are fixed for a reader. Cache only those
 * facts, never the visibility granted by the current file or import set. */
static SdkModuleId open_module(TcContext *ctx, SdkDeclId id) {
    struct TcImage *im = open_reader(ctx);
    if (!im || id == SDK_NONE) return TC_NO_INDEX;
    TcImageAccess *slot = &im->access[id % (sizeof im->access / sizeof im->access[0])];
    if (slot->id == id) return slot->module;
    SdkDecl d;
    if (!sdk_decl(im->sdk, id, &d)) return TC_NO_INDEX;
    const AvailTarget target = {.platform = ctx->opts.platform, .min_os = ctx->opts.min_os,
                                .language_mode = ctx->opts.language_mode, .language_mode_minor = ctx->opts.language_mode_minor};
    /* A declaration written out for library bodies need not be public. */
    const bool hidden = d.module != im->inside &&
        ((d.flags & (SDK_DECL_USABLE_FROM_INLINE | SDK_DECL_SPI)) || (d.mods & (MOD_PACKAGE | MOD_INTERNAL)));
    const bool gone = avail_image_gone(im->sdk, id, &d, &target);
    *slot = (TcImageAccess){id, hidden || gone ? TC_NO_INDEX : d.module};
    return slot->module;
}

static bool can_use(TcContext *ctx, SdkModuleId module, bool loaded) {
    return module != TC_NO_INDEX &&
           (module == ctx->image->inside || sdk_scope_has(visible_modules(ctx, loaded), module));
}

bool tc_image_sees(TcContext *ctx, SdkDeclId id) { return can_use(ctx, open_module(ctx, id), false); }

bool tc_image_file_sees(TcContext *ctx, SdkDeclId id) {
    SdkModuleId module = open_module(ctx, id);
    if (module == TC_NO_INDEX) return false;
    if (ctx->cur_file >= ctx->own_file_count || ctx->image->aside_depth) return can_use(ctx, module, false);
    return module == ctx->image->inside || sdk_scope_has(file_modules(ctx, ctx->cur_file), module);
}

bool tc_image_in_aside(const TcContext *ctx) {
    return ctx->image && ctx->image->aside_depth != 0;
}

bool tc_image_sees_member(TcContext *ctx, SdkDeclId type, SdkDeclId member) {
    SdkModuleId module = open_module(ctx, member);
    if (module == TC_NO_INDEX) return false;
    if (ctx->opts.members_need_import && ctx->cur_file < ctx->own_file_count && !ctx->image->aside_depth)
        return module == ctx->image->inside || sdk_scope_has(file_modules(ctx, ctx->cur_file), module);
    if (can_use(ctx, module, ctx->module_count > 0 && !ctx->opts.members_need_import)) return true;
    SdkModuleId owner;
    return !ctx->opts.members_need_import && sdk_decl_brief(ctx->image->sdk, type, NULL, NULL, &owner) && owner == module;
}

bool tc_image_file_sees_member(TcContext *ctx, SdkDeclId member) {
    SdkModuleId module;
    if (ctx->cur_file >= ctx->own_file_count || !open_reader(ctx) || ctx->image->aside_depth) return true;
    if (!sdk_decl_brief(ctx->image->sdk, member, NULL, NULL, &module)) return false;
    return module == ctx->image->inside || sdk_scope_has(file_modules(ctx, ctx->cur_file), module);
}

/* A file can also name the modules that its imports export. */
bool tc_image_sees_module(TcContext *ctx, StrView name) {
    if (!open_reader(ctx)) return false;
    SdkModuleId module = sdk_find_module(ctx->image->sdk, name);
    return module != SDK_NONE && sdk_scope_has(visible_modules(ctx, false), module);
}

/* Whether anything that the program imports needs the module, however far away. What it adds to the types of other
 * modules, conformances above all, is there for every file then, and is not there at all when nothing needs it. */
TcImageAnswer tc_image_reads_module(TcContext *ctx, SdkModuleId module) {
    struct TcImage *im = open_reader(ctx);
    if (!im || module == SDK_NONE) return TC_IMAGE_UNKNOWN;
    const uint32_t count = sdk_module_count(im->sdk) + 1u;
    if (!im->read || im->read_for != tc_import_key(ctx)) {
        const SdkScope *scope = visible_modules(ctx, true);
        uint32_t left = 0;
        SdkModuleId *todo = malloc(count * sizeof(*todo));
        free(im->read);
        im->read = calloc(count, sizeof(*im->read));
        if (!im->read || !todo) abort();
        for (SdkModuleId id = 1; id < count; ++id)
            if (sdk_scope_has(scope, id)) im->read[todo[left++] = id] = true;
        while (left) {
            SdkModule m;
            if (!sdk_module(im->sdk, todo[--left], &m)) continue;
            for (uint32_t i = 0; i < m.imports.count + m.exports.count; ++i) {
                const SdkModuleId id = i < m.imports.count ? m.imports.ids[i] : m.exports.ids[i - m.imports.count];
                if (id < count && !im->read[id]) im->read[todo[left++] = id] = true;
            }
        }
        free(todo);
        im->read_for = tc_import_key(ctx);
    }
    if (module < count && im->read[module]) return TC_IMAGE_YES;
    return ctx->open_imports ? TC_IMAGE_UNKNOWN : TC_IMAGE_NO;
}

/* ---- Reading a tree ---- */

void tc_step_aside(TcContext *ctx, TcAside *a) {
    if (ctx->image) ++ctx->image->aside_depth;
    memcpy(a->gens, ctx->active_gens, sizeof(a->gens[0]) * ctx->active_gen_count);
    a->gen_count = ctx->active_gen_count;
    a->owner = ctx->cur_owner_idx;
    a->file = ctx->cur_file;
    a->reading = ctx->reading;
    a->reading_access = ctx->reading_access;
    a->self = ctx->cur_self_type;
    a->fixed_self = ctx->fixed_self;
    a->sdk_self = ctx->sdk_self;
    a->scope = ctx->cur_scope;
    a->body_rules = ctx->body_rules;
    memcpy(a->body_eqs, ctx->body_eqs, sizeof(a->body_eqs[0]) * ctx->body_eq_count);
    a->body_eq_count = ctx->body_eq_count;
    a->open = ctx->open_type_args;
    a->silent = ctx->silent;
    a->failed = ctx->spec_had_error;
    a->in_extension = ctx->in_extension;
    a->typed_decl = ctx->typed_decl;
    a->cost = ctx->spec_cost;
    ctx->typed_decl = NULL;
    ctx->in_extension = false;
    ctx->active_gen_count = 0;
    ctx->body_rules = NULL;
    ctx->body_eq_count = 0;
    ctx->cur_owner_idx = TC_NO_INDEX;
    ctx->cur_file = 0;
    ctx->reading = NULL;
    ctx->reading_access = 0;
    ctx->cur_self_type = ctx->sdk_self = ctx->fixed_self = NULL;
    ctx->cur_scope = &ctx->global_scope;
    ctx->open_type_args = false;
    ctx->silent = true;
}

void tc_step_back(TcContext *ctx, const TcAside *a) {
    memcpy(ctx->active_gens, a->gens, sizeof(a->gens[0]) * a->gen_count);
    ctx->active_gen_count = a->gen_count;
    ctx->cur_owner_idx = a->owner;
    ctx->in_extension = a->in_extension;
    ctx->typed_decl = a->typed_decl;
    ctx->cur_file = a->file;
    ctx->reading = a->reading;
    ctx->reading_access = a->reading_access;
    ctx->cur_self_type = a->self;
    ctx->fixed_self = a->fixed_self;
    ctx->sdk_self = a->sdk_self;
    ctx->cur_scope = a->scope;
    ctx->body_rules = a->body_rules;
    memcpy(ctx->body_eqs, a->body_eqs, sizeof(a->body_eqs[0]) * a->body_eq_count);
    ctx->body_eq_count = a->body_eq_count;
    ctx->open_type_args = a->open;
    ctx->silent = a->silent;
    ctx->spec_had_error = a->failed;
    ctx->spec_cost = a->cost;
    if (ctx->image && ctx->image->aside_depth) --ctx->image->aside_depth;
}

/* ---- Types ---- */

static bool type_kind(AstDeclKind kind, TcNomKind *out) {
    switch (kind) {
        case DECL_STRUCT: *out = TC_NOM_STRUCT; return true;
        case DECL_CLASS: *out = TC_NOM_CLASS; return true;
        case DECL_ENUM: *out = TC_NOM_ENUM; return true;
        case DECL_ACTOR: *out = TC_NOM_ACTOR; return true;
        case DECL_PROTOCOL: *out = TC_NOM_PROTOCOL; return true;
        case DECL_TYPEALIAS: *out = TC_NOM_TYPEALIAS; return true;
        default: return false;
    }
}

/* "Outer.Inner" */
static StrView full_path(TcContext *ctx, const SdkDecl *d) {
    SdkDecl outer;
    if (!sdk_decl(ctx->image->sdk, d->nominal, &outer)) return sv_from_cstr(d->name);
    StrView path = full_path(ctx, &outer);
    return sv_from_cstr(tc_arena_printf(&ctx->arena, "%.*s.%s", (int)path.len, path.ptr, d->name));
}

/* The entry that a name in a source file finds today, if it has been made. */
/* An entry made without the image. One that is joined belongs to another declaration: a header
 * and the Swift part of its module can both have a type of that name. */
static uint32_t existing_entry(const TcContext *ctx, StrView module, StrView path) {
    for (uint32_t i = tc_first_in_bucket(ctx, path); i; i = ctx->typedefs[i - 1u].next_named) {
        const TcTypeDef *td = &ctx->typedefs[i - 1u];
        if (!td->ast_decl && !td->is_from_rmod && !td->image_id && sv_eq(td->name, path) && sv_eq(td->module, module))
            return i - 1u;
    }
    return TC_NO_INDEX;
}

/* The old table counts what `any P<Int>` lists as parameters of the protocol. They are associated types, which the image has;
 * as parameters they would hide them in every extension. */
static void set_declaration(TcTypeDef *td, SdkDeclId id) {
    td->image_id = id;
    if (td->kind != TC_NOM_PROTOCOL) return;
    td->gen_params = NULL;
    td->gen_param_count = 0;
}

/* What the table without the image says an alias stands for, often nothing, does not count. */
static void as_declared(TcTypeDef *td, TcNomKind kind) {
    if (td->kind == TC_NOM_TYPEALIAS) td->alias_target = NULL;
    td->kind = kind;
}

static void join(TcContext *ctx, SdkDeclId id, uint32_t tid) {
    ctx->image->types[id] = tid + 1u;
    set_declaration(&ctx->typedefs[tid], id);
    ctx->typedefs[tid].image_sought = true;
    ctx->typedefs[tid].alias_target = NULL;     /* the old table often has no more than the name of an alias */
}

/* The parameters of the types around it come first, as in the types of the program. */
static void read_parameters(TcContext *ctx, uint32_t tid, SdkDeclId id, uint32_t outer) {
    const AstDecl *d = sdk_ast(ctx->image->sdk, id);
    if (!d || ctx->typedefs[tid].kind == TC_NOM_PROTOCOL) return;
    uint32_t own = 0, before = 0;
    TcGenParamInfo *gens = tc_collect_gen_params(ctx, d->kind == DECL_TYPEALIAS ? &d->as.alias_decl.generics
                                                                                : &d->as.type_decl.generics, &own);
    if (outer != TC_NO_INDEX && ctx->typedefs[outer].kind != TC_NOM_PROTOCOL)
        before = ctx->typedefs[outer].gen_param_count;
    TcTypeDef *td = &ctx->typedefs[tid];
    if (td->gen_param_count == before + own) {
        /* An entry from elsewhere keeps its parameters, under the names that the trees use. */
        for (uint32_t i = 0; i < own; ++i) {
            td->gen_params[before + i].name = gens[i].name;
            td->gen_params[before + i].constraint = gens[i].constraint;
            td->gen_params[before + i].is_value = gens[i].is_value;
            td->gen_params[before + i].is_pack = gens[i].is_pack;
        }
        td->outer_gens = before;
        tc_place_gens(ctx, NULL, 0, td->gen_params, td->gen_param_count);
        return;
    }
    TcGenParamInfo *all = ARENA_ALLOC_N(&ctx->arena, TcGenParamInfo, before + own + 1u);
    if (before) memcpy(all, ctx->typedefs[outer].gen_params, sizeof(*all) * before);
    if (own) memcpy(all + before, gens, sizeof(*all) * own);
    td->gen_params = all;
    td->gen_param_count = before + own;
    td->outer_gens = before;
    tc_place_gens(ctx, NULL, 0, all, before + own);         /* now: a body that uses the type can have parameters of its own */
    if (before) td->outer_name_len = ctx->typedefs[outer].name.len;
}

uint32_t tc_image_typedef(TcContext *ctx, SdkDeclId id) {
    struct TcImage *im = open_reader(ctx);
    if (!im || id == SDK_NONE || id >= im->count) return TC_NO_INDEX;
    if (im->types[id]) return im->types[id] - 1u;
    SdkDecl d;
    SdkModule module;
    TcNomKind kind;
    if (!sdk_decl(im->sdk, id, &d) || !type_kind(d.kind, &kind) || !sdk_module(im->sdk, d.module, &module))
        return TC_NO_INDEX;
    uint32_t outer = d.nominal != SDK_NONE ? tc_image_typedef(ctx, d.nominal) : TC_NO_INDEX;
    if (d.nominal != SDK_NONE && outer == TC_NO_INDEX) return TC_NO_INDEX;
    StrView name = sv_from_cstr(module.name), path = full_path(ctx, &d);
    uint32_t tid = existing_entry(ctx, name, path);
    if (tid == TC_NO_INDEX) {
        /* Types whose members still come from the old table need their entry there. */
        const uint32_t entry = tc_sdk_find_and_register_type(ctx, name, path);
        tid = existing_entry(ctx, name, path);
        /* The table can have it under a module that exports it again. It is still one type, whichever name came first. */
        if (tid == TC_NO_INDEX && entry != TC_NO_INDEX && tc_image_id(ctx, entry) == id) tid = entry;
    }
    if (tid == TC_NO_INDEX) {
        tid = tc_add_typedef(ctx, name, path, kind);
        ctx->typedefs[tid].is_from_sdk = true;
        ctx->typedefs[tid].file = 0;
    }
    as_declared(&ctx->typedefs[tid], kind);
    join(ctx, id, tid);
    if (outer != TC_NO_INDEX && !ctx->typedefs[tid].parent) { /* bodies in it see the names of the type around it */
        SdkDecl around;
        ctx->typedefs[tid].lexical = outer + 1u;
        ctx->typedefs[tid].in_extension = sdk_decl(im->sdk, d.parent, &around) && around.kind == DECL_EXTENSION;
    }
    read_parameters(ctx, tid, id, outer);
    return tid;
}

/* The type that an alias at top level of a module names. */
static SdkDeclId find_alias(const SdkImage *sdk, StrView module, StrView name) {
    SdkIds ids = sdk_lookup_in(sdk, sdk_find_module(sdk, module), name);
    for (uint32_t i = 0; i < ids.count; ++i) {
        SdkDecl d;
        if (sdk_decl(sdk, ids.ids[i], &d) && d.kind == DECL_TYPEALIAS) return sdk_alias_target(sdk, ids.ids[i]);
    }
    return SDK_NONE;
}

/* The declaration of an entry that was made without the image. */
static void seek(const TcContext *ctx, TcTypeDef *td) {
    td->image_sought = true;
    if (td->ast_decl || td->is_from_rmod || !td->module.len) return;
    SdkImage *sdk = ctx->image->sdk;
    SdkDeclId id = sdk_find_nominal(sdk, td->module, td->name);
    if (id == SDK_NONE && td->kind != TC_NOM_TYPEALIAS) id = find_alias(sdk, td->module, td->name);
    if (id == SDK_NONE || ctx->image->types[id]) return;
    ctx->image->types[id] = (uint32_t)(td - ctx->typedefs) + 1u;
    SdkDecl d;
    TcNomKind kind;
    if (td->kind == TC_NOM_TYPEALIAS && sdk_decl(sdk, id, &d) && type_kind(d.kind, &kind)) as_declared(td, kind);
    set_declaration(td, id);
}

SdkDeclId tc_image_id(const TcContext *ctx, uint32_t tid) {
    if (!reader(ctx) || tid >= ctx->typedef_count) return SDK_NONE;
    TcTypeDef *td = &ctx->typedefs[tid];
    if (!td->image_sought) seek(ctx, td);
    return td->image_id;
}

/* Entries made at start have to be known by id before a tree asks for one of them. */
static void find_builtin_types(TcContext *ctx) {
    uint32_t count = ctx->typedef_count;
    for (uint32_t i = 0; i < count; ++i) (void)tc_image_id(ctx, i);
    /* The compiler knows this one too, since it converts to and from Double. */
    uint32_t cg = tc_find_typedef_idx(ctx, sv_from_cstr("CGFloat"));
    SdkDeclId id = sdk_find_nominal(ctx->image->sdk, sv_from_cstr("CoreFoundation"), sv_from_cstr("CGFloat"));
    if (cg != TC_NO_INDEX && id != SDK_NONE && !ctx->typedefs[cg].image_id) join(ctx, id, cg);
    for (uint32_t i = 0; i < count; ++i)
        if (ctx->typedefs[i].image_id) read_parameters(ctx, i, ctx->typedefs[i].image_id, TC_NO_INDEX);
}

SdkDeclId tc_image_decl_of_type(TcContext *ctx, TcType *type) {
    if (!type || !open_reader(ctx)) return SDK_NONE;
    type = tc_unwrap_alias(ctx, tc_resolve(ctx, type));
    if (type->kind == TC_TY_VAR || type->kind == TC_TY_GEN_PARAM) return SDK_NONE;
    return tc_image_id(ctx, tc_get_type_def_for_type(ctx, type));
}

/* The type that an alias stands for, in the parameters of its entry. `Self` in an alias of a protocol is the one of that
 * protocol, as in its requirements. */
TcType *tc_image_alias_target(TcContext *ctx, uint32_t tid) {
    TcTypeDef *td = &ctx->typedefs[tid];
    if (td->alias_target || td->resolving) return td->alias_target;
    const SdkDeclId id = tc_image_id(ctx, tid);
    const AstDecl *d = sdk_ast(ctx->opts.image, id);
    if (!d || d->kind != DECL_TYPEALIAS || !d->as.alias_decl.aliased_type) return NULL;
    td->resolving = true;
    SdkDecl alias;
    const uint32_t outer = sdk_decl(ctx->opts.image, id, &alias) && alias.nominal != SDK_NONE
        ? tc_image_typedef(ctx, alias.nominal) : TC_NO_INDEX;
    td = &ctx->typedefs[tid];
    TcAside aside;
    tc_step_aside(ctx, &aside);
    if (outer != TC_NO_INDEX && ctx->typedefs[outer].kind == TC_NOM_PROTOCOL) ctx->cur_self_type = tc_image_self(ctx, outer);
    tc_push_gen_params(ctx, td->gen_params, td->gen_param_count);
    SdkDecl facts;
    if (sdk_decl(ctx->opts.image, tc_image_id(ctx, tid), &facts) && facts.nominal != SDK_NONE) {
        const uint32_t owner = tc_image_typedef(ctx, facts.nominal);
        if (owner != TC_NO_INDEX && ctx->typedefs[owner].kind == TC_NOM_PROTOCOL) ctx->cur_self_type = tc_image_self(ctx, owner);
    }
    TcType *target = tc_resolve_ast_type(ctx, d->as.alias_decl.aliased_type);
    tc_step_back(ctx, &aside);
    ctx->typedefs[tid].resolving = false;
    return ctx->typedefs[tid].alias_target = target;
}

/* A source declaration named Builtin can hide the module, but cannot change the meaning of an imported signature. */
static TcType *builtin_type(TcContext *ctx, const AstType *at) {
    const AstType *base = at->as.named.base;
    if (!base || base->kind != TYPE_NAMED || base->as.named.base ||
        !sv_eq_cstr(base->as.named.name.name, "Builtin")) return NULL;
    if (!ctx->opts.inside && !sdk_type_in_image(ctx->opts.image, at)) {
        TcNameRef found;
        uint32_t generic;
        if (tc_lookup_active_gen(ctx, base->as.named.name.name, &generic) || tc_lookup_type(ctx, base->as.named.name.name, &found))
            return NULL;
    }
    /* What `AnyObject` is an alias of. */
    if (sv_eq_cstr(at->as.named.name.name, "AnyObject")) return tc_mk_any_object(ctx);
    uint32_t count = at->as.named.generic_arg_count;
    TcType *args[2] = {NULL, NULL};
    for (uint32_t i = 0; i < count && i < 2u; ++i) args[i] = tc_resolve_ast_type(ctx, at->as.named.generic_args[i]);
    TcType *type = count <= 2u ? tc_builtin_generic(ctx, at->as.named.name.name, args, count) : NULL;
    return type ? type : tc_mk_unknown(ctx);
}

TcType *tc_image_swift_type(TcContext *ctx, const char *name, TcType **args, uint32_t count) {
    if (!ctx->opts.image) return tc_mk_unknown(ctx);
    StrView module = sv_from_cstr("Swift");
    uint32_t tid = tc_image_typedef(ctx, sdk_find_nominal(ctx->opts.image, module, sv_from_cstr(name)));
    if (tid == TC_NO_INDEX) return tc_mk_unknown(ctx);
    TcType **kept = ARENA_ALLOC_N(&ctx->arena, TcType *, count + 1u);
    memcpy(kept, args, count * sizeof(*kept));
    return tc_mk_nominal(ctx, module, sv_from_cstr(name), kept, count, tid);
}

TcType *tc_image_named_type(TcContext *ctx, const AstType *at) {
    if (!ctx->opts.image) return NULL;
    SdkDeclId id = sdk_type_decl(ctx->opts.image, at);
    if (id == SDK_NONE) return builtin_type(ctx, at);
    uint32_t tid = tc_image_typedef(ctx, id);
    if (tid == TC_NO_INDEX) return NULL; /* an associated type */
    uint32_t count = at->as.named.generic_arg_count;
    TcType **args = at->as.named.generic_args ? ARENA_ALLOC_N(&ctx->arena, TcType *, count + 1u) : NULL;
    for (uint32_t i = 0; i < count; ++i) args[i] = tc_resolve_ast_type(ctx, at->as.named.generic_args[i]);
    const AstType *base = at->as.named.base;
    TcType *owner = base && (base->kind != TYPE_NAMED || sdk_type_decl(ctx->opts.image, base) != SDK_NONE)
        ? tc_resolve_ast_type(ctx, base) : NULL;
    if (ctx->typedefs[tid].kind == TC_NOM_TYPEALIAS && !tc_image_alias_target(ctx, tid)) return tc_mk_unknown(ctx);
    bool missing = false;
    TcType *type = tc_named_type(ctx, &(TcNameRef){.tid = tid}, owner, args, count, &missing);
    return missing ? tc_mk_unknown(ctx) : type;
}

/* ---- Members, functions and variables ---- */

static bool is_member_kind(AstDeclKind kind) {
    return kind == DECL_LET || kind == DECL_VAR || kind == DECL_FUNC || kind == DECL_INIT ||
           kind == DECL_ENUM_CASE || kind == DECL_SUBSCRIPT;
}

static bool params_known(TcContext *ctx, const TcFuncParamInfo *params, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i)
        if (tc_type_has_unknown(ctx, params[i].type, 0)) return false;
    return true;
}

/* The where clause of the extension around a member. */
static const AstWhereClause *extension_where(TcContext *ctx, SdkDeclId parent) {
    const AstDecl *d = sdk_ast(ctx->image->sdk, parent);
    return d && d->kind == DECL_EXTENSION ? &d->as.type_decl.where_clause : NULL;
}

/* Reads the member into the entry of its type, like one of the program, and takes it out. `rules`
 * hold in the extension around it, whose members can name what they give: Index.Stride. */
TcMemberDef tc_image_read_source(TcContext *ctx, uint32_t tid, const AstDecl *d, uint32_t file, StrView name,
                                 const TcImageRules *rules) {
    AstDecl *one = (AstDecl *)(uintptr_t)d;
    uint32_t before = ctx->typedefs[tid].member_count;
    bool explicit_init = ctx->typedefs[tid].has_explicit_init;
    TcAside aside;
    tc_step_aside(ctx, &aside);
    ctx->cur_file = file;
    ctx->body_rules = rules;
    tc_hoist_type_members(ctx, tid, &one, 1, true);
    tc_step_back(ctx, &aside);
    TcTypeDef *td = &ctx->typedefs[tid];
    TcMemberDef m = {.not_known = true};
    for (uint32_t i = before; i < td->member_count; ++i)
        if (name.len ? sv_eq(td->members[i].name, name) : td->member_count == before + 1u) m = td->members[i];
    if (name.len) m.name = name;
    /* Resolving the signature may itself have indexed the temporary members. */
    if (td->member_count != before) tc_free_member_names(td);
    td->member_count = before;
    td->has_explicit_init = explicit_init;
    return m;
}

const TcMemberDef *tc_image_member(TcContext *ctx, SdkDeclId id) {
    struct TcImage *im = open_reader(ctx);
    if (!im || id == SDK_NONE || id >= im->count) return NULL;
    if (im->members[id]) return im->members[id];
    SdkDecl d;
    if (!sdk_decl(im->sdk, id, &d) || d.nominal == SDK_NONE || !is_member_kind(d.kind)) return NULL;
    uint32_t tid = tc_image_typedef(ctx, d.nominal);
    const AstDecl *tree = sdk_ast(im->sdk, id);
    TcMemberDef *m = ARENA_ALLOC(&ctx->arena, TcMemberDef);
    if (tid != TC_NO_INDEX && tree) *m = tc_image_read_source(ctx, tid, tree, 0, sv_empty(), tc_image_added_rules(ctx, d.parent, tid));
    else m->not_known = true;
    m->name = sv_from_cstr(d.name);
    m->owner_type_idx = tid;
    m->ast_decl = tree;
    m->origin = TC_ORIGIN_IMAGE;
    m->library = tree;
    m->image_id = id;
    m->is_static = (d.flags & SDK_DECL_STATIC) != 0 || d.kind == DECL_ENUM_CASE;
    m->is_disfavored = (d.flags & SDK_DECL_DISFAVORED) != 0;
    /* The header declares the property readonly, and once more with a setter in an extension of the class. */
    SdkForeign foreign;
    const bool property = m->kind == TC_MEM_LET || m->kind == TC_MEM_VAR;
    if (property && !m->is_mutable && sdk_foreign(im->sdk, id, &foreign) &&
        foreign.kind == SDK_FOREIGN_OBJC_PROPERTY && *foreign.setter) {
        m->kind = TC_MEM_VAR;
        m->is_mutable = true;
    }
    m->is_protocol_default = (d.flags & SDK_DECL_EXTENSION_MEMBER) && tid != TC_NO_INDEX &&
                             ctx->typedefs[tid].kind == TC_NOM_PROTOCOL;
    m->extension_where = extension_where(ctx, d.parent);
    m->rules = tc_image_rules(ctx, id, tid, m->gen_params, m->gen_param_count);
    if ((m->rules && m->rules->unknown) || !params_known(ctx, m->params, m->param_count) ||
        (m->type && tc_type_has_unknown(ctx, m->type, 0)) ||
        (m->ret_type && tc_type_has_unknown(ctx, m->ret_type, 0))) m->not_known = true;
    return im->members[id] = m;
}

static TcSymbol *read_variable(TcContext *ctx, const SdkDecl *d, const AstDecl *tree) {
    ctx->typed_decl = tree;
    const AstPatternBinding *b = tree->as.var_decl.binding_count ? &tree->as.var_decl.bindings[0] : NULL;
    TcSymbol *sym = ARENA_ALLOC(&ctx->arena, TcSymbol);
    sym->kind = TC_SYM_VAR;
    sym->type = b && b->type ? tc_resolve_ast_type(ctx, b->type) : tc_mk_unknown(ctx);
    sym->ret_type = sym->type;
    sym->is_mutable = d->kind == DECL_VAR && b && !b->has_accessor_block;
    for (uint32_t i = 0; b && i < b->accessor_count; ++i)
        if (tc_accessor_writes(&b->accessors[i])) sym->is_mutable = d->kind == DECL_VAR;
    if (d->kind == DECL_VAR) sym->fixed = TC_FIXED_GET_ONLY;
    return sym;
}

/* Its declaration cannot say that the function it takes may be asynchronous. */
static void take_async(TcContext *ctx, TcSymbol *sym) {
    TcFuncParamInfo *params = ARENA_ALLOC_N(&ctx->arena, TcFuncParamInfo, sym->param_count + 1u);
    memcpy(params, sym->params, sym->param_count * sizeof(*params));
    for (uint32_t i = 0; i < sym->param_count; ++i) {
        const TcType *fn = tc_resolve(ctx, params[i].type);
        if (fn->kind != TC_TY_FUNC) continue;
        TcType *async = ARENA_ALLOC(&ctx->arena, TcType);
        *async = *fn;
        async->as.func.is_async = true;
        params[i].type = async;
    }
    sym->params = params;
}

TcSymbol *tc_image_symbol(TcContext *ctx, SdkDeclId id) {
    struct TcImage *im = open_reader(ctx);
    if (!im || id == SDK_NONE || id >= im->count) return NULL;
    if (im->symbols[id]) return im->symbols[id];
    SdkDecl d;
    if (!sdk_decl(im->sdk, id, &d) || d.nominal != SDK_NONE || d.parent != SDK_NONE) return NULL;
    const AstDecl *tree = sdk_ast(im->sdk, id);
    if (!tree || (d.kind != DECL_FUNC && d.kind != DECL_MACRO && d.kind != DECL_LET && d.kind != DECL_VAR)) return NULL;
    if (d.kind == DECL_MACRO) tree = tc_macro_function(ctx, tree);
    const bool function = tree->kind == DECL_FUNC;
    TcAside aside;
    tc_step_aside(ctx, &aside);
    TcSymbol *sym = function ? tc_hoist_function(ctx, &im->functions, tree) : read_variable(ctx, &d, tree);
    tc_step_back(ctx, &aside);
    sym->name = d.kind == DECL_MACRO ? tree->as.func_decl.name.name : sv_from_cstr(d.name);
    sym->ast_decl = tree;
    sym->origin = TC_ORIGIN_IMAGE;
    sym->library = tree;
    sym->image_id = id;
    sym->is_disfavored = (d.flags & SDK_DECL_DISFAVORED) != 0;
    sym->is_never_return = sym->ret_type->kind == TC_TY_PRIM && sym->ret_type->as.prim == TC_PRIM_NEVER;
    sym->rules = tc_image_rules(ctx, id, TC_NO_INDEX, sym->gen_params, sym->gen_param_count);
    if (tc_awaits_argument(tree)) take_async(ctx, sym);
    sym->not_known = (sym->rules && sym->rules->unknown) || !params_known(ctx, sym->params, sym->param_count) ||
                     tc_type_has_unknown(ctx, sym->ret_type, 0);
    return im->symbols[id] = sym;
}

/* A module can state a function of its header again. Its own declaration is the one that is meant. */
static bool stated_again(TcContext *ctx, SdkIds ids, uint32_t at) {
    SdkDecl d, other;
    if (!sdk_decl(ctx->image->sdk, ids.ids[at], &d) || !(d.flags & SDK_DECL_FROM_CLANG)) return false;
    const TcSymbol *c = tc_image_symbol(ctx, ids.ids[at]);
    for (uint32_t i = 0; i < ids.count; ++i) {
        if (!sdk_decl(ctx->image->sdk, ids.ids[i], &other) || other.module != d.module ||
            (other.flags & SDK_DECL_FROM_CLANG) || !tc_image_sees(ctx, ids.ids[i])) continue;
        const TcSymbol *own = tc_image_symbol(ctx, ids.ids[i]);
        if (!own || own->kind != TC_SYM_FUNC || own->gen_param_count || own->param_count != c->param_count ||
            !tc_type_same(ctx, own->ret_type, c->ret_type)) continue;
        bool same = true;
        for (uint32_t k = 0; same && k < c->param_count; ++k)
            same = sv_eq(own->params[k].label, c->params[k].label) && tc_type_same(ctx, own->params[k].type, c->params[k].type);
        if (same) return true;
    }
    return false;
}

uint32_t tc_image_functions(TcContext *ctx, StrView name, TcSymbol **out, uint32_t max) {
    if (!open_reader(ctx)) return 0;
    const bool macros = name.len > 1 && name.ptr[0] == '#';     /* `#name`: see tc_macro_function */
    SdkIds ids = sdk_lookup(ctx->image->sdk, macros ? sv_make(name.ptr + 1, name.len - 1) : name);
    uint32_t n = 0;
    for (uint32_t i = 0; i < ids.count; ++i) {
        SdkDecl d;
        if (!sdk_decl(ctx->image->sdk, ids.ids[i], &d) || (d.kind == DECL_MACRO) != macros) continue;
        if (!tc_image_sees(ctx, ids.ids[i])) continue;
        TcSymbol *sym = tc_image_symbol(ctx, ids.ids[i]);
        if (!sym || sym->kind != TC_SYM_FUNC || stated_again(ctx, ids, i)) continue;
        if (n < max) out[n] = sym;
        ++n;
    }
    return n;
}

/* What a type or an alias without parameters stands for. */
static TcType *named_type(TcContext *ctx, uint32_t tid) {
    if (ctx->typedefs[tid].gen_param_count) return NULL;
    if (ctx->typedefs[tid].kind == TC_NOM_TYPEALIAS) return tc_image_alias_target(ctx, tid);
    return tc_build_owner_self_type(ctx, &ctx->typedefs[tid], tid);
}

bool tc_image_same_named(TcContext *ctx, uint32_t a, uint32_t b) {
    if (a == b) return true;
    TcType *x = named_type(ctx, a), *y = named_type(ctx, b);
    if (!x || !y || tc_type_has_unknown(ctx, x, 0) || tc_type_has_unknown(ctx, y, 0)) return false;
    x = tc_unwrap_alias(ctx, tc_resolve(ctx, x));
    y = tc_unwrap_alias(ctx, tc_resolve(ctx, y));
    /* Tuple types are not interned. Compare their labels and element declarations as well. */
    return x == y || (x->kind == TC_TY_TUPLE && y->kind == TC_TY_TUPLE && tc_type_same(ctx, x, y));
}

static bool is_variable(AstDeclKind kind) { return kind == DECL_VAR || kind == DECL_LET; }

/* What a Swift module declares hides the type or variable of its own headers with the same name. */
bool tc_image_hidden(TcContext *ctx, SdkDeclId id) {
    SdkImage *sdk = ctx->opts.image;
    SdkDecl d, other;
    if (!sdk || !sdk_decl(sdk, id, &d) || !(d.flags & SDK_DECL_FROM_CLANG) || d.nominal != SDK_NONE) return false;
    TcNomKind unused;
    SdkIds ids = sdk_lookup_in(sdk, d.module, sv_from_cstr(d.name));
    for (uint32_t i = 0; i < ids.count; ++i) {
        if (!sdk_decl(sdk, ids.ids[i], &other) || (other.flags & SDK_DECL_FROM_CLANG) || !tc_image_sees(ctx, ids.ids[i])) continue;
        if (is_variable(d.kind) ? is_variable(other.kind) : type_kind(d.kind, &unused) && type_kind(other.kind, &unused)) return true;
    }
    return false;
}

static bool same_foreign_constant(const TcContext *ctx, SdkDeclId a, SdkDeclId b) {
    SdkForeign fa, fb;
    if (!sdk_foreign(ctx->image->sdk, a, &fa) || !sdk_foreign(ctx->image->sdk, b, &fb)) return false;
    if (fa.kind != SDK_FOREIGN_CONSTANT || fb.kind != SDK_FOREIGN_CONSTANT || !fa.value_kind) return false;
    if (fa.value_kind != fb.value_kind || !fa.c_type || !fb.c_type || strcmp(fa.c_type, fb.c_type)) return false;
    if (fa.value_kind == 1) return fa.int_value == fb.int_value;
    if (fa.value_kind == 2) return !memcmp(&fa.float_value, &fb.float_value, sizeof(fa.float_value));
    if (fa.value_kind == 3) return fa.str_value && fb.str_value && !strcmp(fa.str_value, fb.str_value);
    return false;
}

TcSymbol *tc_image_variable(TcContext *ctx, StrView name) {
    struct TcImage *im = open_reader(ctx);
    if (!im) return NULL;
    SdkIds ids = sdk_lookup(im->sdk, name);
    SdkDeclId found = SDK_NONE;
    bool inside = false, several = false;
    for (uint32_t i = 0; i < ids.count; ++i) {
        SdkDecl d;
        if (!sdk_decl(im->sdk, ids.ids[i], &d) || !is_variable(d.kind) || d.parent != SDK_NONE ||
            !tc_image_sees(ctx, ids.ids[i]) || tc_image_hidden(ctx, ids.ids[i])) continue;
        /* The module whose bodies are checked comes before what it imports. */
        bool own = im->inside != SDK_NONE && d.module == im->inside;
        if (inside && !own) continue;
        if (own && !inside) several = false;
        else if (found != SDK_NONE && !same_foreign_constant(ctx, found, ids.ids[i])) several = true;
        inside = own;
        found = ids.ids[i];
        if (several && own) break;
    }
    if (found == SDK_NONE) return NULL;
    if (!several) return tc_image_symbol(ctx, found);
    TcSymbol *sym = ARENA_ALLOC(&ctx->arena, TcSymbol);
    *sym = (TcSymbol){.name = name, .kind = TC_SYM_VAR, .type = tc_mk_unknown(ctx), .ret_type = tc_mk_unknown(ctx),
                      .not_known = true, .origin = TC_ORIGIN_IMAGE};
    return sym;
}
