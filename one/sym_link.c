/*
 * sym_link.c: who may see a symbol, and which object has to contain it.
 */
#include "sym_priv.h"

#include "sdk_image.h"

/* What the access of a declaration means for its symbol. */
typedef enum Seen { SEEN_FILE = 0, SEEN_MODULE, SEEN_EVERYWHERE } Seen;

static Seen least(Seen a, Seen b) { return a < b ? a : b; }

static bool has_either(const Dcl *d, const char *name) {
    return sym_has_attr(d, name) || (d->kind == DCL_ACCESSOR && sym_has_attr(d->parent, name));
}

/* Cases and requirements are as visible as what contains them. */
static bool follows_container(const Dcl *d) {
    const Dcl *s = sym_storage_of(d);
    return s->kind == DCL_CASE || s->kind == DCL_DEINIT || s->kind == DCL_ASSOC ||
           (s->parent && s->parent->kind == DCL_PROTOCOL);
}

/* `api`: only what other modules may name in their source, without what -enable-testing and `package` open. */
static Seen seen(OneCx *cx, const Dcl *d, bool api) {
    if (dcl_is_local(d) || d->access <= DCL_FILEPRIVATE) return SEEN_FILE;
    if (d->access >= DCL_PUBLIC || (d->access == DCL_PACKAGE && !api)) return SEEN_EVERYWHERE;
    bool opened = sym_exposes_member(d) || (d->kind == DCL_ACCESSOR && sym_exposes_member(d->parent));
    if (!api && cx->module->options->testable) opened = true;
    if (!opened && !follows_container(d)) return SEEN_MODULE;
    const Dcl *type = dcl_nominal(cx, d->kind == DCL_ACCESSOR ? d->parent : d);
    if (type == d) type = d->parent ? dcl_nominal(cx, d->parent) : NULL;
    return type ? seen(cx, type, api) : opened ? SEEN_EVERYWHERE : SEEN_MODULE;
}

/* A method with a slot is named by the vtables of subclasses, so it is as visible as they may be, `private` or not. */
static Seen seen_by_subclasses(OneCx *cx, TlFuncRef f) {
    const Dcl *d = f.decl, *s = sym_storage_of(d), *cls = s->parent;
    if (!cls || (cls->kind != DCL_CLASS && cls->kind != DCL_ACTOR) || (cls->flags | s->flags | d->flags) & DCL_F_FINAL) return SEEN_FILE;
    if (f.entry != (d->kind == DCL_INIT ? TL_ENTRY_ALLOC : TL_ENTRY_SELF)) return SEEN_FILE;
    if (d->kind == DCL_INIT && d->flags & DCL_F_CONVENIENCE && !(d->flags & DCL_F_REQUIRED)) return SEEN_FILE;
    /* A private message has no vtable slot. Its native implementation is
     * needed only by the thunk in this file. A private(set) property with a
     * visible getter still follows the visibility of its storage. */
    const uint32_t message = DCL_F_OBJC | DCL_F_DYNAMIC;
    if (s->access <= DCL_FILEPRIVATE && (s->flags & message) == message) return SEEN_FILE;
    Seen type = seen(cx, cls, false);
    /* nobody can inherit from an actor, yet it is treated like a class of the module */
    bool open = cls->kind == DCL_CLASS &&
                (cls->access == DCL_OPEN || (cx->module->options->testable && type == SEEN_EVERYWHERE));
    return type == SEEN_FILE ? SEEN_FILE : open ? SEEN_EVERYWHERE : SEEN_MODULE;
}

/* Other modules may compile the body for themselves, and with it everything that is declared inside. */
static bool body_is_shared(OneCx *cx, const Dcl *d) {
    static const char *const kAttrs[] = {"@inlinable", "@_alwaysEmitIntoClient", "@_transparent", "@backDeployed"};
    DclReach reach = dcl_reach(cx, d);
    if (reach == DCL_CLIENT || reach == DCL_INLINE_C || reach == DCL_BACK_DEPLOY) return true;
    for (size_t i = 0; i < sizeof(kAttrs) / sizeof(*kAttrs); i++)
        if (has_either(d, kAttrs[i])) return seen(cx, d, true) == SEEN_EVERYWHERE;
    return false;
}

/* The initial values of stored properties go into every init that other modules may compile. */
static bool values_are_shared(OneCx *cx, const Dcl *type) {
    return type && type->flags & DCL_F_FROZEN && seen(cx, type, true) == SEEN_EVERYWHERE;
}

/* A local declaration: the outermost thing around it decides. */
static bool inside_shared(OneCx *cx, const Dcl *d) {
    for (const Dcl *p = d->parent; p; p = p->parent) {
        if (p->kind == DCL_PARAM && p->parent && !dcl_is_local(p->parent))
            return seen(cx, p->parent, true) == SEEN_EVERYWHERE;       /* a default argument */
        if (p->kind == DCL_VAR && !dcl_is_local(p) && p->parent && p->parent->kind != DCL_MODULE &&
            !(p->flags & DCL_F_STATIC))
            return values_are_shared(cx, dcl_nominal(cx, p));
        if (!dcl_is_local(p) || !p->parent) return body_is_shared(cx, p);
    }
    return false;
}

static IrLinkage exported(Seen s) {
    return s == SEEN_EVERYWHERE ? IR_PUBLIC : s == SEEN_MODULE ? IR_HIDDEN : IR_PRIVATE;
}

/* ---- What another object defines ---- */

static uint32_t later(uint32_t a, uint32_t b) { return a > b ? a : b; }

/* What the declaration and everything around it say; of a member of an extension the extended type counts too. */
static uint32_t since_of_place(OneCx *cx, const Dcl *d) {
    uint32_t since = 0;
    for (; d; d = d->parent) {
        if (sym_has_attr(d, "@_weakLinked")) return SYM_MAY_BE_MISSING;
        since = later(since, dcl_introduced(cx, d));
        if (d->kind == DCL_EXTENSION) since = later(since, since_of_place(cx, dcl_nominal(cx, d)));
    }
    return since;
}

uint32_t sym_since(OneCx *cx, const Dcl *d) {
    if (!d) return 0;
    return dcl_is_weakly_imported(cx, d) ? SYM_MAY_BE_MISSING : since_of_place(cx, d);
}

uint32_t sym_conformance_since(OneCx *cx, const DclConf *conf) {
    return later(sym_since(cx, conf->where), later(sym_since(cx, conf->type), sym_since(cx, conf->proto)));
}

static bool is_new(OneCx *cx, const Dcl *d) { return sym_since(cx, d) > cx->module->options->min_os; }

static bool elsewhere(SymLink *out, bool weak) {
    out->linkage = weak ? IR_EXTERNAL_WEAK : IR_EXTERNAL;
    out->defined_here = false;
    out->weak_import = weak;
    return true;
}

static bool here(SymLink *out, IrLinkage linkage) {
    out->linkage = linkage;
    out->defined_here = true;
    out->weak_import = false;
    return true;
}

/* Another file of the module defines it with this linkage. One that is private or made on demand is of no use to us. */
static bool from_sibling(SymLink *out, IrLinkage linkage) {
    return linkage != IR_PRIVATE && linkage != IR_SHARED && elsewhere(out, false);
}

/* ---- Functions ---- */

/* The witness table that needs the thunk decides, not the method. */
static IrLinkage witness_linkage(OneCx *cx, const DclConf *conf) {
    bool everywhere = seen(cx, conf->type, false) == SEEN_EVERYWHERE && seen(cx, conf->proto, false) == SEEN_EVERYWHERE;
    return everywhere ? IR_SHARED : IR_PRIVATE;
}

static bool is_observer(const Dcl *d) {
    return d->kind == DCL_ACCESSOR && (d->acc == DCL_WILL_SET || d->acc == DCL_DID_SET);
}

static bool linkage_here(OneCx *cx, TlFuncRef f, IrLinkage *out) {
    const Dcl *d = f.decl;
    switch (f.entry) {
    case TL_ENTRY_SELF:
    case TL_ENTRY_ALLOC:
    case TL_ENTRY_INIT:
        if (dcl_is_local(d)) {
            *out = inside_shared(cx, d) ? IR_SHARED : IR_PRIVATE;
        } else if (has_either(d, "@_alwaysEmitIntoClient") && seen(cx, d, false) == SEEN_EVERYWHERE) {
            *out = IR_PUBLIC_NON_ABI;
        } else if (is_observer(d) && !sym_has_attr(d->parent, "@usableFromInline")) {
            *out = IR_PRIVATE;      /* only the setter calls it */
        } else if (d->kind == DCL_ACCESSOR && d->acc == DCL_INIT_ACC &&
                   !sym_has_attr(d->parent, "@usableFromInline") && !sym_has_attr(d, "@inlinable")) {
            const Seen own = seen(cx, d, false);
            *out = own == SEEN_FILE ? IR_PRIVATE : cx->module->options->testable ? IR_PUBLIC : IR_HIDDEN;
        } else {
            Seen own = seen(cx, d, false), slot = seen_by_subclasses(cx, f);
            *out = exported(own > slot ? own : slot);
            /* a setter that only its file may use is still seen by the module, as far as its storage is */
            if (*out == IR_PRIVATE && d->kind == DCL_ACCESSOR && d->acc == DCL_SET && seen(cx, d->parent, false) != SEEN_FILE)
                *out = IR_HIDDEN;
        }
        return true;
    case TL_ENTRY_DEALLOC:
    case TL_ENTRY_DESTROY:
    case TL_ENTRY_ISOLATED_DEALLOC:
    case TL_ENTRY_ADDRESSOR: *out = exported(seen(cx, d, false)); return true;
    case TL_ENTRY_DEFAULT_ARG:
        *out = seen(cx, d, true) == SEEN_EVERYWHERE ? IR_PUBLIC_NON_ABI : exported(seen(cx, d, false));
        return true;
    case TL_ENTRY_STORED_INIT: {
        const Dcl *type = dcl_nominal(cx, d);
        if (!type) return false;
        *out = values_are_shared(cx, type) ? IR_PUBLIC_NON_ABI : exported(seen(cx, type, false));
        return true;
    }
    case TL_ENTRY_OBJC:
        /* the one for the class itself is hidden even in a testable module */
        *out = d->kind == DCL_CLASS && seen(cx, d, true) > SEEN_FILE ? IR_HIDDEN : IR_PRIVATE;
        return true;
    case TL_ENTRY_GLOBAL_INIT:
    case TL_ENTRY_VTABLE_THUNK: *out = IR_PRIVATE; return true;
    case TL_ENTRY_WITNESS: *out = witness_linkage(cx, f.conf); return true;
    case TL_ENTRY_DISPATCH: *out = exported(seen(cx, d, false)); return true;
    case TL_ENTRY_CASE:
    case TL_ENTRY_CURRY:
    case TL_ENTRY_ASYNC_MAIN: break;        /* CASE and CURRY never get here */
    }
    return false;
}

/* The default argument of a function in a library: only if its source is known can we make it. */
static bool default_arg_of_library(OneCx *cx, TlFuncRef f, SymLink *out) {
    const DclParam *params;
    uint32_t count;
    const Dcl *s = sym_storage_of(f.decl);
    if (!dcl_params(cx, s, &params, &count) || f.index >= count) return false;
    if (params[f.index].def == DCL_DEF_GENERATOR) {
        /* what other modules may call, each of them has for itself: a library with evolution says so with DCL_DEF_CLIENT */
        if (dcl_built_here(f.decl) && seen(cx, f.decl, true) == SEEN_EVERYWHERE) return here(out, IR_SHARED);
        return elsewhere(out, is_new(cx, f.decl));
    }
    return params[f.index].def == DCL_DEF_CLIENT && here(out, IR_SHARED);
}

static bool link_of_library(OneCx *cx, TlFuncRef f, bool always_weak, SymLink *out) {
    switch (f.entry) {
    case TL_ENTRY_SELF:
    case TL_ENTRY_ALLOC:
    case TL_ENTRY_INIT:
    case TL_ENTRY_DEALLOC:
    case TL_ENTRY_DESTROY:
    case TL_ENTRY_ISOLATED_DEALLOC:
    case TL_ENTRY_ADDRESSOR:
    case TL_ENTRY_DISPATCH: return elsewhere(out, always_weak || is_new(cx, f.decl));
    case TL_ENTRY_DEFAULT_ARG: return default_arg_of_library(cx, f, out);
    case TL_ENTRY_STORED_INIT: {
        DclStorage storage;
        return dcl_storage(cx, f.decl, &storage) && storage.init && here(out, IR_SHARED);
    }
    default: return false;
    }
}

/* The declaration whose reach counts for `d`: a local one is where the function around it is, or the top-level code. */
static const Dcl *outermost(const Dcl *d) {
    while (dcl_is_local(d) && d->parent && d->parent->kind != DCL_MODULE) d = d->parent;
    return d;
}

bool sym_link(OneCx *cx, TlFuncRef f, SymLink *out) {
    IrLinkage linkage;
    if (!f.decl) return false;
    if (f.constant) return here(out, IR_PRIVATE);
    /* of an init it takes only the arguments: other compilers have none like it */
    if (f.entry == TL_ENTRY_CURRY && f.decl->kind == DCL_INIT) return here(out, IR_PRIVATE);
    /* made by whoever uses a case or method as a value */
    if (f.entry == TL_ENTRY_CASE || f.entry == TL_ENTRY_CURRY) return here(out, IR_SHARED);
    if (f.entry == TL_ENTRY_WITNESS) {
        /* the thunks belong to the conformance; those of C types are made on demand */
        if (!f.conf) return false;
        if (dcl_foreign(cx, f.conf->type) && f.conf->where == f.conf->type) return here(out, IR_SHARED);
        return dcl_reach(cx, f.conf->where) == DCL_HERE && here(out, witness_linkage(cx, f.conf));
    }
    const Dcl *around = outermost(f.decl);
    DclReach reach = dcl_home(cx, around);
    switch (reach) {
    case DCL_HERE: return linkage_here(cx, f, &linkage) && here(out, linkage);
    case DCL_SIBLING:
        if (f.entry == TL_ENTRY_VTABLE_THUNK) return here(out, IR_PRIVATE);      /* each file with a table that needs it has one */
        return linkage_here(cx, f, &linkage) && from_sibling(out, linkage);
    case DCL_CLIENT:
        if (f.entry == TL_ENTRY_DEALLOC && f.decl->kind == DCL_DEINIT) return here(out, IR_SHARED);
        /* fallthrough */
    case DCL_INLINE_C:
        return (f.entry <= TL_ENTRY_INIT || f.entry == TL_ENTRY_DEFAULT_ARG) && here(out, IR_SHARED);
    case DCL_BACK_DEPLOY:
        if (around != f.decl) return here(out, IR_SHARED);
        return link_of_library(cx, f, true, out);
    case DCL_EXTERNAL:
        if (around != f.decl) return (body_is_shared(cx, around) || inside_shared(cx, f.decl)) && here(out, IR_SHARED);
        return link_of_library(cx, f, false, out);
    case DCL_C:                         /* an init: a function that a header names so */
        return (f.entry == TL_ENTRY_SELF || (f.entry == TL_ENTRY_INIT && f.foreign)) && elsewhere(out, is_new(cx, f.decl));
    case DCL_OBJC:                      /* called by selector, but the functions behind a dynamic member are somewhere */
        if (f.entry == TL_ENTRY_DEFAULT_ARG && around->image && !dcl_foreign(cx, around))
            return default_arg_of_library(cx, f, out);
        return !around->image && around->file == cx->file && linkage_here(cx, f, &linkage) && here(out, linkage);
    case DCL_NOWHERE:
    case DCL_REACH_UNKNOWN: break;
    }
    return false;
}

/* ---- Data ---- */

static bool link_of_conformance(OneCx *cx, const DclConf *conf, SymLink *out) {
    if (dcl_foreign(cx, conf->type) && conf->where == conf->type) return here(out, IR_SHARED);
    IrLinkage linkage = exported(least(seen(cx, conf->type, false), seen(cx, conf->proto, false)));
    switch (dcl_reach(cx, conf->where)) {
    case DCL_HERE: return here(out, linkage);
    case DCL_SIBLING: return from_sibling(out, linkage);
    case DCL_EXTERNAL: return elsewhere(out, sym_conformance_since(cx, conf) > cx->module->options->min_os);
    default: return false;
    }
}

/* A C type has no home, so every object that needs its records makes them, and so it is with a class of Core Foundation. Of a
 * class that Objective-C defines this is the class object. */
static bool link_of_foreign(OneCx *cx, const Dcl *d, SymLink *out) {
    if (d->kind == DCL_CLASS && dcl_foreign(cx, d)->kind != SDK_FOREIGN_OBJC_CLASS) return here(out, IR_SHARED);
    if (d->kind == DCL_CLASS || d->kind == DCL_PROTOCOL || d->kind == DCL_VAR || d->kind == DCL_FUNC)
        return d->kind != DCL_PROTOCOL && elsewhere(out, is_new(cx, d));
    return dcl_is_type(d) && here(out, IR_SHARED);
}

bool sym_link_data(OneCx *cx, const Dcl *d, const DclConf *conf, SymLink *out) {
    if (conf) return link_of_conformance(cx, conf, out);
    if (!d) return false;
    if (dcl_foreign(cx, d)) return link_of_foreign(cx, d, out);
    const Dcl *around = outermost(d);
    IrLinkage linkage = exported(seen(cx, d, false));
    if (around != d && inside_shared(cx, d)) linkage = IR_SHARED;
    switch (dcl_home(cx, around)) {
    case DCL_HERE: return here(out, linkage);
    case DCL_SIBLING: return from_sibling(out, linkage);
    case DCL_EXTERNAL: return around == d && elsewhere(out, is_new(cx, d));
    /* Everybody who compiles the body of a function for himself writes the record of its opaque result too. */
    case DCL_CLIENT: return (around != d || dcl_opaque_count(cx, d)) && here(out, IR_SHARED);
    default: return false;
    }
}
