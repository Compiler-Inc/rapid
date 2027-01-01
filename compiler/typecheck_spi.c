#include "typecheck_internal.h"
#include "spi_words.h"

/* Declarations of other modules of the build that only files with `@_spi(Group) import` may use. Which ones those are is
 * worked out once, when the modules are read; whether a file may use one is asked for each file. */

typedef struct Entry { const AstDecl *decl; const AstAttrList *groups; } Entry;
typedef struct Named { StrView path; const AstAttrList *groups; struct Named *next; } Named;

/* Whether a file may use what these groups name. The attributes belong to one declaration, so to one module. */
typedef struct Answer { const AstAttrList *groups; uint32_t file; bool hidden; } Answer;

struct TcSpi {
    Entry *slots;                  /* open addressing */
    uint32_t used, cap;
    Named *types[256];             /* of the module being walked, for its extensions, by hash */
    Answer answers[256];           /* the last ones, by hash */
};

static uint32_t bucket_of(StrView path) {
    uint32_t h = 2166136261u;
    for (uint32_t i = 0; i < path.len; ++i) h = (h ^ (unsigned char)path.ptr[i]) * 16777619u;
    return (h ^ h >> 16) & 255u;
}

static uint32_t slot_of(const Entry *slots, uint32_t cap, const AstDecl *d) {
    const uint64_t h = (uint64_t)(uintptr_t)d * 0x9E3779B97F4A7C15ull;
    uint32_t i = (uint32_t)(h >> 32) & (cap - 1u);
    while (slots[i].decl && slots[i].decl != d) i = (i + 1u) & (cap - 1u);
    return i;
}

static void put(TcContext *ctx, const AstDecl *d, const AstAttrList *groups) {
    struct TcSpi *spi = ctx->spi;
    if (spi->used * 2u >= spi->cap) {
        const uint32_t cap = spi->cap ? spi->cap * 2u : 64u;
        Entry *slots = ARENA_ALLOC_N(&ctx->arena, Entry, cap);
        memset(slots, 0, sizeof(*slots) * cap);
        for (uint32_t i = 0; i < spi->cap; ++i)
            if (spi->slots[i].decl) slots[slot_of(slots, cap, spi->slots[i].decl)] = spi->slots[i];
        spi->slots = slots;
        spi->cap = cap;
    }
    Entry *at = &spi->slots[slot_of(spi->slots, spi->cap, d)];
    if (!at->decl) spi->used++;
    *at = (Entry){d, groups};
}

static bool holds_members(const AstDecl *d) {
    return d->kind == DECL_STRUCT || d->kind == DECL_CLASS || d->kind == DECL_ENUM || d->kind == DECL_ACTOR ||
           d->kind == DECL_PROTOCOL || d->kind == DECL_EXTENSION;
}

/* What an extension extends, `A.B`; empty for anything without a plain path. */
static StrView path_of_type(TcContext *ctx, const AstType *t) {
    if (!t) return sv_empty();
    if (t->kind != TYPE_NAMED) return sv_empty();
    const StrView name = t->as.named.name.name;
    if (!t->as.named.base) return name;
    const StrView base = path_of_type(ctx, t->as.named.base);
    return base.len ? sv_from_cstr(tc_arena_printf(&ctx->arena, "%.*s.%.*s", (int)base.len, base.ptr, (int)name.len, name.ptr))
                    : sv_empty();
}

static const AstAttrList *groups_of_type(const struct TcSpi *spi, StrView path) {
    for (const Named *n = spi->types[bucket_of(path)]; n; n = n->next)
        if (sv_eq(n->path, path)) return n->groups;
    return NULL;
}

/* The groups that a declaration names itself, else those of what it stands in; an extension without any has those of its type. */
static void walk(TcContext *ctx, AstDecl *const *decls, uint32_t count, StrView around, const AstAttrList *inherited, bool extensions) {
    struct TcSpi *spi = ctx->spi;
    for (uint32_t i = 0; i < count; ++i) {
        const AstDecl *d = decls[i];
        if (!d || d->kind == DECL_IMPORT) continue;
        const bool top_extension = d->kind == DECL_EXTENSION;
        if (!around.len && top_extension != extensions) continue;
        const AstAttrList *groups = spi_has_group(&d->attrs) ? &d->attrs : inherited;
        StrView path = around;
        if (top_extension) {
            path = path_of_type(ctx, d->as.type_decl.ext_type);
            if (!groups) groups = groups_of_type(spi, path);
        } else if (holds_members(d)) {
            const StrView name = d->as.type_decl.name.name;
            path = !around.len ? name : sv_from_cstr(tc_arena_printf(&ctx->arena, "%.*s.%.*s", (int)around.len, around.ptr,
                                                                     (int)name.len, name.ptr));
            if (groups) {
                Named *n = ARENA_ALLOC(&ctx->arena, Named);
                Named **bucket = &spi->types[bucket_of(path)];
                *n = (Named){path, groups, *bucket};
                *bucket = n;
            }
        }
        if (groups) put(ctx, d, groups);
        if (holds_members(d))
            walk(ctx, d->as.type_decl.members, d->as.type_decl.member_count, path.len ? path : sv_from_cstr("?"), groups, false);
    }
}

/* Most modules have no such declaration, and then nothing is walked. */
static bool names_a_group(AstDecl *const *decls, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) {
        const AstDecl *d = decls[i];
        if (!d || d->kind == DECL_IMPORT) continue;
        if (spi_has_group(&d->attrs)) return true;
        if (holds_members(d) && names_a_group(d->as.type_decl.members, d->as.type_decl.member_count)) return true;
    }
    return false;
}

void tc_note_spi(TcContext *ctx) {
    for (uint32_t m = 0; m < ctx->module_count; ++m) {
        const TcSourceModule *source = &ctx->modules[m].source;
        bool any = false;
        for (size_t f = 0; f < source->file_count && !any; ++f)
            any = source->files[f] && names_a_group(source->files[f]->decls, source->files[f]->decl_count);
        if (!any) continue;
        if (!ctx->spi) {
            ctx->spi = ARENA_ALLOC(&ctx->arena, struct TcSpi);
            memset(ctx->spi, 0, sizeof(*ctx->spi));
        }
        memset(ctx->spi->types, 0, sizeof(ctx->spi->types));
        for (int extensions = 0; extensions < 2; ++extensions)       /* the types come first: their extensions ask for them */
            for (size_t f = 0; f < source->file_count; ++f)
                if (source->files[f])
                    walk(ctx, source->files[f]->decls, source->files[f]->decl_count, sv_empty(), NULL, extensions);
    }
}

bool tc_is_spi(const TcContext *ctx, const AstDecl *d) {
    return ctx->spi && d && ctx->spi->slots[slot_of(ctx->spi->slots, ctx->spi->cap, d)].decl;
}

static bool is_foreign_group(const TcContext *ctx, const AstAttrList *groups, uint32_t file) {
    const TcModule *owner = tc_module_of_file(ctx, file), *here = tc_module_of_file(ctx, ctx->cur_file);
    if (owner == here) return false;
    const SourceFile *source = here ? here->source.files[ctx->cur_file - here->first_file]
                                    : ctx->cur_file < ctx->own_file_count ? ctx->own_files[ctx->cur_file] : NULL;
    for (uint32_t i = 0; source && i < source->decl_count; ++i) {
        const AstDecl *import = source->decls[i];
        if (import && import->kind == DECL_IMPORT && spi_share_group(&import->attrs, groups) &&
            tc_import_leads_to(ctx, import->as.import_decl.path, owner)) return false;
    }
    return source != NULL;
}

bool tc_spi_hidden(const TcContext *ctx, const AstDecl *d, uint32_t file) {
    if (!ctx->spi || !d || !tc_is_imported(file)) return false;
    const Entry *e = &ctx->spi->slots[slot_of(ctx->spi->slots, ctx->spi->cap, d)];
    if (!e->decl) return false;
    const uintptr_t at = (uintptr_t)e->groups;
    Answer *a = &ctx->spi->answers[(at >> 4 ^ at >> 12 ^ ctx->cur_file) & 255u];
    if (a->groups != e->groups || a->file != ctx->cur_file)
        *a = (Answer){e->groups, ctx->cur_file, is_foreign_group(ctx, e->groups, file)};
    return a->hidden;
}
