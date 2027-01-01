/*
 * dcl_evolve.c: what a module promises to those that use it without being compiled together with it: which layouts it keeps
 * (library evolution), since when a declaration is there, and who may see it at all (@_spi).
 */
#include "avail_words.h"
#include "dcl_in.h"
#include "spi_words.h"

#include <stdlib.h>

/* ---- Layouts ---- */

/* `@usableFromInline`, or `public` in a type that is only that. */
static bool is_opened(const Dcl *d) {
    return dcl_has_attr(dcl_attrs(d), "@usableFromInline") || dcl_rec(d)->formal >= DCL_PACKAGE;
}

bool dcl_is_exported(const Dcl *d) {
    if (dcl_rec(d)->local) return false;
    if (d->access >= DCL_PACKAGE) return true;
    if (d->access <= DCL_FILEPRIVATE || !is_opened(d)) return false;
    const Dcl *around = d->parent;
    if (around && around->kind == DCL_EXTENSION) around = dcl_rec(around)->body->nominal;
    return around && (around->kind == DCL_MODULE || dcl_is_exported(around));
}

bool dcl_promises_layout(const Dcl *type) {
    if (type->flags & DCL_F_FROZEN) return true;
    const AstAttrList attrs = dcl_attrs(type);
    if (type->kind == DCL_ENUM && ((type->flags & DCL_F_OBJC) || dcl_has_attr(attrs, "@objc"))) return true;
    return dcl_has_attr(attrs, "@frozen") || dcl_has_attr(attrs, "@_fixed_layout") || !dcl_is_exported(type);
}

/* ---- Since when ---- */

uint32_t dcl_stated_version(OneCx *cx, const Dcl *d) {
    const AvailTarget target = {.platform = cx->options->platform, .min_os = cx->options->min_os,
                                .language_mode = cx->options->language_mode,
                                .language_mode_minor = cx->options->language_mode_minor};
    const AstAttrList attrs = dcl_attrs(d);
    Avail a;
    return attrs.count && avail_of_attributes(&attrs, &target, &a) ? a.introduced : 0;
}

bool dcl_is_weakly_imported(OneCx *cx, const Dcl *d) {
    (void)cx;
    const DclMod *mod = dcl_rec(d)->mod;
    return mod && mod->weakly_imported;
}

/* ---- @_spi ---- */

/* The groups that `d` names itself, else those of what it stands in; an extension without any has those of its type. */
static const Dcl *states_groups(const Dcl *d) {
    while (d && d->kind != DCL_MODULE) {
        const AstAttrList attrs = dcl_attrs(d);
        if (spi_has_group(&attrs)) return d;
        const DclBody *body = dcl_rec(d)->body;
        d = d->kind == DCL_EXTENSION && body && body->nominal ? body->nominal : d->parent;
    }
    return NULL;
}

typedef struct ModList { const DclMod **items; uint32_t count, cap; } ModList;

static bool add_mod(ModList *seen, const DclMod *mod) {
    for (uint32_t i = 0; i < seen->count; i++)
        if (seen->items[i] == mod) return false;
    if (seen->count == seen->cap) {
        seen->cap = seen->cap ? seen->cap * 2u : 16u;
        seen->items = realloc(seen->items, seen->cap * sizeof *seen->items);
        if (!seen->items) abort();
    }
    seen->items[seen->count++] = mod;
    return true;
}

/* Whether an import of `from` brings `to`: that module itself or one that it re-exports. */
static bool leads_to(const DclMod *from, const DclMod *to) {
    if (from == to) return true;
    if (!from) return false;
    ModList seen = {0};
    bool found = false;
    (void)add_mod(&seen, from);
    for (uint32_t n = 0; n < seen.count && !found; n++) {
        const DclMod *mod = seen.items[n];
        for (uint32_t i = 0; i < mod->files.count; i++) {
            const DclFile *file = mod->files.items[i];
            for (uint32_t k = 0; k < file->imports.count; k++) {
                const DclImport *import = &file->imports.items[k];
                if (!import->exported || !import->mod) continue;
                found |= import->mod == to;
                (void)add_mod(&seen, import->mod);
            }
        }
    }
    free(seen.items);
    return found;
}

/* A second, ordinary path to a declaration makes it available to clients.
 * Import visibility applies to the module even for a scoped import. */
const DclImport *dcl_implementation_import(const Dcl *d, const DclFile *from) {
    if (!from || !from->has_implementation_only || !d) return NULL;
    const DclMod *to = dcl_rec(d)->mod;
    if (!to || to == from->mod) return NULL;
    const DclImport *restricted = NULL;
    for (uint32_t i = 0; i < from->imports.count; ++i) {
        const DclImport *imp = &from->imports.items[i];
        if (imp->mod != to && (!imp->mod || !imp->mod->files.count)) continue;
        if (!leads_to(imp->mod, to)) continue;
        if (!imp->implementation_only) return NULL;
        restricted = imp;
    }
    return restricted;
}

bool dcl_is_foreign_spi(const Dcl *d, const DclFile *from) {
    if (dcl_from_image(d) || dcl_rec(d)->mod == from->mod) return false;       /* no interface of the SDK shows any */
    const Dcl *states = states_groups(d);
    if (!states) return false;
    const AstAttrList groups = dcl_attrs(states);
    for (uint32_t i = 0; i < from->imports.count; i++) {
        const DclImport *import = &from->imports.items[i];
        if (import->spi && spi_share_group(import->spi, &groups) && leads_to(import->mod, dcl_rec(d)->mod)) return false;
    }
    return true;
}
