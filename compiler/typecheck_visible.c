#include "typecheck_internal.h"
#include "typecheck_image.h"

/* What the code of one file sees of the other files and modules of the build.
 *
 * `private` and `fileprivate` belong to a file. What is internal to another module of the build is seen by exactly the
 * files that import that module with @testable, whatever the files beside them say. The declarations of a module are
 * entered once for all files, so each of them only remembers that it needs such an import (`needs_testable`), and
 * every lookup asks here. What an @_spi group hides is in typecheck_spi.c, and is asked for here too.
 *
 * A file does not see such a name through a module in between: @testable counts for the module that it names. */

typedef struct TcScopedImport {
    const bool *mods;   /* per module: reached by this scoped import (direct + unscoped @_exported), NULL if external */
    StrView path;       /* full import path (e.g. "Mod.Name") */
    StrView member;     /* declaration name after the last '.' */
    StrView kind;       /* e.g. "enum", "struct", "func", "var", "let" */
} TcScopedImport;

typedef struct TcScopedList {
    TcScopedImport *items;
    uint32_t count, cap;
} TcScopedList;

typedef struct TcFileView {
    const bool *imported;          /* per module: this file imports it, or another one that exports it again */
    const bool *imported_all;      /* per module: this file imports it without a declaration filter */
    const bool *testable;          /* per module: this file imports it with @testable */
    const TcScopedImport *scoped;  /* scoped imports visible in this file */
    uint32_t scoped_count;
} TcFileView;

/* `import struct Lib.Box` is an import of Lib. */
bool tc_path_names(StrView path, StrView module) {
    return path.len >= module.len && !memcmp(path.ptr, module.ptr, module.len) &&
           (path.len == module.len || path.ptr[module.len] == '.');
}

/* For `import <kind> Mod.Name`, returns `Name`; otherwise empty. */
static StrView scoped_member(const AstDecl *d) {
    if (!d || !d->as.import_decl.import_kind.len) return sv_empty();
    StrView path = d->as.import_decl.path;
    for (uint32_t i = path.len; i > 0; --i) {
        if (path.ptr[i - 1u] == '.') return sv_make(path.ptr + i, path.len - i);
    }
    return sv_empty();
}

static bool scoped_kind_matches(StrView kind, TcScopedTarget target) {
    switch (target) {
        case TC_SCOPED_TYPE:
            return sv_eq_cstr(kind, "struct") || sv_eq_cstr(kind, "class") || sv_eq_cstr(kind, "enum") ||
                   sv_eq_cstr(kind, "protocol") || sv_eq_cstr(kind, "typealias") || sv_eq_cstr(kind, "actor");
        case TC_SCOPED_FUNC:
            return sv_eq_cstr(kind, "func");
        case TC_SCOPED_VAR:
            return sv_eq_cstr(kind, "var") || sv_eq_cstr(kind, "let");
    }
    return false;
}

static void push_scoped(Arena *arena, TcScopedList *list, const bool *mods, StrView path, StrView member, StrView kind) {
    if (list->count == list->cap) {
        uint32_t next = list->cap ? list->cap * 2u : 4u;
        TcScopedImport *items = ARENA_ALLOC_N(arena, TcScopedImport, next);
        if (list->count) memcpy(items, list->items, sizeof(*items) * list->count);
        list->items = items;
        list->cap = next;
    }
    list->items[list->count++] = (TcScopedImport){mods, path, member, kind};
}

static bool has_attribute(const AstDecl *d, const char *name) {
    for (uint32_t i = 0; i < d->attrs.count; ++i)
        if (sv_eq_cstr(d->attrs.items[i].name, name)) return true;
    return false;
}

/* An import that hands on what it brings. `public import` does not. */
bool tc_exports_again(const AstDecl *import) {
    return has_attribute(import, "@_exported");
}

/* The modules that an import of `path` brings, with those that they export again. */
static void mark_imported(const TcContext *ctx, StrView path, bool *marked, uint32_t depth) {
    for (uint32_t i = 0; i < ctx->module_count && depth < 32u; ++i) {
        const TcModule *m = &ctx->modules[i];
        if (marked[i] || !tc_path_names(path, m->source.name)) continue;
        marked[i] = true;
        for (size_t f = 0; f < m->source.file_count; ++f)
            for (uint32_t k = 0; m->source.files[f] && k < m->source.files[f]->decl_count; ++k) {
                const AstDecl *d = m->source.files[f]->decls[k];
                if (d && d->kind == DECL_IMPORT && tc_exports_again(d))
                    mark_imported(ctx, d->as.import_decl.path, marked, depth + 1u);
            }
    }
}

static void mark_view_import(const TcContext *ctx, Arena *arena, StrView path, StrView member, StrView kind,
                             bool *imported, bool *imported_all, TcScopedList *scoped, uint32_t depth) {
    if (depth >= 32u) return;
    if (!member.len) {
        for (uint32_t i = 0; i < ctx->module_count; ++i) {
            const TcModule *m = &ctx->modules[i];
            if (imported_all[i] || !tc_path_names(path, m->source.name)) continue;
            imported[i] = true;
            imported_all[i] = true;
            for (size_t f = 0; f < m->source.file_count; ++f)
                for (uint32_t k = 0; m->source.files[f] && k < m->source.files[f]->decl_count; ++k) {
                    const AstDecl *d = m->source.files[f]->decls[k];
                    if (d && d->kind == DECL_IMPORT && tc_exports_again(d))
                        mark_view_import(ctx, arena, d->as.import_decl.path, scoped_member(d),
                                         d->as.import_decl.import_kind, imported, imported_all, scoped, depth + 1u);
                }
        }
        return;
    }
    bool *mods = ARENA_ALLOC_N(arena, bool, ctx->module_count);
    memset(mods, 0, sizeof(*mods) * ctx->module_count);
    bool any = false;
    for (uint32_t i = 0; i < ctx->module_count; ++i) {
        const TcModule *m = &ctx->modules[i];
        if (!tc_path_names(path, m->source.name)) continue;
        any = true;
        imported[i] = true;
        mods[i] = true;
        for (size_t f = 0; f < m->source.file_count; ++f)
            for (uint32_t k = 0; m->source.files[f] && k < m->source.files[f]->decl_count; ++k) {
                const AstDecl *d = m->source.files[f]->decls[k];
                if (!d || d->kind != DECL_IMPORT || !tc_exports_again(d)) continue;
                StrView sub_member = scoped_member(d);
                if (sub_member.len && !sv_eq(sub_member, member)) continue;
                mark_imported(ctx, d->as.import_decl.path, mods, depth + 1u);
            }
    }
    if (!any) {
        push_scoped(arena, scoped, NULL, path, member, kind);
        return;
    }
    for (uint32_t i = 0; i < ctx->module_count; ++i)
        if (mods[i]) imported[i] = true;
    push_scoped(arena, scoped, mods, path, member, kind);
}

/* What a file imports, and the modules that every file sees without an import. */
void tc_mark_imports(const TcContext *ctx, const SourceFile *file, bool *marked) {
    for (uint32_t i = 0; file && i < file->decl_count; ++i) {
        const AstDecl *d = file->decls[i];
        if (d && d->kind == DECL_IMPORT) mark_imported(ctx, d->as.import_decl.path, marked, 0);
    }
    for (uint32_t i = 0; i < ctx->module_count; ++i)
        if (ctx->modules[i].source.everywhere) mark_imported(ctx, ctx->modules[i].source.name, marked, 0);
}

bool tc_import_leads_to(const TcContext *ctx, StrView path, const TcModule *m) {
    bool *marked = calloc(ctx->module_count + 1u, sizeof(*marked));
    if (!marked) abort();
    mark_imported(ctx, path, marked, 0);
    const bool found = marked[m - ctx->modules];
    free(marked);
    return found;
}

/* Whether `module.name` can mean this function or variable of another module of the build: `module` declares it or hands
 * it on. What a library declares is always possible. */
bool tc_module_offers(const TcContext *ctx, StrView module, const TcSymbol *symbol) {
    const TcModule *home = symbol->ast_decl && !symbol->image_id ? tc_module_of_file(ctx, symbol->file) : NULL;
    return !home || tc_import_leads_to(ctx, module, home);
}

static void mark_testable(const TcContext *ctx, const SourceFile *file, bool *marked) {
    for (uint32_t i = 0; file && i < file->decl_count; ++i) {
        const AstDecl *d = file->decls[i];
        if (!d || d->kind != DECL_IMPORT || !has_attribute(d, "@testable")) continue;
        for (uint32_t m = 0; m < ctx->module_count; ++m)
            marked[m] |= tc_path_names(d->as.import_decl.path, ctx->modules[m].source.name);
    }
}

void tc_find_tested_modules(TcContext *ctx, const SourceFile *const *files, size_t count) {
    bool *marked = ARENA_ALLOC_N(&ctx->arena, bool, ctx->module_count);
    memset(marked, 0, sizeof(*marked) * ctx->module_count);
    size_t views = count;
    for (size_t f = 0; f < count; ++f) mark_testable(ctx, files[f], marked);
    for (uint32_t i = 0; i < ctx->module_count; ++i) {
        const TcSourceModule *m = &ctx->modules[i].source;
        for (size_t f = 0; f < m->file_count; ++f) mark_testable(ctx, m->files[f], marked);
        views += m->file_count;
    }
    for (uint32_t i = 0; i < ctx->module_count; ++i) ctx->modules[i].tested = marked[i];
    ctx->views = ARENA_ALLOC_N(&ctx->arena, TcFileView, views);
    memset(ctx->views, 0, sizeof(*ctx->views) * views);
    ctx->own_files = files;
    ctx->own_file_count = count;
}

/* The files of the program are numbered first, then those of the modules in their order. */
static const TcFileView *view_of(const TcContext *ctx, uint32_t file) {
    const TcModule *in = tc_module_of_file(ctx, file);
    const size_t at = in ? ctx->own_file_count + (file - TC_IMPORTED_FILES) : file;
    TcFileView *view = &ctx->views[at];
    if (view->imported) return view;
    const SourceFile *source = in ? in->source.files[file - in->first_file] : ctx->own_files[file];
    Arena *arena = (Arena *)(uintptr_t)&ctx->arena; /* only remembers an answer */
    bool *imported = ARENA_ALLOC_N(arena, bool, ctx->module_count);
    bool *imported_all = ARENA_ALLOC_N(arena, bool, ctx->module_count);
    bool *testable = ARENA_ALLOC_N(arena, bool, ctx->module_count);
    memset(imported, 0, sizeof(*imported) * ctx->module_count);
    memset(imported_all, 0, sizeof(*imported_all) * ctx->module_count);
    memset(testable, 0, sizeof(*testable) * ctx->module_count);
    TcScopedList scoped = {0};
    for (uint32_t i = 0; source && i < source->decl_count; ++i) {
        const AstDecl *d = source->decls[i];
        if (d && d->kind == DECL_IMPORT)
            mark_view_import(ctx, arena, d->as.import_decl.path, scoped_member(d),
                             d->as.import_decl.import_kind, imported, imported_all, &scoped, 0);
    }
    for (uint32_t i = 0; i < ctx->module_count; ++i)
        if (ctx->modules[i].source.everywhere)
            mark_view_import(ctx, arena, ctx->modules[i].source.name, sv_empty(), sv_empty(),
                             imported, imported_all, &scoped, 0);
    const SourceFile *const *siblings = in ? in->source.files : ctx->own_files;
    const size_t sibling_count = in ? in->source.file_count : ctx->own_file_count;
    for (size_t i = 0; i < sibling_count; ++i) {
        const SourceFile *other = siblings[i];
        for (uint32_t k = 0; other && k < other->decl_count; ++k) {
            const AstDecl *d = other->decls[k];
            if (d && d->kind == DECL_IMPORT && tc_exports_again(d))
                mark_view_import(ctx, arena, d->as.import_decl.path, scoped_member(d),
                                 d->as.import_decl.import_kind, imported, imported_all, &scoped, 0);
        }
    }
    mark_testable(ctx, source, testable);
    *view = (TcFileView){imported, imported_all, testable, scoped.items, scoped.count};
    return view;
}

bool tc_file_imports(const TcContext *ctx, uint32_t file, const TcModule *module) {
    return view_of(ctx, file)->imported[module - ctx->modules];
}

bool tc_file_imports_name(const TcContext *ctx, uint32_t file, const TcModule *module, StrView name,
                          TcScopedTarget target) {
    const TcFileView *view = view_of(ctx, file);
    const size_t mi = (size_t)(module - ctx->modules);
    if (!view->imported[mi]) return false;
    if (view->imported_all[mi]) return true;
    for (uint32_t i = 0; i < view->scoped_count; ++i) {
        const TcScopedImport *s = &view->scoped[i];
        if (s->mods && s->mods[mi] && sv_eq(s->member, name) && scoped_kind_matches(s->kind, target)) return true;
    }
    return false;
}

/* If the current file has a unique scoped type import naming `name`, return its typedef index. */
uint32_t tc_find_scoped_type(TcContext *ctx, StrView name) {
    if (!ctx->views || (!tc_is_imported(ctx->cur_file) && ctx->cur_file >= ctx->own_file_count)) return TC_NO_INDEX;
    const TcFileView *view = view_of(ctx, ctx->cur_file);
    if (!view->scoped_count) return TC_NO_INDEX;
    uint32_t found = TC_NO_INDEX;
    for (uint32_t si = 0; si < view->scoped_count; ++si) {
        const TcScopedImport *s = &view->scoped[si];
        if (!sv_eq(s->member, name) || !scoped_kind_matches(s->kind, TC_SCOPED_TYPE)) continue;
        if (s->mods) {
            for (uint32_t i = tc_first_in_bucket(ctx, name); i; i = ctx->typedefs[i - 1u].next_named) {
                const TcTypeDef *td = &ctx->typedefs[i - 1u];
                if (td->parent || td->is_local || !td->ast_decl || !tc_is_imported(td->file) ||
                    !sv_eq(tc_last_name(td->name), name) || tc_hidden_type(ctx, td)) continue;
                const TcModule *m = tc_module_of_file(ctx, td->file);
                if (!m || !s->mods[m - ctx->modules]) continue;
                const uint32_t candidate = i - 1u;
                if (found != TC_NO_INDEX && found != candidate) return TC_NO_INDEX;
                found = candidate;
            }
        } else if (ctx->opts.image) {
            uint32_t mod_len = s->path.len - s->member.len;
            if (mod_len && s->path.ptr[mod_len - 1u] == '.') mod_len--;
            if (!mod_len) continue;
            const uint32_t candidate = tc_image_type_in(ctx, sv_make(s->path.ptr, mod_len), name);
            if (candidate == TC_NO_INDEX) continue;
            if (found != TC_NO_INDEX && found != candidate) return TC_NO_INDEX;
            found = candidate;
        }
    }
    return found;
}

static uint32_t find_reexported_type_in(TcContext *ctx, StrView module, StrView name, bool *visited, uint32_t depth) {
    if (depth >= 32u) return TC_NO_INDEX;
    for (uint32_t i = 0; i < ctx->module_count; ++i) {
        const TcModule *m = &ctx->modules[i];
        if (visited[i] || !sv_eq(m->source.name, module)) continue;
        visited[i] = true;
        for (size_t f = 0; f < m->source.file_count; ++f) {
            const SourceFile *sf = m->source.files[f];
            if (!sf) continue;
            for (uint32_t k = 0; k < sf->decl_count; ++k) {
                const AstDecl *d = sf->decls[k];
                if (!d || d->kind != DECL_IMPORT || !tc_exports_again(d)) continue;
                StrView sub_member = scoped_member(d);
                if (sub_member.len && !sv_eq(sub_member, name)) continue;
                StrView target = d->as.import_decl.path;
                if (sub_member.len && target.len > sub_member.len + 1u)
                    target = sv_make(target.ptr, target.len - sub_member.len - 1u);
                uint32_t tid = ctx->opts.image ? tc_image_type_in(ctx, target, name) : TC_NO_INDEX;
                if (tid == TC_NO_INDEX) {
                    tid = tc_find_typedef_idx_in_mod(ctx, target, name);
                    if (tid != TC_NO_INDEX && !sv_eq(ctx->typedefs[tid].module, target)) tid = TC_NO_INDEX;
                }
                if (tid != TC_NO_INDEX) return tid;
                tid = find_reexported_type_in(ctx, target, name, visited, depth + 1u);
                if (tid != TC_NO_INDEX) return tid;
            }
        }
    }
    return TC_NO_INDEX;
}

/* Follow `@_exported import` edges from `module` to find a qualified type like `NIO.IOError`. */
uint32_t tc_find_reexported_type(TcContext *ctx, StrView module, StrView name) {
    if (!ctx->module_count || !module.len || !name.len) return TC_NO_INDEX;
    bool *visited = ARENA_ALLOC_N(&ctx->scratch, bool, ctx->module_count);
    memset(visited, 0, sizeof(*visited) * ctx->module_count);
    return find_reexported_type_in(ctx, module, name, visited, 0);
}

static bool hidden_here(const TcContext *ctx, const AstDecl *decl, uint32_t file, bool needs_testable) {
    if (file == ctx->cur_file) return false;
    if (decl && (decl->mods & (MOD_PRIVATE | MOD_FILEPRIVATE))) return true;
    if (tc_spi_hidden(ctx, decl, file)) return true;
    if (!needs_testable) return false;
    const TcModule *home = tc_module_of_file(ctx, file);
    const TcModule *from = tc_module_of_file(ctx, ctx->cur_file);
    if (!home || from == home) return false;
    if (decl && (decl->mods & MOD_PACKAGE) && from && from->source.package.len &&
        sv_eq(from->source.package, home->source.package)) return false;
    if (!tc_is_imported(ctx->cur_file) && ctx->cur_file >= ctx->own_file_count) return true;
    return !view_of(ctx, ctx->cur_file)->testable[home - ctx->modules];
}

bool tc_hidden_symbol(const TcContext *ctx, const TcSymbol *s) {
    return hidden_here(ctx, s->ast_decl, s->file, s->needs_testable);
}

bool tc_is_scoped_imported(const TcContext *ctx, const TcSymbol *symbol) {
    if (!symbol->ast_decl || symbol->is_local || !tc_is_imported(symbol->file) || ctx->cur_file >= ctx->own_file_count)
        return false;
    const TcFileView *view = view_of(ctx, ctx->cur_file);
    if (!view->scoped_count) return false;
    const TcModule *home = tc_module_of_file(ctx, symbol->file);
    const size_t mi = (size_t)(home - ctx->modules);
    const TcScopedTarget target = symbol->kind == TC_SYM_VAR ? TC_SCOPED_VAR : TC_SCOPED_FUNC;
    if (symbol->kind == TC_SYM_FUNC && lexer_is_operator_name(symbol->name)) return false;
    for (uint32_t i = 0; i < view->scoped_count; ++i) {
        const TcScopedImport *s = &view->scoped[i];
        if (s->mods && s->mods[mi] && sv_eq(s->member, symbol->name) && scoped_kind_matches(s->kind, target))
            return true;
    }
    return false;
}

/* A function or variable outside of types, from a module that the current file does not import. */
bool tc_is_not_imported(const TcContext *ctx, const TcSymbol *symbol) {
    if (!symbol->ast_decl || symbol->is_local || !tc_is_imported(symbol->file) || ctx->cur_file >= ctx->own_file_count) return false;
    const TcModule *home = tc_module_of_file(ctx, symbol->file);
    if (symbol->kind == TC_SYM_FUNC && !lexer_is_operator_name(symbol->name))
        return !tc_file_imports_name(ctx, ctx->cur_file, home, symbol->name, TC_SCOPED_FUNC);
    if (symbol->kind == TC_SYM_VAR)
        return !tc_file_imports_name(ctx, ctx->cur_file, home, symbol->name, TC_SCOPED_VAR);
    return !tc_file_imports(ctx, ctx->cur_file, home);
}

bool tc_hidden_type(const TcContext *ctx, const TcTypeDef *td) {
    return hidden_here(ctx, td->ast_decl, td->file, td->needs_testable);
}

/* Whether the current position is in `type`: in its body, an extension of it, or a type that stands in one of them. */
bool tc_stands_in(const TcContext *ctx, uint32_t type) {
    for (uint32_t t = ctx->cur_owner_idx; t < ctx->typedef_count;) {
        if (t == type) return true;
        const TcTypeDef *around = &ctx->typedefs[t];
        t = (around->parent ? around->parent : around->lexical) - 1u;
    }
    return false;
}

/* `private` keeps what the type `home` declares from the rest of the file, and from subclasses. */
static bool kept_inside(const TcContext *ctx, const AstDecl *decl, uint32_t home) {
    return decl && (decl->mods & MOD_PRIVATE) && home < ctx->typedef_count && !tc_stands_in(ctx, home);
}

/* A member of another module of the build that the current file does not import under MemberImportVisibility. */
static bool member_not_imported(const TcContext *ctx, const TcMemberDef *m) {
    if (!ctx->opts.members_need_import || m->image_id || !tc_is_imported(m->file) || ctx->cur_file >= ctx->own_file_count)
        return false;
    const TcModule *home = tc_module_of_file(ctx, m->file);
    return home && !tc_file_imports(ctx, ctx->cur_file, home);
}

/* Of members of one name the hidden ones are left out if there is another. Where all are hidden, those are the answer, so
 * that `x.name` can say why it is wrong; a name without a base then means what stands further out. */
bool tc_hidden_member(const TcContext *ctx, const TcMemberDef *m) {
    return hidden_here(ctx, m->ast_decl, m->file, m->needs_testable) || kept_inside(ctx, m->ast_decl, m->owner_type_idx) ||
           (m->is_file_only && m->file != ctx->cur_file) || member_not_imported(ctx, m);
}

bool tc_hidden_nested(const TcContext *ctx, const TcTypeDef *td, uint32_t home) {
    return tc_hidden_type(ctx, td) || kept_inside(ctx, td->ast_decl, home);
}

bool tc_hidden_associated(const TcContext *ctx, const TcAssociated *a, uint32_t home) {
    return hidden_here(ctx, a->decl, a->file, a->needs_testable) || kept_inside(ctx, a->decl, home);
}

/* ---- While a module is read ---- */

/* `around` are the modifiers of the extension that the declaration stands in, which its members take over. */
bool tc_needs_testable(const TcContext *ctx, const AstDecl *d, uint64_t around) {
    if (!ctx->reading) return false;
    const uint64_t levels = MOD_PUBLIC | MOD_OPEN | MOD_PACKAGE | MOD_INTERNAL | MOD_FILEPRIVATE | MOD_PRIVATE;
    const uint64_t mods = d->mods & levels ? d->mods : around;
    if (mods & (MOD_PUBLIC | MOD_OPEN)) return false;
    return !(mods & MOD_PACKAGE) || !ctx->reading->same_package;
}

/* No file of the build sees it, so it is not entered. In a module under test even private members are: which inits a
 * struct has follows from them. */
bool tc_hidden_decl(const TcContext *ctx, const AstDecl *d, uint64_t around) {
    if (!ctx->reading || ctx->reading->tested) return false;
    const uint64_t levels = MOD_PUBLIC | MOD_OPEN | MOD_PACKAGE | MOD_INTERNAL | MOD_FILEPRIVATE | MOD_PRIVATE;
    const uint64_t mods = d->mods & levels ? d->mods : around;
    if ((mods & MOD_PACKAGE) && ctx->reading->shared_package) return false;
    return tc_needs_testable(ctx, d, around);
}

/* Cases, raw values and requirements are as visible as their type. The other inits that nobody wrote are internal. */
bool tc_member_needs_testable(const TcContext *ctx, const TcTypeDef *owner, const TcMemberDef *m) {
    if (!ctx->reading || m->kind == TC_MEM_CASE) return false;
    if (!m->ast_decl) return m->kind == TC_MEM_INIT && owner->kind != TC_NOM_ENUM;
    if (owner->kind == TC_NOM_PROTOCOL && !ctx->in_extension) return false;
    return tc_needs_testable(ctx, m->ast_decl, ctx->in_extension ? ctx->reading_access : 0);
}
