#define _POSIX_C_SOURCE 200809L

#include "module_rank.h"
#include "typecheck_image.h"
#include "typecheck_internal.h"

/* Other modules of the same build, given by their declarations. Their files are
 * read as those of this module are, but only for what the importer may use, and
 * without looking into bodies or reporting anything.
 *
 * A type that code here can name keeps its plain name. Any other, which is one
 * without the needed access, of a module that is not imported here, or whose name
 * is taken, is called Module.Name.
 * So it can stand behind a declaration without being found by accident. */

bool tc_add_source_module(TcContext *ctx, const TcSourceModule *module) {
    if (!ctx || !module || !module->name.len || (module->file_count && !module->files)) return false;
    /* A mixed framework has one name but two sets of files. Keep the
     * header declarations distinct so they retain their foreign origin. */
    for (uint32_t i = 0; i < ctx->module_count; ++i) {
        const TcSourceModule *other = &ctx->modules[i].source;
        if (sv_eq(other->name, module->name) && other->from_c == module->from_c) return false;
    }
    const TcModule *last = ctx->module_count ? &ctx->modules[ctx->module_count - 1u] : NULL;
    uint32_t first = last ? last->first_file + (uint32_t)last->source.file_count : TC_IMPORTED_FILES;
    tc_grow((void **)&ctx->modules, &ctx->module_cap, sizeof(TcModule), ctx->module_count + 1u);
    ctx->modules[ctx->module_count++] = (TcModule){.source = *module, .first_file = first};
    return true;
}

/* The module that a file belongs to; NULL for this one. */
const TcModule *tc_module_of_file(const TcContext *ctx, uint32_t file) {
    if (!tc_is_imported(file)) return NULL;
    uint32_t low = 0, high = ctx->module_count;
    while (high - low > 1u) {
        uint32_t middle = low + (high - low) / 2u;
        if (ctx->modules[middle].first_file <= file) low = middle;
        else high = middle;
    }
    return &ctx->modules[low];
}

/* The module of this build with a name; NULL if there is none. */
TcModule *tc_source_module(const TcContext *ctx, StrView name) {
    for (uint32_t i = 0; i < ctx->module_count; ++i)
        if (sv_eq(ctx->modules[i].source.name, name)) return &ctx->modules[i];
    return NULL;
}

/* ---- Names ---- */

typedef struct NameSet {
    StrView *slots;
    uint32_t cap;
} NameSet;

static uint32_t name_slot(const NameSet *set, StrView name) {
    uint32_t hash = 2166136261u;
    for (uint32_t i = 0; i < name.len; ++i) hash = (hash ^ (unsigned char)name.ptr[i]) * 16777619u;
    uint32_t i = (hash ^ (hash >> 15)) & (set->cap - 1u);
    while (set->slots[i].len && !sv_eq(set->slots[i], name)) i = (i + 1u) & (set->cap - 1u);
    return i;
}

static StrView type_name(const AstDecl *d) {
    if (!d) return sv_empty();
    switch (d->kind) {
        case DECL_STRUCT: case DECL_CLASS: case DECL_ENUM: case DECL_PROTOCOL: case DECL_ACTOR:
            return d->as.type_decl.name.name;
        case DECL_TYPEALIAS:
            return d->as.alias_decl.name.name;
        default:
            return sv_empty();
    }
}

static NameSet own_type_names(TcContext *ctx, const SourceFile *const *files, size_t count) {
    uint32_t total = 0;
    for (size_t f = 0; f < count; ++f)
        for (uint32_t i = 0; files[f] && i < files[f]->decl_count; ++i)
            if (type_name(files[f]->decls[i]).len) ++total;
    NameSet set = {.cap = 16u};
    while (set.cap < total * 2u) set.cap *= 2u;
    set.slots = ARENA_ALLOC_N(&ctx->arena, StrView, set.cap);
    memset(set.slots, 0, sizeof(StrView) * set.cap);
    for (size_t f = 0; f < count; ++f)
        for (uint32_t i = 0; files[f] && i < files[f]->decl_count; ++i) {
            StrView name = type_name(files[f]->decls[i]);
            if (name.len) set.slots[name_slot(&set, name)] = name;
        }
    return set;
}

/* Also by a type that not every file sees: names are looked up for all files in one table. */
static bool is_taken(const TcContext *ctx, StrView name) {
    for (uint32_t i = tc_first_in_bucket(ctx, name); i; i = ctx->typedefs[i - 1u].next_named) {
        const TcTypeDef *td = &ctx->typedefs[i - 1u];
        if (td->ast_decl && !td->is_local && !td->bare_name && sv_eq(td->name, name)) return true;
    }
    return false;
}

/* The name that a type declared at the top of the module being read is entered with. */
StrView tc_module_type_name(TcContext *ctx, const AstDecl *d, StrView name) {
    const TcModule *m = ctx->reading;
    if (!m) return name;
    NameSet own = {ctx->own_type_names, ctx->own_type_name_cap};
    const bool nameable = m->tested ? !(d->mods & (MOD_PRIVATE | MOD_FILEPRIVATE)) : !tc_needs_testable(ctx, d, 0);
    const bool plain = nameable && m->direct && !own.slots[name_slot(&own, name)].len && !is_taken(ctx, name);
    if (plain) return name;
    return sv_from_cstr(tc_arena_printf(&ctx->arena, "%.*s.%.*s", (int)m->source.name.len, m->source.name.ptr,
                                        (int)name.len, name.ptr));
}

static bool module_imports(const TcModule *m, StrView name) {
    for (uint32_t i = 0; i < m->import_count; ++i)
        if (tc_path_names(m->imports[i], name)) return true;
    return false;
}

/* A type of this build that code in an imported file means by a bare name: one of
 * its own module, or one that its module imports. */
uint32_t tc_find_module_type(const TcContext *ctx, StrView name) {
    const TcModule *m = tc_module_of_file(ctx, ctx->cur_file);
    uint32_t other = TC_NO_INDEX;
    for (uint32_t i = tc_first_in_bucket(ctx, name); m && i; i = ctx->typedefs[i - 1u].next_named) {
        const TcTypeDef *td = &ctx->typedefs[i - 1u];
        if (td->parent || td->is_local || !td->ast_decl || !tc_is_imported(td->file) ||
            !sv_eq(tc_last_name(td->name), name) || tc_hidden_type(ctx, td)) continue;
        if (sv_eq(td->module, m->source.name)) return i - 1u;
        const TcModule *home = tc_module_of_file(ctx, td->file);
        if (ctx->views && home) {
            if (tc_file_imports_name(ctx, ctx->cur_file, home, name, TC_SCOPED_TYPE)) other = i - 1u;
        } else if (module_imports(m, td->module)) {
            other = i - 1u;
        }
    }
    return other;
}

bool tc_is_own_module(const TcContext *ctx, StrView name) {
    if (!tc_is_imported(ctx->cur_file)) return ctx->opts.module_name && sv_eq_cstr(name, ctx->opts.module_name);
    const TcModule *m = tc_module_of_file(ctx, ctx->cur_file);
    return m && sv_eq(m->source.name, name);
}

uint32_t tc_find_own_type(TcContext *ctx, StrView name) {
    if (tc_is_imported(ctx->cur_file)) return tc_find_module_type(ctx, name);
    uint32_t tid = tc_find_exact_type(ctx, name, true);
    return tid != TC_NO_INDEX && !tc_is_imported(ctx->typedefs[tid].file) ? tid : TC_NO_INDEX;
}

bool tc_is_own_symbol(const TcSymbol *symbol) {
    return symbol->ast_decl && !symbol->image_id && !symbol->is_local && !tc_is_imported(symbol->file);
}

TcSymbol *tc_find_own_symbol(const TcContext *ctx, StrView name, TcSymKind kind) {
    TcSymbol *s = tc_first_symbol_named(ctx, &ctx->global_scope, name);
    while (s && (s->kind != kind || !tc_is_own_symbol(s))) s = tc_next_symbol_named(ctx, &ctx->global_scope, s);
    return s;
}

/* ---- Order ---- */

static void collect_imports(TcContext *ctx, TcModule *m) {
    uint32_t count = 0;
    for (size_t f = 0; f < m->source.file_count; ++f)
        for (uint32_t i = 0; m->source.files[f] && i < m->source.files[f]->decl_count; ++i)
            if (m->source.files[f]->decls[i] && m->source.files[f]->decls[i]->kind == DECL_IMPORT) ++count;
    m->imports = ARENA_ALLOC_N(&ctx->arena, StrView, count + 1u);
    m->read = 0;
    m->exports = ARENA_ALLOC_N(&ctx->arena, bool, count + 1u);
    memset(m->exports, 0, sizeof(*m->exports) * (count + 1u));
    for (size_t f = 0; f < m->source.file_count; ++f)
        for (uint32_t i = 0; m->source.files[f] && i < m->source.files[f]->decl_count; ++i) {
            const AstDecl *d = m->source.files[f]->decls[i];
            if (!d || d->kind != DECL_IMPORT) continue;
            uint32_t k = 0;
            while (k < m->import_count && !sv_eq(m->imports[k], d->as.import_decl.path)) ++k;
            if (k == m->import_count) m->imports[m->import_count++] = d->as.import_decl.path;
            m->exports[k] |= tc_exports_again(d);
        }
}

/* What a direct import exports again is imported too, transitively, also when it is a module of the library table. */
static void add_exported(TcContext *ctx, const TcModule *m, bool *visited) {
    if (!m) return;
    if (visited) {
        const size_t idx = (size_t)(m - ctx->modules);
        if (idx < ctx->module_count) {
            if (visited[idx]) return;
            visited[idx] = true;
        }
    }
    for (size_t f = 0; f < m->source.file_count; ++f)
        for (uint32_t i = 0; m->source.files[f] && i < m->source.files[f]->decl_count; ++i) {
            const AstDecl *d = m->source.files[f]->decls[i];
            if (!d || d->kind != DECL_IMPORT || !tc_exports_again(d)) continue;
            tc_add_import(ctx, d->as.import_decl.path);
            const char *dot = d->as.import_decl.path.len ? memchr(d->as.import_decl.path.ptr, '.', d->as.import_decl.path.len) : NULL;
            const StrView top = dot ? sv_make(d->as.import_decl.path.ptr, (uint32_t)(dot - d->as.import_decl.path.ptr)) : d->as.import_decl.path;
            add_exported(ctx, tc_source_module(ctx, top), visited);
        }
}

/* Whether type `i` is one of another module at its top, and the current file can mean it by `name`. */
static bool is_usable(const TcContext *ctx, uint32_t i, StrView name) {
    const TcTypeDef *td = &ctx->typedefs[i];
    return !td->parent && !td->is_local && td->ast_decl && tc_is_imported(td->file) && sv_eq(tc_last_name(td->name), name) &&
           tc_file_imports_name(ctx, ctx->cur_file, tc_module_of_file(ctx, td->file), name, TC_SCOPED_TYPE) && !tc_hidden_type(ctx, td);
}

/* `first` is what a name means in this module, or TC_NO_INDEX. If it is a type of another module, the current file has to
 * import that one and be allowed to use the type. Two files can mean different types by one name. */
uint32_t tc_find_imported_type(TcContext *ctx, StrView name, uint32_t first) {
    if (!ctx->module_count || ctx->cur_file >= ctx->own_file_count) return first;
    if (first != TC_NO_INDEX) {
        const TcTypeDef *td = &ctx->typedefs[first];
        const TcModule *m = tc_module_of_file(ctx, td->file);
        if (!m || !td->ast_decl) return first;
        const bool imported = td->parent ? tc_file_imports(ctx, ctx->cur_file, m)
                                         : tc_file_imports_name(ctx, ctx->cur_file, m, name, TC_SCOPED_TYPE);
        if (imported && (td->parent || !tc_hidden_type(ctx, td)) &&
            !tc_spi_hidden(ctx, td->ast_decl, td->file)) return first;
    }
    for (uint32_t i = tc_first_in_bucket(ctx, name); i; i = ctx->typedefs[i - 1u].next_named)
        if (is_usable(ctx, i - 1u, name)) return i - 1u;
    return TC_NO_INDEX;
}

/* The other types that this file can mean by the name of an imported one. None goes before the others: a type
 * annotation is ambiguous then, but `Name(...)` takes the initializer that fits. */
uint32_t tc_rival_types(TcContext *ctx, StrView name, uint32_t first, uint32_t **rivals) {
    if (!ctx->module_count || ctx->cur_file >= ctx->own_file_count || first >= ctx->typedef_count ||
        !tc_is_imported(ctx->typedefs[first].file) || !ctx->typedefs[first].ast_decl || ctx->typedefs[first].parent) return 0;
    TcNameRef library = {.tid = TC_NO_INDEX};
    if (ctx->opts.image) (void)tc_image_library_type(ctx, name, &library);
    uint32_t count = 0;
    for (uint32_t i = tc_first_in_bucket(ctx, name); i; i = ctx->typedefs[i - 1u].next_named) ++count;
    *rivals = ARENA_ALLOC_N(&ctx->arena, uint32_t, count + 1u);
    count = 0;
    if (library.tid != TC_NO_INDEX && module_rank(ctx->typedefs[library.tid].module) >= module_rank(ctx->typedefs[first].module))
        (*rivals)[count++] = library.tid;
    for (uint32_t i = tc_first_in_bucket(ctx, name); i; i = ctx->typedefs[i - 1u].next_named)
        if (i - 1u != first && is_usable(ctx, i - 1u, name)) (*rivals)[count++] = i - 1u;
    return count;
}

/* A module comes after everything that it imports. */
static void order_module(TcContext *ctx, uint32_t index, uint32_t *order, uint32_t *count) {
    TcModule *m = &ctx->modules[index];
    if (m->ordered) return;
    m->ordered = true;
    for (uint32_t i = 0; i < ctx->module_count; ++i) {
        const TcSourceModule *other = &ctx->modules[i].source;
        const bool underlying = !m->source.from_c && other->from_c && sv_eq(m->source.name, other->name);
        if (i != index && (underlying || module_imports(m, other->name))) order_module(ctx, i, order, count);
    }
    order[(*count)++] = index;
}

static void read_module(TcContext *ctx, uint32_t index) {
    TcModule *m = &ctx->modules[index];
    StrView *imports = ctx->imports;
    uint32_t count = ctx->import_count, cap = ctx->import_cap, set = ctx->import_set;
    ctx->imports = NULL;
    ctx->import_count = ctx->import_cap = 0;
    ctx->import_set = index + 1u;
    for (uint32_t i = 0; i < count; ++i) tc_add_import(ctx, imports[i]);
    ctx->type_epoch++; /* names mean something else inside the module */
    ctx->reading = m;
    (void)tc_hoist_files(ctx, m->source.files, m->source.file_count, m->first_file);
    ctx->reading = NULL;
    free(ctx->imports);
    ctx->imports = imports;
    ctx->import_count = count;
    ctx->import_cap = cap;
    ctx->import_set = set;
    ctx->type_epoch++;
}

/* Reads the modules that the files of this module reach through their imports. */
void tc_read_modules(TcContext *ctx, const SourceFile *const *files, size_t count) {
    if (!ctx->module_count) return;
    for (uint32_t i = 0; i < ctx->module_count; ++i) {
        TcModule *m = &ctx->modules[i];
        collect_imports(ctx, m);
        m->same_package = ctx->opts.package && sv_eq_cstr(m->source.package, ctx->opts.package);
    }
    for (uint32_t i = 0; i < ctx->module_count; ++i) {
        if (!ctx->modules[i].source.package.len) continue;
        for (uint32_t j = i + 1u; j < ctx->module_count; ++j) {
            if (sv_eq(ctx->modules[i].source.package, ctx->modules[j].source.package)) {
                ctx->modules[i].shared_package = true;
                ctx->modules[j].shared_package = true;
            }
        }
    }
    bool *direct = ARENA_ALLOC_N(&ctx->arena, bool, ctx->module_count);
    memset(direct, 0, sizeof(*direct) * ctx->module_count);
    for (size_t f = 0; f < count; ++f) tc_mark_imports(ctx, files[f], direct);
    for (uint32_t i = 0; i < ctx->module_count; ++i) ctx->modules[i].direct = direct[i];
    tc_find_tested_modules(ctx, files, count);
    tc_note_spi(ctx);
    NameSet own = own_type_names(ctx, files, count);
    ctx->own_type_names = own.slots;
    ctx->own_type_name_cap = own.cap;
    uint32_t *order = ARENA_ALLOC_N(&ctx->arena, uint32_t, ctx->module_count), ordered = 0;
    for (uint32_t i = 0; i < ctx->module_count; ++i)
        if (ctx->modules[i].direct) order_module(ctx, i, order, &ordered);
    for (uint32_t i = 0; i < ordered; ++i) read_module(ctx, order[i]);
    bool *visited = ARENA_ALLOC_N(&ctx->arena, bool, ctx->module_count);
    memset(visited, 0, sizeof(*visited) * ctx->module_count);
    for (uint32_t i = 0; i < ctx->module_count; ++i)
        if (ctx->modules[i].direct) add_exported(ctx, &ctx->modules[i], visited);
    ctx->cur_file = 0;
}
