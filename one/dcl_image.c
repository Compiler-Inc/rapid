/*
 * dcl_image.c: declarations of the SDK, from its image.
 *
 * A record is made when somebody asks for it, once for each id. It has the syntax tree of the declaration, so dcl_facts.c,
 * dcl_params.c and dcl_scope.c work out its types as they do for source. This file adds what the image knows better: what
 * a name in such a tree refers to, the generic signatures of the stock compiler, symbols, and how a declaration is reached.
 */
#include "dcl_image.h"
#include "avail_words.h"
#include "clang_import.h"
#include "dcl_in.h"
#include "tq.h"

#include <ctype.h>
#include <dirent.h>
#include <limits.h>
#include <mach-o/loader.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { PAGE = 256 };

typedef struct EarlierMethod {
    StrView owner, selector;
    bool is_static;
} EarlierMethod;

typedef struct EarlierMethods {
    ONE_VEC(EarlierMethod) methods;
    bool loaded;
} EarlierMethods;

typedef struct DclImages {
    SdkImage *sdk;
    bool ok, opened;
    uint32_t decl_count, module_count;
    DclRec ***pages;                     /* by SdkDeclId; pages are made when they are needed */
    DclMod **mods;                       /* by SdkModuleId */
    uint64_t **reach;                    /* by SdkModuleId: the modules that it re-exports, itself included */
    SdkScope *scope;                     /* what the files of the module import, see scope_of */
    bool *notes;                         /* modules whose versioned import names have been read */
    EarlierMethods *categories;          /* selectors from language-versioned categories, by module */
    uint32_t scope_imports;
    uint32_t scope_gen;
    bool scope_gen_valid;
    uint64_t *linked;                    /* by SdkModuleId, for that scope; see dcl_image_is_linked */
    uint8_t *abi;                        /* by SdkModuleId: 1 its own ABI name, 2 "Swift", 0 not asked yet */
    SdkScope **by_file;                  /* by file of the module: what this one imports; see dcl_imports_home_of */
    uint32_t by_file_count;
} DclImages;

static bool from_here(const DclImages *im, const Dcl *d) {
    return d && dcl_rec(d)->mod && dcl_rec(d)->mod->ops_ctx == im;
}

/* The declaration that the image has a record of: accessors and parameters are only known through it. */
static const Dcl *stored_decl(const Dcl *d) {
    while (d->kind == DCL_ACCESSOR || d->kind == DCL_PARAM) d = d->parent;
    return d;
}

/* ---- Records ---- */

static bool kind_of(AstDeclKind from, DclKind *out) {
    static const struct { AstDeclKind from; DclKind to; } table[] = {
        {DECL_STRUCT, DCL_STRUCT}, {DECL_ENUM, DCL_ENUM}, {DECL_CLASS, DCL_CLASS}, {DECL_ACTOR, DCL_ACTOR},
        {DECL_PROTOCOL, DCL_PROTOCOL}, {DECL_EXTENSION, DCL_EXTENSION}, {DECL_TYPEALIAS, DCL_TYPEALIAS},
        {DECL_ASSOCIATEDTYPE, DCL_ASSOC}, {DECL_FUNC, DCL_FUNC}, {DECL_INIT, DCL_INIT}, {DECL_DEINIT, DCL_DEINIT},
        {DECL_VAR, DCL_VAR}, {DECL_LET, DCL_VAR}, {DECL_SUBSCRIPT, DCL_SUBSCRIPT}, {DECL_ENUM_CASE, DCL_CASE},
        {DECL_OPERATOR, DCL_OPERATOR}, {DECL_PRECEDENCEGROUP, DCL_PRECEDENCE}, {DECL_MACRO, DCL_MACRO},
    };
    for (size_t i = 0; i < sizeof table / sizeof table[0]; i++) {
        if (table[i].from != from) continue;
        *out = table[i].to;
        return true;
    }
    return false;
}

static DclRec **slot_of(OneCx *cx, DclImages *im, SdkDeclId id) {
    DclRec ***page = &im->pages[id / PAGE];
    if (!*page) *page = ONE_NEW_N(cx->module->arena, DclRec *, PAGE);
    return &(*page)[id % PAGE];
}

/* What the tree does not say, or says in another way than source does. */
static void add_facts(DclRec *r, const DclImages *im, const SdkDecl *s) {
    static const struct { uint32_t from, to; } table[] = {
        {SDK_DECL_STATIC, DCL_F_STATIC}, {SDK_DECL_INLINABLE | SDK_DECL_CLIENT_EMITTED, DCL_F_INLINABLE},
        {SDK_DECL_TRANSPARENT, DCL_F_TRANSPARENT}, {SDK_DECL_FROZEN, DCL_F_FROZEN},
        {SDK_DECL_IMPLICIT, DCL_F_IMPLICIT},
    };
    for (size_t i = 0; i < sizeof table / sizeof table[0]; i++) {
        if (s->flags & table[i].from) r->d.flags |= table[i].to;
    }
    if (s->flags & (SDK_DECL_FIXED_LAYOUT | SDK_DECL_FROM_CLANG)) r->d.flags &= ~(uint32_t)DCL_F_RESILIENT;
    SdkForeign f;
    if (!(s->flags & SDK_DECL_FROM_CLANG) || !sdk_foreign(im->sdk, r->d.image_id, &f)) return;
    if (f.kind == SDK_FOREIGN_OBJC_METHOD || f.kind == SDK_FOREIGN_OBJC_PROPERTY) r->d.flags |= DCL_F_OBJC | DCL_F_DYNAMIC;
    if (f.kind == SDK_FOREIGN_OBJC_CLASS || f.kind == SDK_FOREIGN_OBJC_PROTOCOL) r->d.flags |= DCL_F_OBJC;
    if (f.kind == SDK_FOREIGN_OBJC_PROTOCOL) r->d.flags |= DCL_F_CLASS_BOUND;
    if (r->d.kind != DCL_INIT) return;
    /* A class method that makes an object: no subclass has to answer for it. */
    if (f.flags & SDK_FOREIGN_FACTORY) r->d.flags |= DCL_F_CONVENIENCE;
    /* The copy of an init of a protocol, whose tree says nothing about access. */
    if (r->d.access < r->d.parent->access) r->formal = r->d.access = r->d.parent->access;
}

/* `subscript(x: Int)` has no label and `subscript(x x: Int)` has one. The tree of a file tells them apart by where the
 * two words are, which a tree of the image cannot; the full name does: a label gets a place of its own. */
static bool settle_labels(OneCx *cx, const AstDecl *ast, const char *full_name) {
    const char *at = strchr(full_name, '(');
    for (uint32_t i = 0; i < ast->as.func_decl.param_count; i++) {
        AstParam *p = &ast->as.func_decl.params[i];
        const char *end = at ? strchr(at + 1, ':') : NULL;
        if (!end) return false;
        const StrView label = sv_make(at + 1, (uint32_t)(end - at - 1));
        at = end;
        if (p->label.ptr != p->name.name.ptr || !p->label.len || sv_eq_cstr(label, "_")) continue;
        if (!sv_eq(label, p->label)) return false;
        p->label = arena_copy_sv(cx->module->arena, label);
    }
    return true;
}

/* NULL: no such id, or something around it cannot be told. */
static const Dcl *record(OneCx *cx, DclImages *im, SdkDeclId id) {
    SdkDecl s;
    DclKind kind;
    if (id == SDK_NONE || id > im->decl_count) return NULL;
    DclRec **slot = slot_of(cx, im, id);
    if (*slot) return &(*slot)->d;
    if (!sdk_decl(im->sdk, id, &s) || !kind_of(s.kind, &kind) || !im->mods[s.module]) return NULL;
    const Dcl *parent = s.parent ? record(cx, im, s.parent) : im->mods[s.module]->dcl;
    const Dcl *extended = kind == DCL_EXTENSION ? record(cx, im, s.nominal) : NULL;
    const AstDecl *ast = sdk_ast(im->sdk, id);
    if (!parent || !ast) return NULL;
    if (kind == DCL_SUBSCRIPT && !settle_labels(cx, ast, s.full_name)) return NULL;
    if (*slot) return &(*slot)->d;                                           /* made on the way */
    const Dcl like = {.kind = kind, .name = sv_from_cstr(s.name), .parent = parent, .ast = ast, .access = DCL_PUBLIC};
    DclRec *r = dcl_make_imported(cx, im->mods[s.module], id, &like);
    *slot = r;
    dcl_put_ast(cx, ast, 0, &r->d);
    if (kind == DCL_EXTENSION) dcl_body_of(cx, &r->d)->nominal = extended;
    dcl_settle_imported(cx, r);
    add_facts(r, im, &s);
    const AvailTarget target = {.platform = cx->options->platform, .min_os = cx->options->min_os,
                                .language_mode = cx->options->language_mode, .language_mode_minor = cx->options->language_mode_minor};
    if (avail_image_gone(im->sdk, id, &s, &target)) r->d.flags |= DCL_F_UNAVAILABLE;
    return &r->d;
}

/* False: `id` is an answer to the question about `asked`, but it cannot be read. Whoever chose among the others could
 * choose the wrong one. */
static bool put(OneCx *cx, DclImages *im, const Dcl *asked, SdkDeclId id, DclVec *out) {
    const Dcl *d = record(cx, im, id);
    SdkDecl s;
    if (d) {
        *ONE_PUSH(cx->module->arena, out) = d;
        return true;
    }
    if (!sdk_decl(im->sdk, id, &s)) return dcl_unknown(cx, asked, "declaration %u of the image is damaged", id);
    if (!im->mods[s.module]) return true;                                    /* nobody can import that module */
    return dcl_unknown(cx, asked, "the declaration of %s cannot be read from the image", s.name);
}

/* ---- Finding ---- */

/* The image keeps what the attributes of a declaration name: a header writes `@Swift.MainActor`, whose module is another. */
static const Dcl *image_attr_named(OneCx *cx, void *ctx, const Dcl *d, StrView name) {
    DclImages *im = ctx;
    if (d->kind == DCL_MODULE) return NULL;
    const SdkIds types = sdk_attribute_types(im->sdk, d->image_id);
    const Dcl *found = NULL;
    for (uint32_t i = 0; i < types.count; i++) {
        const Dcl *type = record(cx, im, types.ids[i]);
        if (!type) return NULL;
        if (!sv_eq(type->name, name)) continue;
        if (found && found != type) return NULL;
        found = type;
    }
    return found;
}

static bool image_named(OneCx *cx, void *ctx, const AstType *type, const Dcl **out) {
    DclImages *im = ctx;
    const SdkDeclId id = sdk_type_decl(im->sdk, type);
    *out = id ? record(cx, im, id) : NULL;
    return !id || *out;
}

static const Dcl *image_by_mangled(OneCx *cx, void *ctx, StrView mangled) {
    DclImages *im = ctx;
    return record(cx, im, sdk_decl_by_mangled(im->sdk, mangled));
}

static bool has_bit(const uint64_t *bits, uint32_t i) {
    return bits[i / 64] >> (i % 64) & 1;
}

static const uint64_t *reach_of(OneCx *cx, DclImages *im, SdkModuleId from) {
    if (im->reach[from]) return im->reach[from];
    uint64_t *bits = ONE_NEW_N(cx->module->arena, uint64_t, im->module_count / 64 + 1);
    ONE_VEC(SdkModuleId) open = {0};
    *ONE_PUSH(cx->scratch, &open) = from;
    while (open.count) {
        const SdkModuleId id = open.items[--open.count];
        SdkModule m;
        if (!sdk_module(im->sdk, id, &m)) return NULL;
        if (has_bit(bits, id)) continue;
        bits[id / 64] |= UINT64_C(1) << (id % 64);
        for (uint32_t i = 0; i < m.exports.count; i++) *ONE_PUSH(cx->scratch, &open) = m.exports.ids[i];
    }
    return im->reach[from] = bits;
}

/* Measured with the stock compiler: a function of the module itself hides a re-exported one of the same type, and a type
 * hides a re-exported type. A variable next to a re-exported function hides it in `M.name`, but not in `name`; which of
 * the two was written is not known here. A macro has a name of its own: SwiftUI declares the macro Preview and re-exports
 * the struct. */
typedef enum Rank { RANK_FUNC, RANK_TYPE, RANK_MACRO, RANK_OTHER } Rank;

static Rank rank_of(AstDeclKind kind) {
    if (kind == DECL_FUNC) return RANK_FUNC;
    if (kind == DECL_MACRO) return RANK_MACRO;
    return (kind >= DECL_STRUCT && kind <= DECL_PROTOCOL) || kind == DECL_TYPEALIAS ? RANK_TYPE : RANK_OTHER;
}

/* Is the function `d` hidden by one of the first `own` in `found`? */
static bool hidden_by(OneCx *cx, const Dcl *d, const DclVec *found, uint32_t own, bool *known) {
    for (uint32_t i = 0; i < own; i++) {
        const Dcl *o = found->items[i];
        const GenSig *a, *b;
        if (o->kind != DCL_FUNC || !dcl_same_shape(cx, o, d)) continue;
        const Ty *mine = dcl_type(cx, o), *other = dcl_type(cx, d);
        if (!ty_known(mine) || !ty_known(other) || !dcl_sig(cx, o, &a) || !dcl_sig(cx, d, &b)) *known = false;
        else if (mine == other && a == b) return true;
    }
    return false;
}

/* In Swift 6 mode the declaration has another name than the one in the image. */
static bool renamed(const OneCx *cx, const SdkDecl *s) {
    return (s->flags & SDK_DECL_MODE_NAME) && cx->options->language_mode >= 6;
}

static bool image_top(OneCx *cx, void *ctx, const Dcl *module, StrView name, DclVec *out) {
    DclImages *im = ctx;
    const SdkModuleId id = module->image_id;
    const SdkIds own = sdk_lookup_in(im->sdk, id, name), all = sdk_lookup(im->sdk, name);
    uint32_t ranks = 0;
    for (uint32_t i = 0; i < own.count; i++) {
        SdkDecl s;
        const bool read = sdk_decl(im->sdk, own.ids[i], &s);
        if (read && renamed(cx, &s)) continue;
        if (!put(cx, im, module, own.ids[i], out)) return false;
        if (read && s.kind != DECL_MACRO) ranks |= 1u << rank_of(s.kind);
    }
    if (all.count <= own.count) return true;
    const uint64_t *reach = reach_of(cx, im, id);
    const uint32_t mine = out->count;
    if (!reach) return dcl_unknown(cx, module, "what it re-exports cannot be read from the image");
    for (uint32_t i = 0; i < all.count; i++) {
        SdkDecl s;
        bool known = true;
        if (!sdk_decl(im->sdk, all.ids[i], &s)) return dcl_unknown(cx, module, "declaration %u of the image is damaged", all.ids[i]);
        if (s.module == id || !has_bit(reach, s.module)) continue;           /* it does not re-export that module */
        if (renamed(cx, &s)) continue;
        const Rank rank = rank_of(s.kind);
        if (rank != RANK_FUNC && (ranks & 1u << rank)) continue;             /* hidden */
        if (rank != RANK_MACRO && (ranks & ~(1u << RANK_FUNC | 1u << RANK_MACRO | 1u << rank))) {
            return dcl_unknown(cx, module, "%s is declared there and re-exported as something else", s.name);
        }
        const Dcl *d = record(cx, im, all.ids[i]);
        if (d && rank == RANK_FUNC && hidden_by(cx, d, out, mine, &known)) continue;
        if (!known) return dcl_unknown(cx, module, "two functions named %s cannot be told apart", s.name);
        if (!put(cx, im, module, all.ids[i], out)) return false;
    }
    return true;
}

/* ---- Overlays that a pair of imports brings ---- */

typedef struct Reached {
    uint64_t *bits;                      /* by SdkModuleId: what one import makes visible */
    StrView member;
} Reached;

static void reach_through(OneCx *cx, DclImages *im, const DclMod *mod, bool *seen, uint64_t *bits) {
    if (!mod || seen[mod->image]) return;
    seen[mod->image] = true;
    if (mod->ops_ctx == im) {
        const uint64_t *more = reach_of(cx, im, mod->dcl->image_id);
        for (uint32_t i = 0; more && i <= im->module_count / 64; i++) bits[i] |= more[i];
        return;
    }
    for (uint32_t i = 0; i < mod->files.count; i++) {
        const DclFile *f = mod->files.items[i];
        for (uint32_t k = 0; k < f->imports.count; k++)
            if (f->imports.items[k].exported) reach_through(cx, im, f->imports.items[k].mod, seen, bits);
    }
}

static bool has_overlay(const DclFile *file, const DclMod *mod, StrView member) {
    for (uint32_t i = 0; i < file->overlays.count; i++) {
        const DclOverlay *o = &file->overlays.items[i];
        if (o->mod == mod && sv_eq(o->member, member)) return true;
    }
    return false;
}

/* Measured: the overlay takes over what the import of the module that declares it is limited to, `import struct A.S`, and
 * the pair has to meet in one file. An overlay counts as an import, so it can make another pair complete. */
void dcl_find_overlays(OneCx *cx, DclFile *file) {
    DclImages *im = cx->module->images;
    file->overlays.count = 0;
    if (!im || !im->ok || !im->sdk) return;
    file->overlays_for = file->imports.count;
    const uint32_t words = im->module_count / 64 + 1, overlays = sdk_overlay_count(im->sdk);
    uint64_t *any = ONE_NEW_N(cx->scratch, uint64_t, words);
    ONE_VEC(Reached) imports = {0};
    for (uint32_t i = 0; i < file->imports.count; i++) {
        const DclImport *import = &file->imports.items[i];
        const Reached r = {ONE_NEW_N(cx->scratch, uint64_t, words), import->member};
        reach_through(cx, im, import->mod, ONE_NEW_N(cx->scratch, bool, dcl_table(cx)->mods.count), r.bits);
        for (uint32_t k = 0; k < words; k++) any[k] |= r.bits[k];
        *ONE_PUSH(cx->scratch, &imports) = r;
    }
    for (bool again = overlays > 0; again;) {
        again = false;
        for (uint32_t i = 0; i < overlays; i++) {
            SdkOverlay o;
            if (!sdk_overlay(im->sdk, i, &o) || !im->mods[o.module] || !has_bit(any, o.declares) || !has_bit(any, o.with)) continue;
            for (uint32_t k = 0, count = imports.count; k < count; k++) {
                const StrView member = imports.items[k].member;
                if (!has_bit(imports.items[k].bits, o.declares) || has_overlay(file, im->mods[o.module], member)) continue;
                const uint64_t *reach = reach_of(cx, im, o.module);
                if (!reach) continue;
                *ONE_PUSH(cx->module->arena, &file->overlays) = (DclOverlay){im->mods[o.module], im->mods[o.declares], member};
                *ONE_PUSH(cx->scratch, &imports) = (Reached){(uint64_t *)(uintptr_t)reach, member};
                for (uint32_t w = 0; w < words; w++) any[w] |= reach[w];
                again = true;
            }
        }
    }
}

/* The scope and what its modules import, without end: the compiler asks to link the libraries of all of them. So it does
 * for the other modules of the build, whose objects are part of the program. */
static uint64_t *linked_with(OneCx *cx, const DclImages *im) {
    const DclTable *t = dcl_table(cx);
    uint64_t *seen = ONE_NEW_N(cx->module->arena, uint64_t, im->module_count / 64 + 1);
    ONE_VEC(SdkModuleId) todo = {0};
    for (uint32_t i = 1; i < t->mods.count; i++) {
        const DclMod *built = t->mods.items[i];
        for (uint32_t f = 0; built->symbols && f < built->files.count; f++) {
            const DclFile *file = built->files.items[f];
            for (uint32_t k = 0; k < file->imports.count; k++) {
                const DclMod *mod = file->imports.items[k].mod;
                if (mod && mod->ops_ctx == im) *ONE_PUSH(cx->scratch, &todo) = mod->dcl->image_id;
            }
        }
    }
    for (SdkModuleId id = 1; id <= im->module_count; id++)
        if (sdk_scope_has(im->scope, id)) *ONE_PUSH(cx->scratch, &todo) = id;
    while (todo.count) {
        const SdkModuleId id = todo.items[--todo.count];
        SdkModule m;
        if (has_bit(seen, id) || !sdk_module(im->sdk, id, &m)) continue;
        seen[id / 64] |= 1ull << id % 64;
        for (uint32_t i = 0; i < m.imports.count; i++) *ONE_PUSH(cx->scratch, &todo) = m.imports.ids[i];
        for (uint32_t i = 0; i < m.exports.count; i++) *ONE_PUSH(cx->scratch, &todo) = m.exports.ids[i];
    }
    return seen;
}

typedef ONE_VEC(SdkModuleId) ModuleIds;

typedef struct ModSeen {
    const DclMod **slots;
    uint32_t cap, count;
} ModSeen;

static bool mod_seen_add(Arena *arena, ModSeen *s, const DclMod *mod) {
    if (s->count * 2u >= s->cap) {
        const uint32_t ncap = s->cap ? s->cap * 2u : 64u;
        const DclMod **nt = ONE_NEW_N(arena, const DclMod *, ncap);
        for (uint32_t i = 0; i < s->cap; i++) {
            if (!s->slots[i]) continue;
            uint32_t idx = (uint32_t)(((uintptr_t)s->slots[i] >> 4) * 2654435769u) & (ncap - 1u);
            while (nt[idx]) idx = (idx + 1u) & (ncap - 1u);
            nt[idx] = s->slots[i];
        }
        s->slots = nt;
        s->cap = ncap;
    }
    uint32_t idx = (uint32_t)(((uintptr_t)mod >> 4) * 2654435769u) & (s->cap - 1u);
    while (s->slots[idx]) {
        if (s->slots[idx] == mod) return false;
        idx = (idx + 1u) & (s->cap - 1u);
    }
    s->slots[idx] = mod;
    s->count++;
    return true;
}

/* The modules of the image that `mod` is or, as a header does, exports again. Returns how many unique ones were added. */
static uint32_t add_exported(OneCx *cx, const DclImages *im, const DclMod *mod, uint32_t depth, ModSeen *seen, ModuleIds *out) {
    uint32_t count = 0;
    if (!mod || depth > 64 || !mod_seen_add(cx->scratch, seen, mod)) return 0;
    if (mod->ops_ctx == im) {
        if (out) *ONE_PUSH(cx->scratch, out) = mod->dcl->image_id;
        return 1;
    }
    for (uint32_t i = 0; i < mod->files.count; i++) {
        const DclFile *f = mod->files.items[i];
        for (uint32_t k = 0; k < f->imports.count; k++)
            if (f->imports.items[k].exported) count += add_exported(cx, im, f->imports.items[k].mod, depth + 1, seen, out);
    }
    return count;
}

/* What the files of the module and its bridging header import. `out`: may be NULL. */
static uint32_t add_imported(OneCx *cx, const DclImages *im, const DclMod *own, ModuleIds *out) {
    ModSeen seen = {0};
    uint32_t count = own->bridging ? add_exported(cx, im, own->bridging, 0, &seen, out) : 0;
    for (uint32_t i = 0; i < own->files.count; i++) {
        const DclFile *file = own->files.items[i];
        for (uint32_t k = 0; k < file->imports.count; k++) count += add_exported(cx, im, file->imports.items[k].mod, 0, &seen, out);
    }
    return count;
}

typedef enum { NOTE_NONE, NOTE_TYPE, NOTE_GLOBAL, NOTE_CASE, NOTE_CLASS } NoteKind;

static const AstType *value_type(const DclImages *im, SdkDeclId id) {
    const AstDecl *a = sdk_ast(im->sdk, id);
    return a && (a->kind == DECL_VAR || a->kind == DECL_LET) && a->as.var_decl.binding_count == 1 ?
           a->as.var_decl.bindings[0].type : NULL;
}

static SdkDeclId raw_type(DclImages *im, SdkDeclId id) {
    SdkForeign f;
    if (!sdk_foreign(im->sdk, id, &f) || f.kind != SDK_FOREIGN_NEWTYPE) return SDK_NONE;
    SdkIds fields = sdk_members(im->sdk, id, sv_from_cstr("rawValue"));
    if (fields.count != 1) return SDK_NONE;
    const AstType *type = value_type(im, fields.ids[0]);
    if (!type || type->kind != TYPE_NAMED || type->as.named.generic_arg_count) return SDK_NONE;
    SdkDeclId raw = sdk_type_decl(im->sdk, type);
    return raw == id ? SDK_NONE : raw;
}

/* Without the wrapper, its typed constants are globals again. Explicit
 * import names have already moved their declarations out of this type. */
static bool restore_globals(SdkImage *sdk, SdkModuleId module, SdkDeclId wrapper) {
    SdkIds extensions = sdk_extensions(sdk, wrapper);
    for (uint32_t i = 0; i <= extensions.count; i++) {
        SdkDecl owner;
        if (!sdk_decl(sdk, i ? extensions.ids[i - 1] : wrapper, &owner) || owner.module != module) continue;
        for (uint32_t j = 0; j < owner.members.count; j++) {
            SdkDeclId id = owner.members.ids[j];
            SdkDecl d;
            SdkForeign f;
            if (!sdk_decl(sdk, id, &d) || d.nominal != wrapper || !(d.flags & SDK_DECL_STATIC) ||
                !sdk_foreign(sdk, id, &f) || f.kind != SDK_FOREIGN_GLOBAL || !f.c_name || !*f.c_name) continue;
            if (!sdk_add_import_name(sdk, id, SDK_NONE, sv_from_cstr(f.c_name))) return false;
        }
    }
    return true;
}

/* The note can spell a dictionary key as the underlying C type of the
 * imported wrapper. Keep the value type and nullability from the image. */
static bool note_property(DclImages *im, SdkModuleId module, StrView owner, StrView name, const char *type) {
    const char *start = strchr(type, '<'), *end = start ? strchr(start, ',') : NULL;
    if (!end) return true;
    SdkIds classes = sdk_by_c_name(im->sdk, owner);
    for (uint32_t i = 0; i < classes.count; i++) {
        SdkDecl d;
        if (!sdk_decl(im->sdk, classes.ids[i], &d) || d.module != module || d.kind != DECL_CLASS) continue;
        SdkIds members = sdk_members(im->sdk, classes.ids[i], name);
        for (uint32_t j = 0; j < members.count; j++) {
            SdkForeign f;
            if (!sdk_foreign(im->sdk, members.ids[j], &f) || f.kind != SDK_FOREIGN_OBJC_PROPERTY) continue;
            const AstType *t = value_type(im, members.ids[j]);
            if (t && (t->kind == TYPE_OPTIONAL || t->kind == TYPE_IUO)) t = t->as.unary.inner;
            if (!t || t->kind != TYPE_DICT) continue;
            const AstType *key = t->as.dict.key;
            SdkDeclId id = sdk_type_decl(im->sdk, key);
            if (!sdk_foreign(im->sdk, id, &f) || f.kind != SDK_FOREIGN_NEWTYPE || !f.c_type) continue;
            const char *a = start + 1, *b = f.c_type;
            while (a < end && *b) {
                if (*a == ' ') a++;
                else if (*b == ' ') b++;
                else if (*a == *b) { a++; b++; }
                else break;
            }
            if (a + strspn(a, " ") != end || b[strspn(b, " ")]) continue;
            SdkDeclId raw = raw_type(im, id);
            if (raw && !sdk_add_import_type(im->sdk, id, key, raw)) return false;
        }
    }
    return true;
}

/* A framework can move a type or global into another namespace after 4.0.
 * Use only explicit, unqualified names for declarations present in this module. */
static bool add_import_name(DclImages *im, SdkModuleId module, StrView c_name, StrView name, NoteKind kind) {
    SdkIds ids = sdk_by_c_name(im->sdk, c_name);
    for (uint32_t i = 0; i < ids.count; i++) {
        const SdkDeclId id = ids.ids[i];
        SdkDecl d;
        SdkForeign f;
        if (!sdk_decl(im->sdk, id, &d) || d.module != module || !sdk_foreign(im->sdk, id, &f)) continue;
        SdkDeclId owner = SDK_NONE;
        if (kind == NOTE_CASE) {
            if ((f.kind != SDK_FOREIGN_ENUM_CASE && f.kind != SDK_FOREIGN_CONSTANT) || !d.nominal) continue;
            owner = d.nominal;
        } else if (kind == NOTE_GLOBAL) {
            /* A typed constant used to be a static member of its own imported type. */
            if (f.kind != SDK_FOREIGN_GLOBAL || !d.nominal || (d.kind != DECL_LET && d.kind != DECL_VAR)) continue;
            owner = sdk_type_decl(im->sdk, value_type(im, id));
            SdkForeign value;
            if (!owner) continue;
            if (!sdk_foreign(im->sdk, owner, &value) || value.kind != SDK_FOREIGN_NEWTYPE) owner = SDK_NONE;
        } else if (!d.nominal || (d.kind != DECL_STRUCT && d.kind != DECL_ENUM && d.kind != DECL_TYPEALIAS)) continue;
        if (!sdk_add_import_name(im->sdk, id, owner, name)) return false;
    }
    return true;
}

static StrView note_identifier(const char *text) {
    const char *end = text;
    while (isalnum((unsigned char)*end) || *end == '_') end++;
    return end == text || end[strspn(end, " \r\n")] ? (StrView){0} : sv_make(text, (uint32_t)(end - text));
}

static bool load_import_names(OneCx *cx, DclImages *im, SdkModuleId module, const char *name) {
    if (!note_identifier(name).len) return true;
    const char *path = one_printf(cx->scratch, "%s/System/Library/Frameworks/%s.framework/Headers/%s.apinotes",
                                  cx->options->sdk_path, name, name);
    FILE *file = fopen(path, "r");
    if (!file) return true;
    typedef struct Rename { StrView from, to; NoteKind kind; } Rename;
    ONE_VEC(Rename) renames = {0};
    ONE_VEC(SdkDeclId) unwrapped = {0};
    bool versions = false, active = false, properties = false, ok = true;
    NoteKind kind = NOTE_NONE;
    char *line = NULL;
    size_t size = 0, item = 0;
    StrView c_name = {0}, property = {0};
    while (ok && getline(&line, &size, file) > 0) {
        line[strcspn(line, "\r\n")] = 0;
        if (!versions) {
            versions = !strcmp(line, "SwiftVersions:");
            continue;
        }
        if (!strncmp(line, "- Version:", 10)) {
            if (active) break;
            active = !strcmp(line, "- Version: 4");
            continue;
        }
        if (!active) continue;
        size_t indent = strspn(line, " ");
        const char *s = line + indent;
        if (indent == 2 && isalpha((unsigned char)*s)) {
            kind = !strcmp(s, "Tags:") || !strcmp(s, "Typedefs:") ? NOTE_TYPE :
                   !strcmp(s, "Globals:") ? NOTE_GLOBAL : !strcmp(s, "Enumerators:") ? NOTE_CASE :
                   !strcmp(s, "Classes:") ? NOTE_CLASS : NOTE_NONE;
            item = 0;
            c_name = (StrView){0};
        } else if (kind != NOTE_NONE && !strncmp(s, "- Name: ", 8) && (!item || indent == item)) {
            item = indent;
            properties = false;
            c_name = arena_copy_sv(cx->scratch, note_identifier(s + 8));
        } else if (c_name.len && kind == NOTE_CLASS) {
            if (indent == item + 2 && isalpha((unsigned char)*s)) {
                properties = !strcmp(s, "Properties:");
                property = (StrView){0};
            } else if (properties && !strncmp(s, "- Name: ", 8)) {
                property = arena_copy_sv(cx->scratch, note_identifier(s + 8));
            } else if (properties && property.len && !strncmp(s, "Type: ", 6)) {
                ok = note_property(im, module, c_name, property, s + 6);
            }
        } else if (c_name.len && indent == item + 2 && !strncmp(s, "SwiftName: ", 11)) {
            StrView n = note_identifier(s + 11);
            if (n.len) *ONE_PUSH(cx->scratch, &renames) = (Rename){c_name, arena_copy_sv(cx->scratch, n), kind};
        } else if (c_name.len && kind == NOTE_TYPE && indent == item + 2 && !strcmp(s, "SwiftWrapper: none")) {
            SdkIds ids = sdk_by_c_name(im->sdk, c_name);
            for (uint32_t i = 0; ok && i < ids.count; i++) {
                SdkDecl d;
                if (sdk_decl(im->sdk, ids.ids[i], &d) && d.module == module)
                    ok = sdk_import_unwrapped(im->sdk, ids.ids[i]);
            }
        }
    }
    free(line);
    fclose(file);
    if (!ok) return false;
    /* The Globals section may precede the Typedefs that control its owner. */
    for (uint32_t i = 0; i < renames.count; i++) {
        Rename r = renames.items[i];
        if (!add_import_name(im, module, r.from, r.to, r.kind)) return false;
    }
    for (uint32_t i = 0; i < unwrapped.count; i++)
        if (!restore_globals(im->sdk, module, unwrapped.items[i])) return false;
    return true;
}

/* The modules that any file of the module being compiled imports, with what those re-export. */
static const SdkScope *scope_of(OneCx *cx, DclImages *im) {
    DclTable *t = dcl_table(cx);
    const DclMod *own = t->mods.items[0];
    ModuleIds ids = {0};
    if (im->scope && !cx->module->opening) return im->scope;
    if (im->scope && im->scope_gen_valid && im->scope_gen == t->import_gen) return im->scope;
    const uint32_t imports = add_imported(cx, im, own, &ids);
    im->scope_gen = t->import_gen;
    im->scope_gen_valid = true;
    if (im->scope && im->scope_imports == imports) return im->scope;
    if (im->scope) sdk_scope_free(im->scope);
    im->scope = sdk_scope_create(im->sdk, ids.items, ids.count);
    const OneOptions *o = cx->options;
    if (im->scope && o->language_mode == 4 && !o->language_mode_minor && o->sdk_path) {
        if (!im->notes) im->notes = ONE_NEW_N(cx->module->arena, bool, im->module_count + 1u);
        for (SdkModuleId id = 1; id <= im->module_count; id++) {
            if (im->notes[id] || !sdk_scope_has(im->scope, id)) continue;
            SdkModule m;
            if (!sdk_module(im->sdk, id, &m) || !load_import_names(cx, im, id, m.name)) {
                sdk_scope_free(im->scope);
                im->scope = NULL;
                return NULL;
            }
            im->notes[id] = true;
        }
    }
    im->scope_imports = imports;
    im->linked = im->scope ? linked_with(cx, im) : NULL;
    return im->scope;
}

/* Every module that code of this one can come to need: what is imported, and what the interfaces of those import, whose
 * bodies may be copied here. In the order of the image. */
bool dcl_image_modules(OneCx *cx, SdkIds *out) {
    DclImages *im = cx->module->images;
    *out = (SdkIds){0};
    if (!im) return true;
    const SdkScope *scope = scope_of(cx, im);
    if (!scope) return false;
    bool *seen = ONE_NEW_N(cx->scratch, bool, im->module_count + 1);
    ONE_VEC(SdkModuleId) ids = {0};
    for (SdkModuleId id = 1; id <= im->module_count; id++) {
        if ((seen[id] = sdk_scope_has(scope, id))) *ONE_PUSH(cx->scratch, &ids) = id;
    }
    for (uint32_t i = 0; i < ids.count; i++) {
        SdkModule m;
        if (!sdk_module(im->sdk, ids.items[i], &m)) return false;
        for (uint32_t k = 0; k < m.imports.count + m.exports.count; k++) {
            const SdkModuleId id = k < m.imports.count ? m.imports.ids[k] : m.exports.ids[k - m.imports.count];
            if (seen[id]) continue;
            seen[id] = true;
            *ONE_PUSH(cx->scratch, &ids) = id;
        }
    }
    *out = (SdkIds){ids.items, ids.count};
    return true;
}

/* The modules of the build that `mod` brings along: itself and what its files export again. */
static bool brings(const DclMod *mod, const DclMod *wanted, uint32_t depth) {
    if (!mod || depth > 64) return false;
    if (mod == wanted) return true;
    for (uint32_t i = 0; i < mod->files.count; i++) {
        const DclFile *f = mod->files.items[i];
        for (uint32_t k = 0; k < f->imports.count; k++)
            if (f->imports.items[k].exported && brings(f->imports.items[k].mod, wanted, depth + 1)) return true;
    }
    return false;
}

bool dcl_imports_home_of(OneCx *cx, uint32_t file, const Dcl *d) {
    DclImages *im = cx->module->images;
    const DclMod *own = dcl_table(cx)->mods.items[0], *home = dcl_rec(d)->mod;
    if (!home || home == own || home == own->bridging || home == dcl_table(cx)->swift) return true;
    const uint32_t limit = cx->module->file_count > own->files.count ? cx->module->file_count : own->files.count;
    if (file >= limit) return false;
    if (!im || home->ops_ctx != im) {
        if (own->bridging && brings(own->bridging, home, 0)) return true;
        for (uint32_t i = 0; i < own->files.count; i++) {
            const DclFile *f = own->files.items[i];
            for (uint32_t k = 0; k < f->imports.count; k++)
                if ((f->index == file || f->imports.items[k].exported) && brings(f->imports.items[k].mod, home, 0)) return true;
        }
        return false;
    }
    if (!im->by_file || im->by_file_count < limit) {
        SdkScope **grown = ONE_NEW_N(cx->module->arena, SdkScope *, limit);
        if (im->by_file) memcpy(grown, im->by_file, sizeof *grown * im->by_file_count);
        im->by_file = grown;
        im->by_file_count = limit;
    }
    if (!im->by_file[file]) {
        ModSeen seen = {0};
        ModuleIds ids = {0};
        if (own->bridging) (void)add_exported(cx, im, own->bridging, 0, &seen, &ids);
        for (uint32_t i = 0; i < own->files.count; i++) {
            const DclFile *f = own->files.items[i];
            for (uint32_t k = 0; k < f->imports.count; k++) {
                if (f->index == file || f->imports.items[k].exported)
                    (void)add_exported(cx, im, f->imports.items[k].mod, 0, &seen, &ids);
            }
        }
        im->by_file[file] = sdk_scope_create(im->sdk, ids.items, ids.count);
    }
    return im->by_file[file] && sdk_scope_has(im->by_file[file], home->dcl->image_id);
}

const SdkScope *dcl_image_scope(OneCx *cx) {
    DclImages *im = cx->module->images;
    return im && im->ok && im->sdk ? scope_of(cx, im) : NULL;
}

bool dcl_image_is_linked(OneCx *cx, SdkModuleId id) {
    const DclImages *im = cx->module->images;
    return dcl_image_scope(cx) && id <= im->module_count && has_bit(im->linked, id);
}

bool dcl_image_has_exports_of(OneCx *cx, const Dcl *d) {
    const DclImages *im = cx->module->images;
    SdkModule m;
    return im && from_here(im, d) && sdk_module(im->sdk, dcl_rec(d)->mod->dcl->image_id, &m) && (m.flags & SDK_MOD_EXPORTS);
}

bool dcl_image_sees(OneCx *cx, const Dcl *from, const Dcl *d) {
    DclImages *im = cx->module->images;
    if (!im || !from_here(im, from) || !from_here(im, d)) return true;
    const SdkModuleId here = dcl_rec(from)->mod->dcl->image_id, there = dcl_rec(d)->mod->dcl->image_id;
    SdkModule m;
    if (here == there || !sdk_module(im->sdk, here, &m)) return true;
    for (uint32_t i = 0; i < m.imports.count; i++) {
        const uint64_t *reach = reach_of(cx, im, m.imports.ids[i]);
        if (!reach || has_bit(reach, there)) return true;
    }
    return false;
}

bool dcl_image_imports_part(OneCx *cx, SdkModuleId id) {
    const DclMod *own = dcl_table(cx)->mods.items[0];
    for (uint32_t i = 0; i < own->files.count; i++) {
        const DclFile *file = own->files.items[i];
        for (uint32_t k = 0; k < file->imports.count; k++) {
            const DclImport *import = &file->imports.items[k];
            if (import->submodule && import->mod && import->mod->ops_ctx == cx->module->images &&
                import->mod->dcl->image_id == id) return true;
        }
    }
    return false;
}

bool dcl_image_has_all_imports(OneCx *cx) {
    const DclImages *im = cx->module->images;
    const DclTable *t = dcl_table(cx);
    for (uint32_t m = 0; m < t->mods.count; m++) {
        const DclMod *from = t->mods.items[m];
        for (uint32_t i = 0; (m == 0 || from->symbols) && i < from->files.count; i++) {
            const DclFile *file = from->files.items[i];
            for (uint32_t k = 0; k < file->imports.count; k++) {
                const DclMod *mod = file->imports.items[k].mod;
                if (!mod || (mod->ops_ctx != im && !mod->symbols)) return false;
            }
        }
    }
    return im != NULL;
}

static bool c_field_allows_zero_init(SdkImage *sdk, SdkDeclId field_id, const SdkForeign *mf) {
    if (!mf->c_type || (mf->flags & SDK_FOREIGN_BITFIELD)) return false;
    if (!strchr(mf->c_type, '*') && !strchr(mf->c_type, '^')) return true;
    if (strstr(mf->c_type, "_Nonnull") || strstr(mf->c_type, "__nonnull")) return false;
    const AstDecl *ast = sdk_ast(sdk, field_id);
    if (!ast || ast->kind != DECL_VAR || !ast->as.var_decl.binding_count) return false;
    const AstType *ty = ast->as.var_decl.bindings[0].type;
    if (!ty) return false;
    if (ty->kind == TYPE_OPTIONAL || ty->kind == TYPE_IUO) return true;
    return ty->kind == TYPE_NAMED && sv_eq_cstr(ty->as.named.name.name, "Optional");
}

/* Synthesize zero-argument init() for an imported C struct whose image entry carries scalar
 * or nullable/unannotated pointer fields (e.g. via a Swift overlay) without the Clang-synthesized init(). */
static bool c_struct_allows_zero_init(const DclImages *im, const Dcl *type) {
    SdkDecl sd;
    SdkForeign fx;
    if (type->kind != DCL_STRUCT || type->image_id == SDK_NONE) return false;
    if (!sdk_decl(im->sdk, type->image_id, &sd) || !(sd.flags & SDK_DECL_FROM_CLANG)) return false;
    if (!sdk_foreign(im->sdk, type->image_id, &fx) || fx.kind != SDK_FOREIGN_STRUCT) return false;
    bool has_field = false;
    for (uint32_t i = 0; i < sd.members.count; i++) {
        SdkDecl md;
        if (!sdk_decl(im->sdk, sd.members.ids[i], &md) || md.kind != DECL_VAR || (md.flags & SDK_DECL_STATIC)) continue;
        SdkForeign mf;
        if (!sdk_foreign(im->sdk, sd.members.ids[i], &mf) || mf.kind != SDK_FOREIGN_FIELD) return false;
        if (!c_field_allows_zero_init(im->sdk, sd.members.ids[i], &mf)) return false;
        has_field = true;
    }
    return has_field;
}

static bool has_zero_param_init(const DclImages *im, const DclVec *out, uint32_t from) {
    for (uint32_t i = from; i < out->count; i++) {
        const Dcl *m = out->items[i];
        if (m->kind != DCL_INIT) continue;
        SdkDecl s;
        if (m->image_id != SDK_NONE && sdk_decl(im->sdk, m->image_id, &s)) {
            const AstDecl *ast = sdk_ast(im->sdk, m->image_id);
            if (!ast || ast->as.func_decl.param_count == 0) return true;
        }
    }
    return false;
}

static const Dcl *synthetic_c_zero_init(OneCx *cx, DclImages *im, const Dcl *type) {
    (void)im;
    DclBody *body = dcl_body_of(cx, type);
    for (uint32_t i = 0; i < body->members.count; i++) {
        const Dcl *m = body->members.items[i];
        if (m->kind == DCL_INIT && (m->flags & DCL_F_IMPLICIT) && m->image_id == SDK_NONE && sv_eq_cstr(m->name, "init")) return m;
    }
    DclRec *r = dcl_new(cx, DCL_INIT, sv_from_cstr("init"), type);
    r->d.flags = DCL_F_IMPLICIT;
    r->d.access = DCL_PUBLIC;
    r->d.image_id = SDK_NONE;
    r->formal = DCL_PUBLIC;
    r->settled = true;
    r->mod = dcl_rec(type)->mod;
    DclFacts *f = dcl_facts_of(cx, &r->d);
    f->given = true;
    const TyFunc fn = {.result = dcl_self_type(cx, type)};
    f->type_answer = ty_func(cx, &fn);
    dcl_told(dcl_table(cx), &f->type, ty_known(f->type_answer));
    *ONE_PUSH(cx->module->arena, &body->members) = &r->d;
    return &r->d;
}

/* An adopting class also declares the required methods of its foreign protocols.
 * Keep the requirement's selector and syntax, but give each class its own member. */
static const Dcl *mirror_method(OneCx *cx, const Dcl *type, const Dcl *req) {
    DclNames *names = &dcl_body_of(cx, type)->names;
    for (uint32_t i = dcl_names_first(names, req->name); i; i = names->entries.items[i - 1].next) {
        const Dcl *method = names->entries.items[i - 1].d;
        if (method->image_id == req->image_id) return method;
    }
    Dcl like = *req;
    like.parent = type;
    like.access = type->access;
    like.flags &= ~(uint32_t)DCL_F_OPTIONAL;
    DclRec *r = dcl_make_imported(cx, dcl_rec(type)->mod, req->image_id, &like);
    r->settled = true;
    dcl_names_add(cx->module->arena, names, req->name, &r->d);
    return &r->d;
}

/* A class or category can expose the same selector under another name. */
static bool declares_selector(const DclImages *im, const Dcl *type, const DclVec *out, const SdkDecl *s, const char *selector) {
    const SdkIds ids = sdk_by_selector(im->sdk, sv_from_cstr(selector));
    for (uint32_t i = 0; i < ids.count; ++i) {
        SdkDecl own;
        if (sdk_decl(im->sdk, ids.ids[i], &own) && own.nominal == type->image_id &&
            !((own.flags ^ s->flags) & SDK_DECL_STATIC)) return true;
    }
    for (uint32_t i = 0; i < out->count; ++i) {
        const Dcl *d = out->items[i];
        SdkForeign f;
        if (from_here(im, d) && ((d->flags & DCL_F_STATIC) != 0) == ((s->flags & SDK_DECL_STATIC) != 0) &&
            sdk_foreign(im->sdk, d->image_id, &f) && f.selector && !strcmp(f.selector, selector)) return true;
    }
    return false;
}

/* Before a category method moved to a protocol, a subclass could override it.
 * Let the header reader evaluate both language modes. Keep only the selectors
 * present in the older category, and take their Swift signatures from the image. */
static bool has_method(const ClangModule *m, StrView owner, const ClangObjCMethod *method) {
    for (uint32_t i = 0; i < m->interface_count; i++) {
        const ClangObjCInterface *c = &m->interfaces[i];
        if (c->is_protocol || !sv_eq(c->name, owner)) continue;
        for (uint32_t j = 0; j < c->method_count; j++) {
            if (c->methods[j].is_class_method == method->is_class_method &&
                sv_eq(c->methods[j].selector, method->selector)) return true;
        }
    }
    return false;
}

static void read_categories(OneCx *cx, EarlierMethods *list, const char *name, const char *text, uint32_t size) {
    Arena *arena = cx->module->arena;
    Arena temp;
    arena_init(&temp, 8192);
    ClangImportConfig cfg;
    clang_import_config_init(&cfg);
    if (cx->options->platform == PLATFORM_IOS) cfg.platform = "ios";
    if (cx->options->platform == PLATFORM_IOSSIMULATOR) cfg.platform = "ios-simulator";
    const char *version = "__swift__=40150";
    cfg.defines = &version;
    cfg.define_count = 1;
    const ClangModule *before = clang_import_buffer(&temp, name, text, size, &cfg);
    version = "__swift__=40200";
    const ClangModule *after = clang_import_buffer(&temp, name, text, size, &cfg);
    for (uint32_t i = 0; before && after && i < before->interface_count; i++) {
        const ClangObjCInterface *c = &before->interfaces[i];
        if (!c->category_count || c->is_protocol) continue;
        for (uint32_t j = 0; j < c->method_count; j++) {
            const ClangObjCMethod *m = &c->methods[j];
            if (!m->selector.len || has_method(after, c->name, m)) continue;
            *ONE_PUSH(arena, &list->methods) = (EarlierMethod){
                arena_copy_sv(arena, c->name), arena_copy_sv(arena, m->selector), m->is_class_method};
        }
    }
    arena_free(&temp);
}

static void load_categories(OneCx *cx, DclImages *im, SdkModuleId id, EarlierMethods *methods) {
    SdkModule m;
    methods->loaded = true;
    if (!sdk_module(im->sdk, id, &m) || !note_identifier(m.name).len) return;
    const char *path = one_printf(cx->scratch, "%s/System/Library/Frameworks/%s.framework/Headers", cx->options->sdk_path, m.name);
    DIR *dir = opendir(path);
    if (!dir) return;
    char *text = NULL;
    size_t capacity = 0;
    for (struct dirent *e; (e = readdir(dir));) {
        const char *suffix = strrchr(e->d_name, '.');
        if (!suffix || strcmp(suffix, ".h")) continue;
        FILE *file = fopen(one_printf(cx->scratch, "%s/%s", path, e->d_name), "rb");
        if (!file) continue;
        const ssize_t n = getdelim(&text, &capacity, 0, file);
        fclose(file);
        if (n > 0 && n <= UINT32_MAX && strstr(text, "__swift__") && strstr(text, "@interface"))
            read_categories(cx, methods, e->d_name, text, (uint32_t)n);
    }
    free(text);
    closedir(dir);
}

static void earlier_methods(OneCx *cx, DclImages *im, const Dcl *type, StrView name, DclVec *out) {
    const OneOptions *o = cx->options;
    if (!o || o->language_mode != 4 || o->language_mode_minor || !o->sdk_path) return;
    SdkForeign cls;
    if (!sdk_foreign(im->sdk, type->image_id, &cls) || cls.kind != SDK_FOREIGN_OBJC_CLASS) return;
    const SdkIds found = sdk_members_anywhere(im->sdk, name);
    for (uint32_t i = 0; i < found.count; i++) {
        const SdkDeclId id = found.ids[i];
        SdkDecl d;
        SdkForeign f;
        if (!sdk_decl(im->sdk, id, &d) || !d.module || !(d.flags & SDK_DECL_PROTOCOL_MEMBER) || d.kind != DECL_FUNC ||
            !sdk_foreign(im->sdk, id, &f) || f.kind != SDK_FOREIGN_OBJC_METHOD || !f.selector || !*f.selector) continue;
        const SdkScope *scope = scope_of(cx, im);
        if (!scope || !sdk_scope_has(scope, d.module)) continue;
        if (!im->categories) im->categories = ONE_NEW_N(cx->module->arena, EarlierMethods, im->module_count + 1u);
        EarlierMethods *list = &im->categories[d.module];
        if (!list->loaded) load_categories(cx, im, d.module, list);
        for (uint32_t j = 0; j < list->methods.count; j++) {
            const EarlierMethod *m = &list->methods.items[j];
            if (!sv_eq_cstr(m->owner, cls.c_name) || !sv_eq_cstr(m->selector, f.selector) ||
                m->is_static != !!(d.flags & SDK_DECL_STATIC) || declares_selector(im, type, out, &d, f.selector)) continue;
            const Dcl *req = record(cx, im, id);
            if (!req || ((req->flags | req->parent->flags) & DCL_F_UNAVAILABLE)) continue;
            const Dcl *method = mirror_method(cx, type, req);
            dcl_rec(method)->d.flags &= ~DCL_F_OPTIONAL;
            *ONE_PUSH(cx->module->arena, out) = method;
        }
    }
}

static void adopted_methods(OneCx *cx, DclImages *im, const Dcl *type, StrView name, DclVec *out) {
    if (type->kind != DCL_CLASS || !(type->flags & DCL_F_OBJC)) return;
    earlier_methods(cx, im, type, name, out);
    for (uint32_t i = 0, n = sdk_conformance_count(im->sdk, type->image_id); i < n; ++i) {
        SdkConformance c;
        SdkForeign p;
        if (!sdk_conformance_at(im->sdk, type->image_id, i, &c) || c.decl != type->image_id || c.is_unavailable ||
            c.is_conditional || !sdk_foreign(im->sdk, c.protocol, &p) || p.kind != SDK_FOREIGN_OBJC_PROTOCOL) continue;
        const SdkIds methods = sdk_members(im->sdk, c.protocol, name);
        for (uint32_t k = 0; k < methods.count; ++k) {
            const SdkDeclId id = methods.ids[k];
            SdkDecl s;
            SdkForeign f;
            if (!sdk_decl(im->sdk, id, &s) || s.parent != c.protocol || s.kind != DECL_FUNC ||
                !(s.flags & SDK_DECL_PROTOCOL_MEMBER) || renamed(cx, &s) ||
                !sdk_foreign(im->sdk, id, &f) || f.kind != SDK_FOREIGN_OBJC_METHOD ||
                (f.flags & SDK_FOREIGN_OPTIONAL_REQ) || !f.selector || !*f.selector ||
                declares_selector(im, type, out, &s, f.selector)) continue;
            const Dcl *req = record(cx, im, id);
            if (!req || ((req->flags | req->parent->flags) & DCL_F_UNAVAILABLE)) continue;
            *ONE_PUSH(cx->module->arena, out) = mirror_method(cx, type, req);
        }
    }
}

static const Dcl *synthetic_c_memberwise_init(OneCx *cx, DclImages *im, const Dcl *type, const DclVec *out, uint32_t before) {
    SdkDecl sd;
    SdkForeign fx;
    if (type->kind != DCL_STRUCT || type->image_id == SDK_NONE) return NULL;
    if (!sdk_decl(im->sdk, type->image_id, &sd) || !(sd.flags & SDK_DECL_FROM_CLANG)) return NULL;
    if (!sdk_foreign(im->sdk, type->image_id, &fx) || fx.kind != SDK_FOREIGN_STRUCT) return NULL;
    if (!sd.members.count) return NULL;
    DclBody *body = dcl_body_of(cx, type);
    const Dcl **fields = ONE_NEW_N(cx->scratch, const Dcl *, sd.members.count);
    uint32_t *offsets = ONE_NEW_N(cx->scratch, uint32_t, sd.members.count);
    uint32_t count = 0;
    for (uint32_t i = 0; i < sd.members.count; i++) {
        SdkDecl md;
        if (!sdk_decl(im->sdk, sd.members.ids[i], &md) || md.kind != DECL_VAR || (md.flags & SDK_DECL_STATIC)) continue;
        SdkForeign mf;
        if (!sdk_foreign(im->sdk, sd.members.ids[i], &mf) || mf.kind != SDK_FOREIGN_FIELD) return NULL;
        if (count && offsets[count - 1] == mf.offset && (mf.flags & SDK_FOREIGN_BITFIELD)) return NULL;
        const Dcl *fd = record(cx, im, sd.members.ids[i]);
        if (!fd) return NULL;
        const Ty *ft = dcl_type(cx, fd);
        if (!ty_known(ft)) return NULL;
        uint32_t pos = count;
        while (pos > 0 && offsets[pos - 1] > mf.offset) {
            fields[pos] = fields[pos - 1];
            offsets[pos] = offsets[pos - 1];
            pos--;
        }
        offsets[pos] = mf.offset;
        fields[pos] = fd;
        count++;
    }
    if (!count) return NULL;
    for (uint32_t i = before; i < out->count; i++) {
        const Dcl *m = out->items[i];
        if (m->kind != DCL_INIT) continue;
        const DclParam *ep = NULL;
        uint32_t ec = 0;
        if (dcl_params(cx, m, &ep, &ec) && ec == count) {
            bool same = true;
            for (uint32_t k = 0; k < count && same; k++) same = sv_eq(ep[k].label, fields[k]->name);
            if (same) return NULL;
        }
    }
    for (uint32_t i = 0; i < body->members.count; i++) {
        const Dcl *m = body->members.items[i];
        if (m->kind == DCL_INIT && (m->flags & DCL_F_IMPLICIT) && m->image_id == SDK_NONE && sv_eq_cstr(m->name, "init")) {
            const DclParam *ep = NULL;
            uint32_t ec = 0;
            if (dcl_params(cx, m, &ep, &ec) && ec == count) return m;
        }
    }
    Arena *a = cx->module->arena;
    DclRec *r = dcl_new(cx, DCL_INIT, sv_from_cstr("init"), type);
    r->d.flags = DCL_F_IMPLICIT;
    r->d.access = DCL_PUBLIC;
    r->d.image_id = SDK_NONE;
    r->formal = DCL_PUBLIC;
    r->settled = true;
    r->mod = dcl_rec(type)->mod;
    DclFacts *f = dcl_facts_of(cx, &r->d);
    f->given = true;
    DclParam *ps = ONE_NEW_N(a, DclParam, count);
    TyParam *tps = ONE_NEW_N(a, TyParam, count);
    for (uint32_t i = 0; i < count; i++) {
        const Ty *ft = dcl_type(cx, fields[i]);
        ps[i] = (DclParam){.label = fields[i]->name, .name = fields[i]->name, .type = ft};
        tps[i] = (TyParam){.type = ft};
    }
    f->param_items = ps;
    f->param_count = count;
    f->params_known = true;
    dcl_told(dcl_table(cx), &f->params, true);
    const TyFunc fn = {.params = tps, .param_count = count, .result = dcl_self_type(cx, type)};
    f->type_answer = ty_func(cx, &fn);
    dcl_told(dcl_table(cx), &f->type, ty_known(f->type_answer));
    *ONE_PUSH(a, &body->members) = &r->d;
    return &r->d;
}

/* Extensions in modules that nobody imports are left out, except those next to the type. */
static bool image_members_named(OneCx *cx, void *ctx, const Dcl *type, StrView name, DclVec *out) {
    DclImages *im = ctx;
    if (!from_here(im, type)) return true;
    const uint32_t before = out->count;
    const SdkIds found = sdk_members(im->sdk, type->image_id, name);
    const SdkScope *scope = found.count ? scope_of(cx, im) : NULL;
    const SdkModuleId home = dcl_rec(type)->mod->dcl->image_id;
    if (found.count && !scope) return dcl_unknown(cx, type, "what is imported is not known");
    for (uint32_t i = 0; i < found.count; i++) {
        SdkDecl s;
        const bool read = sdk_decl(im->sdk, found.ids[i], &s);
        if (read && ((s.module != home && !sdk_scope_has(scope, s.module)) || renamed(cx, &s))) continue;
        if (!put(cx, im, type, found.ids[i], out)) return false;
    }
    adopted_methods(cx, im, type, name, out);
    if (sv_eq_cstr(name, "init") && !has_zero_param_init(im, out, before) && c_struct_allows_zero_init(im, type)) {
        *ONE_PUSH(cx->module->arena, out) = synthetic_c_zero_init(cx, im, type);
    }
    if (sv_eq_cstr(name, "init")) {
        const Dcl *mw = synthetic_c_memberwise_init(cx, im, type, out, before);
        if (mw) *ONE_PUSH(cx->module->arena, out) = mw;
    }
    return true;
}

static bool image_members(OneCx *cx, void *ctx, const Dcl *type_or_ext, DclList *out) {
    DclImages *im = ctx;
    DclBody *body = dcl_body_of(cx, type_or_ext);
    SdkDecl s;
    if (!body->members_in) {
        if (!sdk_decl(im->sdk, type_or_ext->image_id, &s)) return dcl_unknown(cx, type_or_ext, "not in the image");
        body->members_in = true;
        for (uint32_t i = 0; i < s.members.count; i++) {
            const Dcl *d = record(cx, im, s.members.ids[i]);
            SdkDecl member;
            if (!d) body->open = "a member cannot be read from the image";
            else if (sdk_decl(im->sdk, s.members.ids[i], &member) && renamed(cx, &member)) body->open = "a member has another name in Swift 6 mode";
            else *ONE_PUSH(cx->module->arena, &body->members) = d;
        }
    }
    *out = (DclList){body->members.items, body->members.count};
    return !body->open || dcl_unknown(cx, type_or_ext, "%s", body->open);
}

/* ---- Generic signatures: those of the stock compiler ---- */

/* A mirrored method uses the class's generic context. The protocol's Self
 * parameter in the image belongs to the original requirement alone. */
static const Dcl *signature_owner(const DclImages *im, const Dcl *d) {
    SdkDecl s;
    if (d->kind == DCL_FUNC && (d->flags & DCL_F_OBJC) && d->parent->kind == DCL_CLASS &&
        sdk_decl(im->sdk, d->image_id, &s) && (s.flags & SDK_DECL_PROTOCOL_MEMBER)) return d->parent;
    return d;
}

static bool image_generic_index(OneCx *cx, void *ctx, const Dcl *d, StrView name, uint32_t *depth, uint32_t *index,
                                bool *is_pack) {
    (void)cx;
    const DclImages *im = ctx;
    SdkGenerics g, outer = {0};
    if (d->kind == DCL_MODULE || signature_owner(im, d) != d || !sdk_generics(im->sdk, d->image_id, &g)) return false;
    const Dcl *around = d->kind == DCL_EXTENSION ? dcl_rec(d)->body->nominal : d->parent;
    if (around && around->kind != DCL_MODULE) (void)sdk_generics(im->sdk, around->image_id, &outer);
    for (uint32_t i = outer.param_count; i < g.param_count; i++) {
        if (!sv_eq_cstr(name, g.params[i].name)) continue;
        *depth = g.params[i].depth;
        *index = g.params[i].index;
        *is_pack = g.params[i].is_pack;
        return true;
    }
    return false;
}

static StrView image_generic_name(OneCx *cx, void *ctx, const Dcl *d, uint32_t depth, uint32_t index) {
    (void)cx;
    const DclImages *im = ctx;
    SdkGenerics g;
    d = signature_owner(im, stored_decl(d));
    if (d->kind == DCL_MODULE || !sdk_generics(im->sdk, d->image_id, &g)) return sv_empty();
    for (uint32_t i = 0; i < g.param_count; i++) {
        /* "$0": `some P` */
        if (g.params[i].depth == depth && g.params[i].index == index && g.params[i].name[0] != '$') return sv_from_cstr(g.params[i].name);
    }
    return sv_empty();
}

/* `let N: Int` is written like any other parameter in the tree. */
static bool is_value_param(OneCx *cx, DclImages *im, const Dcl *d, StrView name) {
    AstGenericClause clause;
    AstWhereClause where;
    if (!dcl_own_generics(d, &clause, &where)) return false;
    for (uint32_t i = 0; i < clause.param_count; i++) {
        const AstType *constraint = dcl_plain_type(clause.params[i].constraint);
        if (!constraint || !sv_eq(clause.params[i].name.name, name)) continue;
        const Dcl *type;
        return image_named(cx, im, constraint, &type) && type && type->kind == DCL_STRUCT;
    }
    return false;
}

static bool read_params(OneCx *cx, DclImages *im, const Dcl *d, const SdkGenerics *g, DclSigBuild *b) {
    const Dcl *around = d->kind == DCL_EXTENSION ? dcl_rec(d)->body->nominal : d->parent;
    const GenSig *outer = NULL;
    if (around && around->kind != DCL_MODULE && !dcl_sig(cx, around, &outer)) return false;
    for (uint32_t i = 0; i < g->param_count; i++) {
        const SdkGenericParam *p = &g->params[i];
        while (b->depths.count <= p->depth) *ONE_PUSH(cx->scratch, &b->depths) = 0;
        if (p->index != b->depths.items[p->depth]++ || p->depth + 1u != b->depths.count) return false;
        const bool is_value = outer && i < outer->param_count ? outer->params[i].is_value
 : is_value_param(cx, im, d, sv_from_cstr(p->name));
        *ONE_PUSH(cx->scratch, &b->params) = (GenParam){.is_pack = p->is_pack, .is_value = is_value};
    }
    return true;
}

static uint32_t flat_number(const DclSigBuild *b, const Ty *param) {
    uint32_t n = param->as.param.index;
    for (uint32_t i = 0; i < param->as.param.depth; i++) n += b->depths.items[i];
    return n;
}

/* False: a type in it cannot be told, perhaps because a requirement that comes later is needed for that. */
static bool read_requirement(DclTypeCx *t, DclImages *im, const SdkRequirement *q) {
    static const GenReqKind kinds[] = {
        [SDK_REQ_CONFORMS] = GEN_CONFORMS, [SDK_REQ_SUPERCLASS] = GEN_SUPERCLASS, [SDK_REQ_SAME_TYPE] = GEN_SAME_TYPE,
        [SDK_REQ_CLASS_BOUND] = GEN_ANY_OBJECT, [SDK_REQ_SAME_SHAPE] = GEN_SAME_SHAPE,
        [SDK_REQ_NOT_COPYABLE] = GEN_INVERSE, [SDK_REQ_NOT_ESCAPABLE] = GEN_INVERSE,
    };
    OneCx *cx = t->cx;
    if ((size_t)q->kind >= sizeof kinds / sizeof kinds[0]) return false;
    GenReq r = {.kind = kinds[q->kind], .subject = dcl_type_in(t, q->subject)};
    if (!ty_known(r.subject) || (r.subject->kind != TY_PARAM && r.subject->kind != TY_ASSOC)) return false;
    if (r.kind == GEN_CONFORMS) {
        r.proto = record(cx, im, q->decl);
        if (!r.proto) return false;
    } else if (r.kind == GEN_INVERSE) {
        const bool copyable = q->kind == SDK_REQ_NOT_COPYABLE;
        if (r.subject->kind == TY_PARAM && t->build->owner->kind != DCL_PROTOCOL) {
            GenParam *p = &t->build->params.items[flat_number(t->build, r.subject)];
            if (copyable) p->not_copyable = true;
            else p->not_escapable = true;
            return true;
        }
        r.proto = dcl_known(cx, copyable ? DCL_K_COPYABLE : DCL_K_ESCAPABLE);
        if (!r.proto) return false;
    } else if (r.kind != GEN_ANY_OBJECT) {
        r.type = dcl_type_in(t, q->other);
        if (!ty_known(r.type)) return false;
    }
    *ONE_PUSH(cx->scratch, &t->build->reqs) = r;
    return true;
}

/* `T.Element == U.Element` can stand before `U: Sequence`: whatever is left is tried again as long as that helps. */
static bool read_requirements(OneCx *cx, DclImages *im, const Dcl *d, const SdkGenerics *g, DclSigBuild *b) {
    DclTypeCx t = {.cx = cx, .scope = d, .asked = d, .build = b};
    bool *done = ONE_NEW_N(cx->scratch, bool, g->requirement_count);
    uint32_t left = g->requirement_count;
    for (bool helps = true; left && helps;) {
        helps = false;
        for (uint32_t i = 0; i < g->requirement_count; i++) {
            if (done[i] || !read_requirement(&t, im, &g->requirements[i])) continue;
            done[i] = helps = true;
            left--;
        }
    }
    for (uint32_t i = 0; left && i < g->requirement_count; i++) {
        const AstType *subject = g->requirements[i].subject, *other = g->requirements[i].other;
        if (done[i]) continue;
        const Ty *type = dcl_type_in(&t, subject);
        const char *text = ty_known(type) ? ty_str(cx, type) : "a type that is not known";
        return dcl_unknown(cx, d, "generic requirement %u of kind %d is not understood: %s%s", i, (int)g->requirements[i].kind, text,
                           other && !ty_known(dcl_type_in(&t, other)) ? ", and another one" : "");
    }
    return true;
}

static void add_self(OneCx *cx, DclSigBuild *b, const Dcl *proto) {
    *ONE_PUSH(cx->scratch, &b->reqs) = (GenReq){.kind = GEN_CONFORMS, .subject = ty_param(cx, 0, 0, false), .proto = proto};
}

static bool make_sig(OneCx *cx, DclImages *im, const Dcl *d, const GenSig **out) {
    DclSigBuild b = {.owner = d};
    SdkGenerics g;
    SdkDecl s;
    if (!sdk_generics(im->sdk, d->image_id, &g)) {
        if (!d->image_id && d->kind == DCL_INIT && (d->flags & DCL_F_IMPLICIT)) return true;
        if (sdk_decl(im->sdk, d->image_id, &s) && !(s.flags & SDK_DECL_GENERICS_UNKNOWN)) return true;
        if (d->kind == DCL_INIT && (d->flags & DCL_F_IMPLICIT) && d->image_id == SDK_NONE) return true;
        return dcl_unknown(cx, d, "the image does not know its generic requirements");
    }
    const Dcl *type = d->kind == DCL_PROTOCOL ? d : dcl_nominal(cx, d);
    if (type && type->kind == DCL_PROTOCOL) add_self(cx, &b, type);
    if (d->kind == DCL_PROTOCOL) {
        const DclVec *protocols;
        const Ty *superclass;
        (void)dcl_heritage(cx, d, &protocols, &superclass);
        const DclBody *body = dcl_body_of(cx, d);
        *ONE_PUSH(cx->scratch, &b.depths) = 1;
        *ONE_PUSH(cx->scratch, &b.params) = (GenParam){.not_copyable = body->not_copyable, .not_escapable = body->not_escapable};
    } else if (!read_params(cx, im, d, &g, &b)) {
        const Dcl *around = dcl_from_image(d) && d->kind == DCL_EXTENSION ? dcl_rec(d)->body->nominal : d->parent;
        return dcl_unknown(cx, d, "the generic parameters around it are not known: %s", dcl_why(cx, around));
    } else if (!read_requirements(cx, im, d, &g, &b)) {
        return false;
    }
    *out = ty_sig(cx, b.depths.items, b.depths.count, b.params.items, b.reqs.items, b.reqs.count);
    return *out ? true : dcl_unknown(cx, d, "the generic requirements contradict each other or are not understood");
}

static bool image_sig(OneCx *cx, void *ctx, const Dcl *d, const GenSig **out) {
    d = signature_owner(ctx, stored_decl(d));
    if (d->kind == DCL_MODULE) return true;
    DclTable *t = dcl_table(cx);
    DclFacts *f = dcl_facts_of(cx, d);
    const DclAsked asked = dcl_ask(t, &f->sig);
    if (asked == DCL_ASK_BUSY) return dcl_unknown(cx, d, "a generic signature that depends on itself");
    if (asked == DCL_ASK_NEW) {
        f->sig_answer = NULL;
        f->sig_known = make_sig(cx, ctx, d, &f->sig_answer);
        dcl_told(t, &f->sig, f->sig_known);
    }
    *out = f->sig_answer;
    return f->sig_known;
}

/* The requirement signature, minimal as the stock compiler states it. */
static bool make_demands(OneCx *cx, DclImages *im, const Dcl *proto, DclFacts *f) {
    DclSigBuild b = {.owner = proto};
    SdkGenerics g;
    if (!sdk_generics(im->sdk, proto->image_id, &g)) return dcl_unknown(cx, proto, "the image does not know what it demands");
    *ONE_PUSH(cx->scratch, &b.depths) = 1;
    *ONE_PUSH(cx->scratch, &b.params) = (GenParam){0};
    add_self(cx, &b, proto);                                                 /* so that Self.Element is found */
    if (!read_requirements(cx, im, proto, &g, &b)) return false;
    f->demand_count = b.reqs.count - 1;
    GenReq *kept = ONE_NEW_N(cx->module->arena, GenReq, f->demand_count);
    if (f->demand_count) memcpy(kept, b.reqs.items + 1, sizeof *kept * f->demand_count);
    f->demand_items = kept;
    return true;
}

static bool image_proto_reqs(OneCx *cx, void *ctx, const Dcl *proto, const GenReq **out, uint32_t *count) {
    DclTable *t = dcl_table(cx);
    DclFacts *f = dcl_facts_of(cx, proto);
    const DclAsked asked = dcl_ask(t, &f->demands);
    if (asked == DCL_ASK_BUSY) return dcl_unknown(cx, proto, "requirements that depend on themselves");
    if (asked == DCL_ASK_NEW) {
        f->demands_known = make_demands(cx, ctx, proto, f);
        dcl_told(t, &f->demands, f->demands_known);
    }
    if (!f->demands_known) return false;
    *out = f->demand_items;
    *count = f->demand_count;
    return true;
}

/* ---- Parameters ---- */

static bool is_of_call(const AstExpr *e) {
    static const char *const names[] = {"#file", "#fileID", "#filePath", "#line", "#column", "#function", "#dsohandle",
                                        "#isolation"};
    for (size_t i = 0; e->kind == EXPR_POUND_EXPR && i < sizeof names / sizeof names[0]; i++) {
        if (sv_eq_cstr(e->as.pound.name, names[i])) return true;
    }
    return e->kind == EXPR_POUND_EXPR && e->as.pound.is_default;
}

static bool image_params_done(OneCx *cx, void *ctx, const Dcl *d, DclParam *items, uint32_t count) {
    DclImages *im = ctx;
    SdkSignature s;
    if (d->kind == DCL_CASE) {                  /* no library exports a function that makes one of its associated values */
        for (uint32_t i = 0; i < count; i++) {
            if (items[i].expr) items[i].def = is_of_call(items[i].expr) ? DCL_DEF_CALLER : DCL_DEF_CLIENT;
        }
        return true;
    }
    if (!d->image_id && d->kind == DCL_INIT && (d->flags & DCL_F_IMPLICIT)) return true;
    if (!sdk_signature(im->sdk, d->image_id, &s) || s.param_count != count) {
        return dcl_unknown(cx, d, "the image does not know its parameters");
    }
    for (uint32_t i = 0; i < count; i++) {
        const SdkParam *from = &s.params[i];
        if (from->builder && !(items[i].builder = record(cx, im, from->builder))) {
            return dcl_unknown(cx, d, "the result builder of a parameter is not known");
        }
        if (!(from->flags & SDK_PARAM_HAS_DEFAULT)) continue;
        if (items[i].expr && is_of_call(items[i].expr)) items[i].def = DCL_DEF_CALLER;
        else if (from->default_symbol) items[i].def = DCL_DEF_GENERATOR;
        else if (items[i].expr) items[i].def = DCL_DEF_CLIENT;
        else return dcl_unknown(cx, d, "a default argument without a symbol or a text");
    }
    SdkDecl sd, parent_sd;
    SdkForeign df, around;
    if (d->kind == DCL_INIT && count && d->parent && d->parent->kind == DCL_STRUCT && d->image_id && d->parent->image_id &&
        sdk_decl(im->sdk, d->image_id, &sd) && (sd.flags & SDK_DECL_FROM_CLANG) &&
        (!sdk_foreign(im->sdk, d->image_id, &df) || !df.kind) &&
        sdk_foreign(im->sdk, d->parent->image_id, &around) &&
        (around.kind == SDK_FOREIGN_STRUCT || around.kind == SDK_FOREIGN_UNION) &&
        sdk_decl(im->sdk, d->parent->image_id, &parent_sd)) {
        const Dcl *opt_decl = dcl_known(cx, DCL_K_OPTIONAL);
        for (uint32_t i = 0; i < count; i++) {
            const Ty *type = items[i].type;
            if (!ty_known(type) || items[i].variadic) continue;
            const bool optional = opt_decl && ty_decl(type) == opt_decl;
            const Ty *func = optional ? type->as.nominal.args[0] : type;
            if (!func || func->kind != TY_FUNC || func->as.func.rep != TY_REP_THICK) continue;
            const StrView field_name = items[i].label.len ? items[i].label : items[i].name;
            for (uint32_t m = 0; m < parent_sd.members.count; m++) {
                SdkDecl fd;
                SdkForeign ff;
                if (!sdk_decl(im->sdk, parent_sd.members.ids[m], &fd) || fd.kind != DECL_VAR ||
                    (fd.flags & SDK_DECL_STATIC) || !sv_eq_cstr(field_name, fd.name) ||
                    !sdk_foreign(im->sdk, parent_sd.members.ids[m], &ff) || ff.kind != SDK_FOREIGN_FIELD) continue;
                const char *code = ff.encoding ? ff.encoding : "";
                while (*code && strchr("rnNoORVA", *code)) code++;
                if (!strncmp(code, "^?", 2) || !strncmp(code, "@?", 2)) {
                    TyFunc as_in_c = func->as.func;
                    as_in_c.rep = *code == '^' ? TY_REP_C : TY_REP_BLOCK;
                    as_in_c.escaping = true;
                    const Ty *fixed = ty_func(cx, &as_in_c);
                    if (optional) fixed = ty_optional(cx, fixed);
                    items[i].type = fixed;
                    if (items[i].decl) dcl_facts_of(cx, items[i].decl)->type_answer = fixed;
                }
                break;
            }
        }
    }
    return true;
}

/* ---- Symbols and reach ---- */

static const char *plain(const char *symbol) {
    return symbol && symbol[0] == '_' ? symbol + 1 : symbol;
}

static const char *symbol_of(const DclImages *im, const Dcl *d, SdkSymbolKind kind) {
    static const SdkSymbolKind accessors[DCL_ACC_COUNT] = {
        [DCL_GET] = SDK_SYM_GETTER, [DCL_SET] = SDK_SYM_SETTER, [DCL_MODIFY] = SDK_SYM_MODIFY, [DCL_READ] = SDK_SYM_READ,
        [DCL_ADDRESS] = SDK_SYM_ADDRESSOR,
    };
    static const SdkSymbolKind thunks[DCL_ACC_COUNT] = {
        [DCL_GET] = SDK_SYM_DISPATCH_THUNK, [DCL_SET] = SDK_SYM_DISPATCH_THUNK_SETTER,
        [DCL_MODIFY] = SDK_SYM_DISPATCH_THUNK_MODIFY, [DCL_READ] = SDK_SYM_DISPATCH_THUNK_READ,
    };
    if (d->kind == DCL_PARAM || d->kind == DCL_MODULE) return NULL;
    if (d->kind == DCL_ACCESSOR) {
        const SdkSymbolKind own = (kind == SDK_SYM_DISPATCH_THUNK ? thunks : accessors)[d->acc];
        if ((kind != SDK_SYM_ENTITY && kind != SDK_SYM_DISPATCH_THUNK) || own == SDK_SYM_ENTITY) return NULL;
        kind = own;
        d = d->parent;
    }
    return plain(sdk_symbol(im->sdk, d->image_id, kind));
}

const Dcl *dcl_image_decl(OneCx *cx, SdkDeclId id) {
    DclImages *im = cx->module->images;
    return im && im->sdk ? record(cx, im, id) : NULL;
}

SdkImage *dcl_sdk_image(OneCx *cx) {
    return cx->module->images && cx->module->images->opened ? cx->module->images->sdk : NULL;
}

SdkImage *dcl_peek_sdk_image(OneCx *cx) {
    const OneOptions *o = cx->options;
    if (cx->module->images) return cx->module->images->sdk;
    if (!o->sdk_image_path) return NULL;
    DclImages *im = cx->module->images = ONE_NEW(cx->module->arena, DclImages);
    char err[1024];
    im->sdk = sdk_image_open(o->sdk_image_path, err, sizeof err);
    return im->sdk;
}

const char *dcl_image_symbol(OneCx *cx, const Dcl *d, SdkSymbolKind kind) {
    const DclImages *im = cx->module->images;
    return im && from_here(im, d) ? symbol_of(im, d, kind) : NULL;
}

const char *dcl_image_entity(OneCx *cx, const Dcl *d) {
    const DclImages *im = cx->module->images;
    return im && from_here(im, d) ? sdk_mangled(im->sdk, d->image_id) : NULL;
}

const char *dcl_image_default_symbol(OneCx *cx, const Dcl *d, uint32_t param) {
    const DclImages *im = cx->module->images;
    SdkSignature s;
    if (!im || !from_here(im, d) || !sdk_signature(im->sdk, d->image_id, &s) || param >= s.param_count) return NULL;
    return plain(s.params[param].default_symbol);
}

/* An open class of a library that may change exports the thunks of its accessors, not the accessors. */
static bool accessor_exported(const DclImages *im, const Dcl *d) {
    static const SdkSymbolKind thunks[DCL_ACC_COUNT] = {
        [DCL_GET] = SDK_SYM_DISPATCH_THUNK, [DCL_SET] = SDK_SYM_DISPATCH_THUNK_SETTER, [DCL_MODIFY] = SDK_SYM_DISPATCH_THUNK_MODIFY,
        [DCL_READ] = SDK_SYM_DISPATCH_THUNK_READ,
    };
    return symbol_of(im, d, SDK_SYM_ENTITY) || (thunks[d->acc] && symbol_of(im, d->parent, thunks[d->acc]));
}

static bool exported(const DclImages *im, const Dcl *d) {
    static const SdkSymbolKind of_type[] = {SDK_SYM_METADATA_ACCESSOR, SDK_SYM_NOMINAL_DESCRIPTOR, SDK_SYM_METADATA};
    static const SdkSymbolKind of_var[] = {SDK_SYM_GETTER, SDK_SYM_ADDRESSOR, SDK_SYM_READ, SDK_SYM_SETTER,
                                             SDK_SYM_DISPATCH_THUNK, SDK_SYM_DISPATCH_THUNK_READ};
    static const SdkSymbolKind of_init[] = {SDK_SYM_ALLOC_INIT, SDK_SYM_INIT, SDK_SYM_DISPATCH_THUNK_ALLOC,
                                               SDK_SYM_ENTITY};                                     /* the last: @_silgen_name */
    static const SdkSymbolKind of_deinit[] = {SDK_SYM_DEINIT, SDK_SYM_DEALLOCATOR};
    static const SdkSymbolKind of_other[] = {SDK_SYM_ENTITY, SDK_SYM_DISPATCH_THUNK};
    static const SdkSymbolKind of_protocol[] = {SDK_SYM_PROTOCOL_DESCRIPTOR};
    const SdkSymbolKind *kinds = of_other;
    size_t count = 2;
    if (dcl_is_type(d)) kinds = of_type, count = 3;
    else if (d->kind == DCL_VAR || d->kind == DCL_SUBSCRIPT) kinds = of_var, count = 6;
    else if (d->kind == DCL_INIT) kinds = of_init, count = 4;
    else if (d->kind == DCL_DEINIT) kinds = of_deinit;
    else if (d->kind == DCL_PROTOCOL) kinds = of_protocol, count = 1;
    for (size_t i = 0; i < count; i++) {
        if (symbol_of(im, d, kinds[i])) return true;
    }
    return false;
}

/* ---- Storage ---- */

/* Whether it is certain that a property with accessors has no memory of its own. In a type whose layout may change, and
 * for a static or global one, an interface writes a stored property as `{ get set }` too. */
static bool surely_computed(const DclImages *im, const Dcl *d, const SdkDecl *s, const AstAccessor *accs, uint32_t count) {
    SdkDecl type;
    if (d->kind == DCL_SUBSCRIPT || d->parent->kind == DCL_PROTOCOL) return true;
    if (s->flags & (SDK_DECL_INLINABLE | SDK_DECL_CLIENT_EMITTED)) return true;                              /* has a body */
    for (uint32_t i = 0; i < count; i++) {
        if (accs[i].has_body || accs[i].is_async || accs[i].is_throws) return true;
    }
    if ((d->flags & DCL_F_STATIC) || d->parent->kind == DCL_MODULE) return false;
    if (d->parent->kind == DCL_EXTENSION || d->parent->kind == DCL_ENUM) return true;
    return sdk_decl(im->sdk, d->parent->image_id, &type) && (type.flags & SDK_DECL_FIXED_LAYOUT);
}

/* An option set, a plain C enum and the struct for an error code hold what the importer gives them, and nothing else: as a
 * `let`, or a `var` for the enum. The struct for a typedef does so too if C has a value of that type: dcl_lists.c has the others. */
static bool holds_raw_value(const DclImages *im, const Dcl *d) {
    SdkForeign around;
    if (d->kind != DCL_VAR || (d->flags & DCL_F_STATIC) || d->parent->kind != DCL_STRUCT) return false;
    if (!sdk_foreign(im->sdk, d->parent->image_id, &around)) return false;
    return around.kind == SDK_FOREIGN_ENUM ||
           ((d->flags & DCL_F_LET) && (around.kind == SDK_FOREIGN_OPTION_SET || around.kind == SDK_FOREIGN_ERROR_ENUM));
}

static bool is_value_of_c(OneCx *cx, const Dcl *d) {
    static const DclKnown kNumbers[] = {
        DCL_K_INT, DCL_K_UINT, DCL_K_INT8, DCL_K_UINT8, DCL_K_INT16, DCL_K_UINT16, DCL_K_INT32, DCL_K_UINT32,
        DCL_K_INT64, DCL_K_UINT64, DCL_K_BOOL, DCL_K_FLOAT, DCL_K_DOUBLE, DCL_K_CGFLOAT,
        DCL_K_OPAQUE_POINTER, DCL_K_UNSAFE_POINTER, DCL_K_UNSAFE_MUTABLE_POINTER,
        DCL_K_UNSAFE_RAW_POINTER, DCL_K_UNSAFE_MUTABLE_RAW_POINTER,
        DCL_K_SELECTOR, DCL_K_OBJC_BOOL,
    };
    for (size_t i = 0; i < sizeof kNumbers / sizeof *kNumbers; i++)
        if (dcl_is_known(cx, d, kNumbers[i])) return true;
    return d && (d->kind == DCL_CLASS || dcl_foreign(cx, d));
}

/* A typedef of an Objective-C object that Swift bridges to a value type (String, Data, ...): the object is stored in a
 * hidden property, and `rawValue` is computed from it. */
static bool is_bridged_newtype_value(OneCx *cx, const Dcl *raw, const SdkForeign *around) {
    if (!raw) return false;
    if (dcl_is_known(cx, raw, DCL_K_STRING)) return true;
    if (!around->encoding || around->encoding[0] != '@') return false;
    const Dcl *bridgeable = dcl_known(cx, DCL_K_OBJC_BRIDGEABLE);
    const DclConf *conf = NULL;
    return bridgeable && dcl_find_conformance(cx, raw, bridgeable, &conf) && conf && !conf->unavailable;
}

/* The raw value in the struct for a typedef. */
static void correct_newtype(OneCx *cx, const Dcl *d, const SdkForeign *around, DclStorage *out) {
    if (!(d->flags & DCL_F_LET) || (d->flags & DCL_F_STATIC) || !sv_eq_cstr(d->name, "rawValue")) return;
    const Dcl *raw = ty_decl(dcl_type(cx, d));
    out->stored = is_value_of_c(cx, raw);
    out->maybe_stored = !out->stored && !is_bridged_newtype_value(cx, raw, around);
}

static void correct_foreign(OneCx *cx, const DclImages *im, const Dcl *d, const SdkForeign *f, uint32_t count, DclStorage *out) {
    SdkForeign around;
    const bool in_union = d->parent->kind != DCL_MODULE && sdk_foreign(im->sdk, d->parent->image_id, &around) &&
                          around.kind == SDK_FOREIGN_UNION;
    const bool in_newtype = d->parent->kind == DCL_STRUCT && sdk_foreign(im->sdk, d->parent->image_id, &around) &&
                            around.kind == SDK_FOREIGN_NEWTYPE;
    const bool shared = in_union || (f->flags & SDK_FOREIGN_BITFIELD);
    out->stored = ((f->kind == SDK_FOREIGN_FIELD || f->kind == SDK_FOREIGN_GLOBAL) && !shared) || holds_raw_value(im, d);
    out->maybe_stored = f->kind == SDK_FOREIGN_FIELD && shared;
    if (in_newtype) correct_newtype(cx, d, &around, out);
    /* The header can declare it readonly, and once more with a setter in an extension of the class. */
    if (f->kind == SDK_FOREIGN_OBJC_PROPERTY && *f->setter) out->settable = true;
    /* A header subscript without an accessor block is read-write unless it specifies `{ get }`. */
    if (d->kind == DCL_SUBSCRIPT && f->kind == SDK_FOREIGN_OBJC_METHOD && !count &&
        (!d->ast || !d->ast->as.func_decl.has_body)) {
        out->settable = true;
    }
}

static void image_correct(OneCx *cx, void *ctx, const Dcl *d, const AstAccessor *accs, uint32_t count, DclStorage *out) {
    (void)cx;
    const DclImages *im = ctx;
    SdkDecl s;
    SdkForeign f;
    if (sdk_foreign(im->sdk, d->image_id, &f)) {
        correct_foreign(cx, im, d, &f, count, out);
        return;
    }
    const bool found = sdk_decl(im->sdk, d->image_id, &s), implicit = found && (s.flags & SDK_DECL_IMPLICIT);
    if (implicit) out->settable = sdk_symbol(im->sdk, d->image_id, SDK_SYM_SETTER) != NULL;
    else if (found && (s.flags & SDK_DECL_FROM_CLANG) && d->kind == DCL_SUBSCRIPT && !count &&
             (!d->ast || !d->ast->as.func_decl.has_body)) {
        out->settable = true;
    }
    out->stored = found && ((s.flags & SDK_DECL_STORED) || (out->stored && !implicit));
    out->maybe_stored = !out->stored && !(found && surely_computed(im, d, &s, accs, count));
}

static bool image_has_accessor(OneCx *cx, void *ctx, const Dcl *d, DclAcc which) {
    (void)cx;
    const DclImages *im = ctx;
    if (which != DCL_MODIFY) return true;
    /* Storage that each client compiles for itself: the one that needs its `modify` makes that as well (lw_library.c). */
    SdkDecl s;
    if (sdk_decl(im->sdk, d->image_id, &s) && (s.flags & SDK_DECL_CLIENT_EMITTED) && !s.back_deployed_before) return true;
    return sdk_symbol(im->sdk, d->image_id, SDK_SYM_MODIFY) || sdk_symbol(im->sdk, d->image_id, SDK_SYM_DISPATCH_THUNK_MODIFY);
}

static DclReach foreign_reach(OneCx *cx, const Dcl *d, const SdkForeign *f) {
    switch (f->kind) {
        case SDK_FOREIGN_OBJC_CLASS: case SDK_FOREIGN_OBJC_PROTOCOL: case SDK_FOREIGN_OBJC_METHOD:
        case SDK_FOREIGN_OBJC_PROPERTY: return DCL_OBJC;
        case SDK_FOREIGN_FUNCTION:
            if (f->flags & SDK_FOREIGN_UNPROTOTYPED_CALL) return DCL_NOWHERE;
            if (!(f->flags & SDK_FOREIGN_INLINE_ONLY)) return DCL_C;
            if (f->c_body) return DCL_INLINE_C;
            dcl_unknown(cx, d, "an inline function of a header without its body");
            return DCL_REACH_UNKNOWN;
        default: return DCL_C;
    }
}

/* `init(rawValue:)` and `rawValue`, which importing gives to a C type, and the inits of a C struct: the header has no such
 * thing. The image may have them in an extension. */
static bool is_added_by_import(const DclImages *im, const Dcl *d, const SdkForeign *f) {
    SdkForeign around;
    SdkDecl s;
    if (!sdk_decl(im->sdk, d->image_id, &s) || s.nominal == SDK_NONE || !sdk_foreign(im->sdk, s.nominal, &around)) return false;
    if (around.kind == SDK_FOREIGN_ERROR_ENUM && d->parent->kind == DCL_STRUCT &&
        (d->flags & DCL_F_STATIC) && d->kind == DCL_VAR && sv_eq_cstr(d->name, "errorDomain")) {
        return !f->kind || f->kind == SDK_FOREIGN_GLOBAL;
    }
    if (f->kind) return false;
    if (around.kind == SDK_FOREIGN_STRUCT || around.kind == SDK_FOREIGN_UNION) return d->kind == DCL_INIT;
    if (around.kind == SDK_FOREIGN_ERROR_ENUM && d->parent->kind != DCL_ENUM) {
        return d->parent->kind == DCL_STRUCT && !(d->flags & DCL_F_STATIC) &&
               (d->kind == DCL_INIT || (d->kind == DCL_VAR && sv_eq_cstr(d->name, "_nsError")));
    }
    return (d->kind == DCL_INIT || d->kind == DCL_VAR) &&
           (around.kind == SDK_FOREIGN_NEWTYPE || around.kind == SDK_FOREIGN_OPTION_SET || around.kind == SDK_FOREIGN_ENUM ||
            around.kind == SDK_FOREIGN_ERROR_ENUM);
}

static DclReach image_reach(OneCx *cx, void *ctx, const Dcl *d) {
    const DclImages *im = ctx;
    const Dcl *of = stored_decl(d);
    SdkForeign f;
    SdkDecl s;
    if (of->kind == DCL_MACRO || of->kind == DCL_OPERATOR || of->kind == DCL_PRECEDENCE) return DCL_NOWHERE;
    if (of->kind == DCL_INIT && !of->image_id && (of->flags & DCL_F_IMPLICIT)) return DCL_CLIENT;
    if (of->kind == DCL_MODULE || !sdk_decl(im->sdk, of->image_id, &s)) return DCL_REACH_UNKNOWN;
    if ((of->flags & DCL_F_UNAVAILABLE)) return DCL_NOWHERE;
    if (sdk_foreign(im->sdk, of->image_id, &f)) return is_added_by_import(im, of, &f) ? DCL_CLIENT : foreign_reach(cx, of, &f);
    if (s.flags & SDK_DECL_CLIENT_EMITTED) {
        if (!s.back_deployed_before) return DCL_CLIENT;
        return cx->options->min_os < s.back_deployed_before ? DCL_BACK_DEPLOY : DCL_EXTERNAL;
    }
    if (of->kind == DCL_EXTENSION || of->kind == DCL_TYPEALIAS) return DCL_EXTERNAL;
    if (of->parent->kind == DCL_PROTOCOL || of->kind == DCL_CASE) return image_reach(cx, ctx, of->parent);
    if (d->kind == DCL_ACCESSOR ? accessor_exported(im, d) : exported(im, of)) return DCL_EXTERNAL;
    if (of->flags & DCL_F_MARKER) return DCL_NOWHERE;
    if (of->flags & (DCL_F_DYNAMIC | DCL_F_OBJC)) return DCL_OBJC;
    dcl_unknown(cx, d, "the library does not export it, and the interface has no body");
    return DCL_REACH_UNKNOWN;
}

/* The C name in the stock name of a type that stands in no other one: "CLError" in "$sSC7CLErrorLeV". NULL: there is none. */
static const char *name_in_symbol(OneCx *cx, const char *stock) {
    if (strncmp(stock, "$sSo", 4) != 0 && strncmp(stock, "$sSC", 4) != 0) return NULL;
    char *name;
    const unsigned long length = stock[4] >= '1' && stock[4] <= '9' ? strtoul(stock + 4, &name, 10) : 0;
    if (!length || strlen(name) <= length) return NULL;
    const char *kind = name + length;
    if (strcmp(kind, "V") != 0 && strcmp(kind, "a") != 0 && strcmp(kind, "LeV") != 0) return NULL;
    return one_printf(cx->module->arena, "%.*s", (int)length, name);
}

/* A copy that lives as long as the record. */
static const struct SdkForeign *image_foreign(OneCx *cx, void *ctx, const Dcl *d) {
    const DclImages *im = ctx;
    SdkForeign f;
    d = stored_decl(d);
    if (d->kind == DCL_MODULE || !sdk_foreign(im->sdk, d->image_id, &f) || is_added_by_import(im, d, &f)) return NULL;
    SdkForeign *kept = ONE_NEW(cx->module->arena, SdkForeign);
    *kept = f;
    /* The class declares a mirrored category method unconditionally. */
    if ((f.flags & SDK_FOREIGN_OPTIONAL_REQ) && d->parent && d->parent->kind == DCL_CLASS)
        kept->flags &= ~(uint32_t)SDK_FOREIGN_OPTIONAL_REQ;
    /* Older images kept the C spelling even when importing made a class. */
    if (d->kind == DCL_CLASS && f.kind == SDK_FOREIGN_TYPEDEF) kept->kind = SDK_FOREIGN_CF_CLASS;
    if (dcl_is_type(d)) {
        const char *name = sdk_mangled(im->sdk, d->image_id);
        const size_t length = name ? strlen(name) : 0;
        if (length && name[length - 1] == 'V') kept->flags |= SDK_FOREIGN_TAGGED;
        if (length && (!kept->c_name || !kept->c_name[0])) kept->c_name = name_in_symbol(cx, name);
    }
    return kept;
}

static uint32_t image_introduced(OneCx *cx, void *ctx, const Dcl *d) {
    (void)cx;
    const DclImages *im = ctx;
    uint32_t version = 0;
    for (d = stored_decl(d); d && d->kind != DCL_MODULE; d = d->parent) {
        SdkDecl s;
        if (sdk_decl(im->sdk, d->image_id, &s) && s.introduced > version) version = s.introduced;
    }
    return version;
}

static uint32_t image_back_deployed(OneCx *cx, void *ctx, const Dcl *d) {
    (void)cx;
    const DclImages *im = ctx;
    SdkDecl s;
    return sdk_decl(im->sdk, stored_decl(d)->image_id, &s) ? s.back_deployed_before : 0;
}

/* Symbols of the concurrency library name the module "Swift", which its interface does not say. The stock names of its
 * types do: $ss... or a substitution of the standard library. */
static bool named_swift(const DclImages *im, const SdkModule *m) {
    if (!(m->flags & SDK_MOD_SWIFT)) return false;
    for (uint32_t i = 0; i < m->decls.count; i++) {
        SdkDecl s;
        DclKind kind;
        if (!sdk_decl(im->sdk, m->decls.ids[i], &s) || (s.flags & SDK_DECL_FROM_CLANG) || !kind_of(s.kind, &kind)) continue;
        if (kind != DCL_STRUCT && kind != DCL_ENUM && kind != DCL_CLASS && kind != DCL_PROTOCOL) continue;
        const char *name = sdk_mangled(im->sdk, m->decls.ids[i]);
        if (!name || strncmp(name, "$s", 2) != 0) continue;
        return name[2] == 's' || (name[2] == 'S' && name[3] != 'o' && name[3] != 'C');
    }
    return false;
}

static const char *image_abi_name(OneCx *cx, void *ctx, const Dcl *module) {
    DclImages *im = ctx;
    SdkModule m;
    if (!sdk_module(im->sdk, module->image_id, &m)) return NULL;
    if (!im->abi) im->abi = ONE_NEW_N(cx->module->arena, uint8_t, im->module_count + 1u);
    uint8_t *known = &im->abi[module->image_id];
    if (!*known) *known = named_swift(im, &m) ? 2 : 1;
    return *known == 2 ? "Swift" : m.abi_name;
}

/* ---- Opening ---- */

/* dcl_lookup asks every module for the members of a type. One answers for all of them. */
static const DclImageOps *ops_for(bool first) {
#define OPS .named = image_named, .by_mangled = image_by_mangled, .params_done = image_params_done, .top = image_top, \
            .members = image_members, .sig = image_sig, .proto_reqs = image_proto_reqs, \
            .generic_index = image_generic_index, .generic_name = image_generic_name, \
            .attr_named = image_attr_named, .correct = image_correct, .has_accessor = image_has_accessor, \
            .foreign = image_foreign, .reach = image_reach, .introduced = image_introduced, \
            .back_deployed = image_back_deployed, \
            .abi_name = image_abi_name
    static const DclImageOps one = {.members_named = image_members_named, OPS}, others = {OPS};
#undef OPS
    return first ? &one : &others;
}

static bool cannot(OneCx *cx, const char *why) {
    return one_refuse(cx, ONE_DECLS, ONE_WHY_UNKNOWN, ONE_CAP_BASE, one_no_loc(), "the SDK image cannot be used: %s", why);
}

const char *dcl_platform_folder(Arena *arena, const char *sdk) {
    char path[PATH_MAX];                 /* both can be named through links */
    if (!sdk || !realpath(sdk, path)) return NULL;
    char *end = NULL;
    for (char *p = path; (p = strstr(p, "/SDKs/")) != NULL; p++) end = p;
    if (end) *end = 0;
    return one_printf(arena, "%s", path);
}

/* Modules for tests lie beside the SDK, in <platform>/Developer. An import finds one only through -I or -F, in the order of
 * the options and after no other module of that name. */
static bool finds_beside(OneCx *cx, const char *folder, const char *name) {
    const OneOptions *o = cx->options;
    const size_t size = folder ? strlen(folder) : 0;
    char found[PATH_MAX];
    for (uint32_t i = 0; size && i < o->include_dir_count + o->framework_dir_count; i++) {
        const bool plain = i < o->include_dir_count;
        const char *dir = plain ? o->include_dirs[i] : o->framework_dirs[i - o->include_dir_count];
        if (!realpath(one_printf(cx->scratch, plain ? "%s/%s.swiftmodule" : "%s/%s.framework", dir, name), found)) continue;
        return !strncmp(found, folder, size) && found[size] == '/';
    }
    return false;
}

static bool add_modules(OneCx *cx, DclImages *im) {
    bool first = true;
    const char *beside = dcl_platform_folder(cx->scratch, cx->options->sdk_path);
    for (SdkModuleId id = 1; id <= im->module_count; id++) {
        SdkModule m;
        if (!sdk_module(im->sdk, id, &m)) return cannot(cx, "a module in it is damaged");
        if (!strcmp(m.name, cx->options->module_name)) continue;                 /* nobody can import that one */
        if ((m.flags & SDK_MOD_BESIDE) && !finds_beside(cx, beside, m.name)) continue;
        DclMod *mod = dcl_add_image(cx, m.name, ops_for(first), im);
        mod->evolution = (m.flags & SDK_MOD_RESILIENT) != 0;
        mod->built_in = m.flags & SDK_MOD_MODE_6 ? 6 : m.flags & SDK_MOD_MODE_5 ? 5 : 0;
        mod->keeps_boxes = (m.flags & SDK_MOD_KEEPS_BOXES) != 0;
        dcl_rec(mod->dcl)->d.image_id = id;
        im->mods[id] = mod;
        first = false;
    }
    return true;
}

static bool open_sdk(OneCx *cx, DclImages *im) {
    const OneOptions *o = cx->options;
    char err[1024];
    if (!o->sdk_image_path) {
        if (dcl_mod_named(cx, sv_from_cstr("Swift"), false)) return true;    /* the prelude of a test */
        return cannot(cx, "none is named");
    }
    if (!im->sdk) {
        im->sdk = sdk_image_open(o->sdk_image_path, err, sizeof err);
        if (!im->sdk) return cannot(cx, err);
    }
    if (o->sdk_path && !sdk_image_matches(im->sdk, o->sdk_path, err, sizeof err)) return cannot(cx, err);
    im->decl_count = sdk_decl_count(im->sdk);
    im->module_count = sdk_module_count(im->sdk);
    im->pages = ONE_NEW_N(cx->module->arena, DclRec **, im->decl_count / PAGE + 1);
    im->mods = ONE_NEW_N(cx->module->arena, DclMod *, im->module_count + 1);
    im->reach = ONE_NEW_N(cx->module->arena, uint64_t *, im->module_count + 1);
    return add_modules(cx, im);
}

bool dcl_open_images(OneCx *cx) {
    if (cx->module->images && cx->module->images->opened) return cx->module->images->ok;
    DclImages *im = cx->module->images ? cx->module->images : (cx->module->images = ONE_NEW(cx->module->arena, DclImages));
    im->opened = true;
    im->ok = open_sdk(cx, im);
    return im->ok;
}

void dcl_close_images(OneModule *module) {
    /* Checkers borrow declarations from the images but can also exist without an image. */
    tq_close_module(module);
    if (!module->images) return;
    if (module->images->scope) sdk_scope_free(module->images->scope);
    for (uint32_t i = 0; i < module->images->by_file_count; i++) sdk_scope_free(module->images->by_file[i]);
    if (module->images->sdk) sdk_image_close(module->images->sdk);
    module->images = NULL;
}

/* ---- Conformances ---- */

/* `id` is of a module that nobody can import here: one for tests beside the SDK that no option names, or the module that is
 * being compiled. What it adds to types of the SDK is not there either. */
static bool is_shut(const DclImages *im, SdkDeclId id) {
    SdkDecl s;
    return sdk_decl(im->sdk, id, &s) && !im->mods[s.module];
}

/* The type made of a typedef (swift_newtype) bridges to an object if the value in it does. No symbol graph tells that. */
static bool bridges_like_its_value(OneCx *cx, const Dcl *type, bool *out) {
    const SdkForeign *c = dcl_foreign(cx, type);
    DclList found;
    *out = false;
    if (!c || c->kind != SDK_FOREIGN_NEWTYPE) return true;
    if (!dcl_lookup(cx, type, sv_from_cstr("rawValue"), &found)) return false;
    const Dcl *value = NULL, *bridgeable = dcl_known(cx, DCL_K_OBJC_BRIDGEABLE);
    for (uint32_t i = 0; i < found.count; i++)
        if (found.items[i]->parent == type && found.items[i]->kind == DCL_VAR) value = ty_decl(dcl_type(cx, found.items[i]));
    if (!value || value == type || value->kind == DCL_CLASS || value->kind == DCL_PROTOCOL)
        return dcl_unknown(cx, type, "whether it stands for an object is not known");
    const DclConf *conf = NULL;
    if (bridgeable && !dcl_find_conformance(cx, value, bridgeable, &conf)) return false;
    *out = conf && !conf->unavailable;
    return true;
}

/* An older image lists the inherited conformances of a reference imported
 * from a pointer typedef but omits the protocol that supplies their defaults. */
static const Dcl *missing_reference_protocol(OneCx *cx, const DclImages *im, const Dcl *type) {
    SdkForeign f;
    if (type->kind != DCL_CLASS || !sdk_foreign(im->sdk, type->image_id, &f) || f.kind != SDK_FOREIGN_TYPEDEF) return NULL;
    const Dcl *proto = dcl_known(cx, DCL_K_CF_OBJECT);
    SdkConformance c;
    return proto && !sdk_find_conformance(im->sdk, type->image_id, proto->image_id, &c) ? proto : NULL;
}

bool dcl_image_protocols(OneCx *cx, const Dcl *type, DclVec *out) {
    DclImages *im = cx->module->images;
    SdkConformance c;
    if (!im || !im->sdk || !from_here(im, type)) return true;
    for (uint32_t i = 0, n = sdk_conformance_count(im->sdk, type->image_id); i < n; i++) {
        if (!sdk_conformance_at(im->sdk, type->image_id, i, &c) || c.is_unavailable) continue;
        if (is_shut(im, c.protocol) || is_shut(im, c.decl)) continue;
        const Dcl *proto = record(cx, im, c.protocol);
        if (!proto) return dcl_unknown(cx, type, "a protocol it conforms to cannot be read from the image");
        *ONE_PUSH(cx->arena, out) = proto;
    }
    const Dcl *added = missing_reference_protocol(cx, im, type);
    if (added) *ONE_PUSH(cx->arena, out) = added;
    bool bridges;
    if (!bridges_like_its_value(cx, type, &bridges)) return false;
    if (bridges) *ONE_PUSH(cx->arena, out) = dcl_known(cx, DCL_K_OBJC_BRIDGEABLE);
    return true;
}

bool dcl_image_conformance(OneCx *cx, const Dcl *type, const Dcl *proto, const Dcl **where, bool *implied,
                           bool *unavailable) {
    DclImages *im = cx->module->images;
    SdkConformance c;
    *where = NULL;
    *implied = *unavailable = false;
    if (!im || !im->sdk || !from_here(im, type) || !from_here(im, proto)) return true;
    if (!sdk_find_conformance(im->sdk, type->image_id, proto->image_id, &c) || is_shut(im, c.decl)) {
        bool bridges = false;
        if (dcl_is_known(cx, proto, DCL_K_OBJC_BRIDGEABLE) && !bridges_like_its_value(cx, type, &bridges)) return false;
        if (bridges || (type->kind == DCL_CLASS && dcl_is_known(cx, proto, DCL_K_CF_OBJECT) &&
                        missing_reference_protocol(cx, im, type) == proto)) *where = type;
        return true;
    }
    *where = record(cx, im, c.decl);
    *implied = c.is_implied;
    *unavailable = c.is_unavailable;
    return *where ? true : dcl_unknown(cx, type, "what states a conformance cannot be read from the image");
}
