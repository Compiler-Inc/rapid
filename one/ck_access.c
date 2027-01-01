/* ck_access.c: who sees what. Uses of members that are hidden there, and declarations that show a type to code that may
 * not see it. */
#include "ck.h"
#include "dcl_image.h"
#include "dcl_in.h"
#include "desugar.h"

#include <stdio.h>
#include <string.h>

/* ---- Scopes ---- */

/* The code that sees something. `where`: for DCL_PRIVATE the type whose body and extensions in the same file see it. */
typedef struct Scope { DclAccess level; const Dcl *where; } Scope;

static const Dcl *type_of(const Dcl *d) {
    if (d->kind != DCL_EXTENSION) return dcl_is_type(d) || d->kind == DCL_PROTOCOL ? d : NULL;
    return dcl_rec(d)->body ? dcl_rec(d)->body->nominal : NULL;
}

/* Whether `d` is `type` or stands inside of it, in its body or in an extension. */
static bool is_inside(const Dcl *d, const Dcl *type) {
    for (; d; d = d->parent) {
        const Dcl *t = type_of(d);
        if (t == type) return true;
        if (t && t != d) d = t;             /* of an extension: go on around the type */
    }
    return false;
}

static Scope narrower(Scope a, Scope b) {
    if (a.level != b.level) return a.level < b.level ? a : b;
    if (a.level != DCL_PRIVATE) return a;
    return is_inside(b.where, a.where) ? b : a;
}

static bool in_module(const Dcl *d) { return d->file != UINT32_MAX && !dcl_from_image(d); }

/* What `d` itself says. Cases, deinits and requirements have what is around them. */
static Scope own_scope(const Dcl *d) {
    const Dcl *p = d->parent;
    if (!p || d->kind == DCL_CASE || d->kind == DCL_DEINIT || d->kind == DCL_EXTENSION || p->kind == DCL_PROTOCOL ||
        (d->kind == DCL_TYPEALIAS && (d->flags & DCL_F_IMPLICIT) && !d->ast))
        return (Scope){DCL_PUBLIC, NULL};
    const DclAccess formal = dcl_formal_access(d);
    const Dcl *type = type_of(p);
    if (formal == DCL_PRIVATE && type) return (Scope){DCL_PRIVATE, type};
    return (Scope){formal == DCL_PRIVATE ? DCL_FILEPRIVATE : formal == DCL_OPEN ? DCL_PUBLIC : formal, NULL};
}

static Scope scope_of(OneCx *cx, const Dcl *d);

static Scope where_scope(OneCx *cx, const Dcl *ext, const AstType *t) {
    Scope s = {DCL_PUBLIC, NULL};
    if (!t) return s;
    switch (t->kind) {
        case TYPE_NAMED: {
            const Dcl *d = dcl_type_written(cx, t, ext, dcl_rec(ext)->in, false);
            if (d && in_module(d) && !dcl_rec(d)->local) s = narrower(s, scope_of(cx, d));
            for (uint32_t i = 0; i < t->as.named.generic_arg_count; i++) s = narrower(s, where_scope(cx, ext, t->as.named.generic_args[i]));
            if (t->as.named.base) s = narrower(s, where_scope(cx, ext, t->as.named.base));
            return s;
        }
        case TYPE_OPTIONAL: case TYPE_IUO: case TYPE_ARRAY: case TYPE_OPAQUE: case TYPE_EXISTENTIAL: case TYPE_SUPPRESSED:
        case TYPE_PACK_EXPANSION: case TYPE_PACK_ELEMENT:
            return where_scope(cx, ext, t->as.unary.inner);
        case TYPE_DICT:
            return narrower(where_scope(cx, ext, t->as.dict.key), where_scope(cx, ext, t->as.dict.value));
        case TYPE_TUPLE:
            for (uint32_t i = 0; i < t->as.tuple.elem_count; i++) s = narrower(s, where_scope(cx, ext, t->as.tuple.elems[i].type));
            return s;
        case TYPE_COMPOSITION:
            for (uint32_t i = 0; i < t->as.comp.type_count; i++) s = narrower(s, where_scope(cx, ext, t->as.comp.types[i]));
            return s;
        case TYPE_ATTRIBUTED: return where_scope(cx, ext, t->as.attributed.inner);
        case TYPE_METATYPE: return where_scope(cx, ext, t->as.metatype.base);
        default: return s;
    }
}

/* With all that is around it. Declarations of other modules: what can be found of them can be shown. */
static Scope scope_of(OneCx *cx, const Dcl *d) {
    Scope s = {DCL_PUBLIC, NULL};
    for (; d && d->kind != DCL_MODULE && in_module(d); d = d->parent) {
        s = narrower(s, own_scope(d));
        const Dcl *type = type_of(d);
        if (d->kind == DCL_EXTENSION && type && in_module(type)) s = narrower(s, scope_of(cx, type));
        if (d->kind == DCL_EXTENSION && d->ast) {
            const AstWhereClause *wc = &d->ast->as.type_decl.where_clause;
            for (uint32_t i = 0; i < wc->req_count; i++) {
                s = narrower(s, where_scope(cx, d, wc->reqs[i].lhs));
                s = narrower(s, where_scope(cx, d, wc->reqs[i].rhs));
            }
        }
    }
    return s;
}

static bool reaches(Scope of_type, Scope of_decl) {
    if (of_type.level != of_decl.level) return of_type.level > of_decl.level;
    return of_type.level != DCL_PRIVATE || is_inside(of_decl.where, of_type.where);
}

const char *ck_access_name(DclAccess access) {
    static const char *const names[] = {"private", "fileprivate", "internal", "package", "public", "open"};
    return names[access];
}

static const char *a_name(DclAccess access) {
    static const char *const names[] = {"a private", "a fileprivate", "an internal", "a package", "a public", "a public"};
    return names[access];
}

/* ---- Uses ---- */

bool ck_sees(OneCx *cx, const Dcl *d, const Dcl *from, uint32_t file) {
    if (d->kind == DCL_ACCESSOR) d = d->parent;
    if (!d || !in_module(d) || dcl_rec(d)->local || d->kind == DCL_PARAM) return true;
    dcl_settle(cx);
    if (d->access > DCL_FILEPRIVATE) return true;
    if (d->file != file) return false;
    const Scope s = own_scope(d);
    return s.level != DCL_PRIVATE || is_inside(from, s.where);
}

static bool check_visible(OneCx *cx, const Dcl *d, const Dcl *from, uint32_t file, SrcLoc loc) {
    if (ck_sees(cx, d, from, file)) return true;
    if (d->kind == DCL_ACCESSOR) d = d->parent;
    const DclAccess level = dcl_formal_access(d) <= DCL_FILEPRIVATE ? dcl_formal_access(d) : d->access;
    const Dcl *type = d->kind == DCL_INIT ? dcl_nominal(cx, d) : NULL;
    if (type)
        return ck_error(cx, loc, "init_candidate_inaccessible", "'%.*s' initializer is inaccessible due to '%s' protection level",
                        (int)type->name.len, type->name.ptr, ck_access_name(level));
    return ck_error(cx, loc, "candidate_inaccessible", "'%.*s' is inaccessible due to '%s' protection level",
                    (int)d->name.len, d->name.ptr, ck_access_name(level));
}

/* Effective ABI visibility: `@usableFromInline`, `@inlinable`, `@_alwaysEmitIntoClient`, and `@_transparent`
 * make an internal declaration visible to inlinable bodies and public default arguments, bounded by its
 * enclosing declarations. Stored properties of `@frozen` structs are also ABI-exposed. */
static bool is_abi_usable_attr(AstAttrList attrs) {
    return dcl_has_attr(attrs, "@usableFromInline") || dcl_has_attr(attrs, "@inlinable") ||
           dcl_has_attr(attrs, "@_alwaysEmitIntoClient") || dcl_has_attr(attrs, "@_transparent");
}

static DclAccess own_usable(const Dcl *d) {
    const Dcl *p = d->parent;
    if (!p || d->kind == DCL_CASE || d->kind == DCL_DEINIT || d->kind == DCL_EXTENSION || p->kind == DCL_PROTOCOL || d->kind == DCL_ACCESSOR)
        return DCL_PUBLIC;
    const DclAccess formal = dcl_formal_access(d);
    if (formal >= DCL_PUBLIC) return DCL_PUBLIC;
    if (is_abi_usable_attr(dcl_attrs(d))) return DCL_PUBLIC;
    if (d->kind == DCL_VAR && p->kind == DCL_STRUCT) {
        const AstAttrList pa = dcl_attrs(p);
        if (dcl_has_attr(pa, "@frozen") || dcl_has_attr(pa, "@_fixed_layout")) return DCL_PUBLIC;
    }
    return formal;
}

static DclAccess usable_of(const Dcl *d) {
    DclAccess level = DCL_PUBLIC;
    for (; d && d->kind != DCL_MODULE && in_module(d); d = d->parent) {
        const DclAccess own = own_usable(d);
        if (own < level) level = own;
        const Dcl *type = type_of(d);
        if (d->kind == DCL_EXTENSION && type && in_module(type)) {
            const DclAccess of_type = usable_of(type);
            if (of_type < level) level = of_type;
        }
    }
    return level;
}

/* Required visibility of declarations referenced by `from`: unlike `usable_of`, `@inlinable`/`@_transparent`/
 * `@_alwaysEmitIntoClient` on `from` itself does not raise `from`'s required access level above its formal access
 * (unless `@usableFromInline` is also present). */
static DclAccess need_of(const Dcl *from) {
    const Dcl *self = from && from->kind == DCL_ACCESSOR && from->parent ? from->parent : from;
    DclAccess level = DCL_PUBLIC;
    for (const Dcl *c = from; c && c->kind != DCL_MODULE && in_module(c); c = c->parent) {
        DclAccess own;
        if (c == from || c == self) {
            const DclAccess f = dcl_formal_access(c);
            own = f >= DCL_PUBLIC ? DCL_PUBLIC : dcl_has_attr(dcl_attrs(c), "@usableFromInline") ? DCL_PUBLIC : f;
        } else {
            own = own_usable(c);
        }
        if (own < level) level = own;
        const Dcl *type = type_of(c);
        if (c->kind == DCL_EXTENSION && type && in_module(type)) {
            const DclAccess of_type = usable_of(type);
            if (of_type < level) level = of_type;
        }
    }
    return level;
}

static bool has_fragile_body_attr(AstAttrList attrs) {
    return dcl_has_attr(attrs, "@inlinable") || dcl_has_attr(attrs, "@_alwaysEmitIntoClient");
}

static bool is_inlinable_decl(const Dcl *d) {
    if (!d || !in_module(d)) return false;
    const AstAttrList a = dcl_attrs(d);
    if (has_fragile_body_attr(a) || dcl_has_attr(a, "@_transparent"))
        return true;
    if (d->kind == DCL_ACCESSOR && d->parent) return is_inlinable_decl(d->parent);
    return false;
}

static bool is_transparent_only(const Dcl *d) {
    if (!d || !in_module(d)) return false;
    const AstAttrList a = dcl_attrs(d);
    if (has_fragile_body_attr(a)) return false;
    if (dcl_has_attr(a, "@_transparent")) return true;
    if (d->kind == DCL_ACCESSOR && d->parent) return is_transparent_only(d->parent);
    return false;
}

/* Required visibility for an `@inlinable` or `@_alwaysEmitIntoClient` body: determined by the
 * effective ABI visibility of the enclosing declaration (so `package`/`internal` types are not
 * resilience-checked, while `package`/`internal` members of `public`/`@usableFromInline` types
 * and top-level declarations are). A transparent body alone follows its declaration's visibility. */
static DclAccess body_need_of(const Dcl *from) {
    if (!is_inlinable_decl(from)) return DCL_PRIVATE;
    if (is_transparent_only(from)) return need_of(from);
    const Dcl *self = from->kind == DCL_ACCESSOR && from->parent ? from->parent : from;
    return self->parent ? usable_of(self->parent) : DCL_PUBLIC;
}

typedef struct LocHit { uint32_t offset; bool found; } LocHit;

static DsWalk hit_expr(void *ctx, AstExpr **slot, const DsScope *scope) {
    LocHit *h = ctx;
    const AstExpr *e = *slot;
    (void)scope;
    if (e->loc.offset == h->offset || (e->kind == EXPR_MEMBER && e->as.member.member.loc.offset == h->offset)) {
        h->found = true;
        return DS_STOP;
    }
    return DS_GO;
}

static DsWalk hit_type(void *ctx, AstType **slot, const DsScope *scope) {
    LocHit *h = ctx;
    const AstType *t = *slot;
    (void)scope;
    if (t->loc.offset == h->offset || (t->kind == TYPE_NAMED && t->as.named.name.loc.offset == h->offset)) {
        h->found = true;
        return DS_STOP;
    }
    return DS_GO;
}

static bool in_default_arg(const Dcl *from, SrcLoc loc) {
    if (!loc.line || !from || !from->ast) return false;
    if (from->kind != DCL_FUNC && from->kind != DCL_INIT && from->kind != DCL_SUBSCRIPT) return false;
    const AstParam *params = from->ast->as.func_decl.params;
    const uint32_t n = from->ast->as.func_decl.param_count;
    for (uint32_t i = 0; i < n; i++) {
        if (!params[i].default_val) continue;
        LocHit h = {.offset = loc.offset};
        const DsVisitor v = {.ctx = &h, .expr = hit_expr, .type = hit_type};
        AstExpr *e = params[i].default_val;
        (void)ds_walk_expr(&v, &e, NULL);
        if (h.found) return true;
    }
    return false;
}

static bool check_import(OneCx *cx, const Dcl *d, const DclFile *file, SrcLoc loc) {
    const DclImport *imp = dcl_implementation_import(d, file);
    if (!imp) return true;
    const DclMod *to = dcl_rec(d)->mod;
    SdkImage *sdk = to && to->ops && to->dcl && to->dcl->image_id ? dcl_sdk_image(cx) : NULL;
    if (sdk) {
        const SdkModuleId target = to->dcl->image_id;
        for (uint32_t i = 0; i < file->imports.count; i++) {
            const DclImport *other = &file->imports.items[i];
            if (other->implementation_only || !other->mod || !other->mod->ops || !other->mod->dcl || !other->mod->dcl->image_id)
                continue;
            const SdkIds reach = sdk_module_reach(sdk, other->mod->dcl->image_id);
            for (uint32_t k = 0; k < reach.count; k++)
                if (reach.ids[k] == target) return true;
        }
    }
    return ck_error(cx, loc, "implementation_only_type", "cannot expose '%.*s' from implementation-only import '%.*s'",
                    (int)d->name.len, d->name.ptr, (int)imp->module.len, imp->module.ptr);
}

bool ck_use(OneCx *cx, const Dcl *d, const Dcl *from, uint32_t file, SrcLoc loc) {
    if (!check_visible(cx, d, from, file, loc)) return false;
    if (d && from && !in_module(d) && in_module(from)) {
        const DclFile *here = dcl_rec(from)->in;
        if (here && here->has_implementation_only && (body_need_of(from) >= DCL_PUBLIC ||
            (need_of(from) >= DCL_PUBLIC && in_default_arg(from, loc))) && !check_import(cx, d, here, loc)) return false;
    }
    const Dcl *orig = d;
    if (d->kind == DCL_ACCESSOR) d = d->parent;
    if (!d || !from || !in_module(d) || dcl_rec(d)->local || d->kind == DCL_PARAM || (d->flags & DCL_F_IMPLICIT)) return true;
    if (d->file != file && dcl_formal_access(d) <= DCL_FILEPRIVATE) return true;
    const bool in_def = in_default_arg(from, loc);
    const DclAccess need = in_def ? need_of(from) : body_need_of(from);
    if (need < DCL_PUBLIC) return true;
    DclAccess have = usable_of(d);
    if (orig->kind == DCL_ACCESSOR && is_abi_usable_attr(dcl_attrs(orig))) {
        have = d->parent ? usable_of(d->parent) : DCL_PUBLIC;
    } else if (have < need && (d->kind == DCL_SUBSCRIPT || d->kind == DCL_VAR)) {
        const Dcl *get = dcl_accessor(cx, d, DCL_GET);
        const Dcl *rd = dcl_accessor(cx, d, DCL_READ);
        if ((get && is_abi_usable_attr(dcl_attrs(get))) || (rd && is_abi_usable_attr(dcl_attrs(rd))))
            have = d->parent ? usable_of(d->parent) : DCL_PUBLIC;
    }
    if (have >= need) return true;
    return ck_error(cx, loc, "resilience_decl_unavailable", "'%.*s' is %s and cannot be referenced from %s",
                    (int)d->name.len, d->name.ptr, ck_access_name(have),
                    in_def ? "a default argument value" : "an '@inlinable' function");
}

/* ---- Ambiguous protocol typealiases ---- */

static bool add_protocol_once(OneCx *cx, DclVec *vec, const Dcl *p) {
    for (uint32_t i = 0; i < vec->count; i++)
        if (vec->items[i] == p) return false;
    *ONE_PUSH(cx->scratch, vec) = p;
    return true;
}

static bool collect_protocols(OneCx *cx, const Dcl *owner, DclVec *all) {
    DclVec start = {0};
    if (owner->kind == DCL_PROTOCOL) {
        add_protocol_once(cx, &start, owner);
    } else {
        for (const Dcl *c = owner; c;) {
            const DclVec *stated = dcl_stated_protocols(cx, c);
            for (uint32_t i = 0; i < stated->count; i++) add_protocol_once(cx, &start, stated->items[i]);
            const DclVec *protos;
            const Ty *super = NULL;
            if (!dcl_heritage(cx, c, &protos, &super) || !super) break;
            const Dcl *next = ty_decl(super);
            if (!next || next == owner || next == c) break;
            c = next;
        }
    }
    return start.count > 0 && dcl_protocol_closure(cx, &start, all);
}

static bool alias_is_conditional(const Dcl *alias) {
    return alias->parent && alias->parent->kind == DCL_EXTENSION && alias->parent->ast &&
           alias->parent->ast->as.type_decl.where_clause.req_count > 0;
}

static void check_ambiguous_protocol_alias(OneCx *cx, const AstType *t, const Dcl *d, const Dcl *at, bool heritage) {
    if (!d || d->kind != DCL_TYPEALIAS || alias_is_conditional(d)) return;
    const Dcl *proto = d->parent ? type_of(d->parent) : NULL;
    if (!proto || proto->kind != DCL_PROTOCOL) return;
    const Ty *td = dcl_type(cx, d);
    if (!ty_known(td) || (td->flags & (TY_HAS_PARAM | TY_HAS_ASSOC))) return;
    const StrView name = t->as.named.name.name;
    const Dcl *owner = NULL;
    DclVec all = {0};
    if (t->as.named.base) {
        const AstType *base = dcl_plain_type(t->as.named.base);
        const Dcl *b = base && base->kind == TYPE_NAMED ? dcl_type_written(cx, base, at, dcl_rec(at)->in, heritage) : NULL;
        if (!b || (!dcl_is_type(b) && b->kind != DCL_PROTOCOL)) return;
        owner = b;
        if (!collect_protocols(cx, owner, &all)) return;
    } else {
        for (const Dcl *c = at; c && c->kind != DCL_MODULE; c = c->parent) {
            if (heritage && c == at) continue;
            const Dcl *n = type_of(c);
            if (!n) continue;
            all.count = 0;
            if (!collect_protocols(cx, n, &all)) continue;
            bool has_proto = false;
            for (uint32_t i = 0; i < all.count; i++) has_proto |= all.items[i] == proto;
            if (has_proto) { owner = n; break; }
        }
        if (!owner) return;
    }
    /* An associatedtype in any inherited protocol takes precedence over protocol typealiases. */
    for (uint32_t i = 0; i < all.count; i++) {
        DclList found;
        if (!dcl_lookup(cx, all.items[i], name, &found)) return;
        for (uint32_t k = 0; k < found.count; k++)
            if (found.items[k]->kind == DCL_ASSOC) return;
    }
    const DclFile *file = dcl_rec(at)->in;
    for (uint32_t i = 0; i < all.count; i++) {
        DclList found;
        if (!dcl_lookup(cx, all.items[i], name, &found)) continue;
        for (uint32_t k = 0; k < found.count; k++) {
            const Dcl *other = found.items[k];
            if (other == d || other->kind != DCL_TYPEALIAS || alias_is_conditional(other) || !dcl_visible(other, file)) continue;
            const Ty *to = dcl_type(cx, other);
            if (!ty_known(to) || (to->flags & (TY_HAS_PARAM | TY_HAS_ASSOC))) continue;
            if (to != td) {
                if (t->as.named.base)
                    (void)ck_error(cx, t->as.named.name.loc, "ambiguous_member_type", "ambiguous type name '%.*s' in '%.*s'",
                                   (int)name.len, name.ptr, (int)owner->name.len, owner->name.ptr);
                else
                    (void)ck_error(cx, t->as.named.name.loc, "ambiguous_type_base", "'%.*s' is ambiguous for type lookup in this context",
                                   (int)name.len, name.ptr);
                return;
            }
        }
    }
}

/* ---- What a declaration shows ---- */

/* The least seen type among those that are looked at. `found`: one that code which sees the declaration does not see. */
typedef struct Shown {
    OneCx *cx;
    const Dcl *at;                  /* names are looked up from here */
    bool heritage;                  /* in an inheritance clause */
    bool layout;                    /* the representation cannot contain a hidden local type */
    const DclFile *imports;         /* check types exposed across an implementation-only boundary */
    Scope decl, least;
    bool found;
} Shown;

static void show(Shown *s, Scope type) {
    if (reaches(type, s->decl)) return;
    s->least = s->found ? narrower(s->least, type) : type;
    s->found = true;
}

static void check_boundary(Shown *s, const Dcl *d, SrcLoc loc) {
    if (s->imports) (void)check_import(s->cx, d, s->imports, loc);
    if (!s->layout || !d || !in_module(d)) return;
    for (const Dcl *p = d; p && p->kind != DCL_MODULE; p = p->parent) {
        if (dcl_has_attr(dcl_attrs(p), "@_implementationOnly")) {
            (void)ck_error(s->cx, loc, "implementation_only_type", "cannot expose implementation-only type '%.*s'",
                           (int)p->name.len, p->name.ptr);
            return;
        }
    }
}

static void look_at_ty(Shown *s, const Ty *t);

static void look(Shown *s, const AstType *t) {
    if (!t) return;
    switch (t->kind) {
        case TYPE_NAMED: {
            const Dcl *d = dcl_type_written(s->cx, t, s->at, dcl_rec(s->at)->in, s->heritage);
            if (d && in_module(d) && !dcl_rec(d)->local && check_visible(s->cx, d, s->at, s->at->file, t->as.named.name.loc)) show(s, scope_of(s->cx, d));
            if (d) {
                if (s->imports || s->layout) {
                    check_boundary(s, d, t->as.named.name.loc);
                    if (d->kind == DCL_TYPEALIAS && in_module(d) && d != s->at) {
                        Shown alias = *s;
                        look_at_ty(&alias, dcl_type(s->cx, d));
                    }
                }
                (void)ck_check_available(s->cx, d, s->at, t->as.named.name.loc);
                check_ambiguous_protocol_alias(s->cx, t, d, s->at, s->heritage);
            }
            for (uint32_t i = 0; i < t->as.named.generic_arg_count; i++) look(s, t->as.named.generic_args[i]);
            if (t->as.named.base) look(s, t->as.named.base);
            return;
        }
        case TYPE_OPTIONAL: case TYPE_IUO: case TYPE_ARRAY: case TYPE_OPAQUE: case TYPE_EXISTENTIAL: case TYPE_SUPPRESSED:
        case TYPE_PACK_EXPANSION: case TYPE_PACK_ELEMENT:
            look(s, t->as.unary.inner);
            return;
        case TYPE_DICT:
            look(s, t->as.dict.key);
            look(s, t->as.dict.value);
            return;
        case TYPE_INLINE_ARRAY: look(s, t->as.inline_array.elem_type); return;
        case TYPE_TUPLE:
            for (uint32_t i = 0; i < t->as.tuple.elem_count; i++) look(s, t->as.tuple.elems[i].type);
            return;
        case TYPE_FUNC:
            for (uint32_t i = 0; i < t->as.func.param_count; i++) look(s, t->as.func.params[i]);
            look(s, t->as.func.throws_type);
            look(s, t->as.func.ret_type);
            return;
        case TYPE_COMPOSITION:
            for (uint32_t i = 0; i < t->as.comp.type_count; i++) look(s, t->as.comp.types[i]);
            return;
        case TYPE_ATTRIBUTED: look(s, t->as.attributed.inner); return;
        case TYPE_METATYPE: look(s, t->as.metatype.base); return;
        default: return;
    }
}

static void look_at_ty(Shown *s, const Ty *t) {
    if (!ty_known(t)) return;
    switch (t->kind) {
        case TY_NOMINAL:
            if (s->imports || s->layout) check_boundary(s, t->as.nominal.decl, ck_loc(s->cx, s->at));
            if (in_module(t->as.nominal.decl) && !dcl_rec(t->as.nominal.decl)->local) show(s, scope_of(s->cx, t->as.nominal.decl));
            for (uint32_t i = 0; i < t->as.nominal.arg_count; i++) look_at_ty(s, t->as.nominal.args[i]);
            return;
        case TY_TUPLE:
            for (uint32_t i = 0; i < t->as.tuple.count; i++) look_at_ty(s, t->as.tuple.elems[i].type);
            return;
        case TY_FUNC:
            for (uint32_t i = 0; i < t->as.func.param_count; i++) look_at_ty(s, t->as.func.params[i].type);
            look_at_ty(s, t->as.func.result);
            return;
        case TY_METATYPE: case TY_EXIST_META: look_at_ty(s, t->as.inner); return;
        case TY_EXIST:
            for (uint32_t i = 0; i < t->as.exist.proto_count; i++) {
                if (s->imports || s->layout) check_boundary(s, t->as.exist.protos[i], ck_loc(s->cx, s->at));
                if (in_module(t->as.exist.protos[i])) show(s, scope_of(s->cx, t->as.exist.protos[i]));
            }
            return;
        default: return;
    }
}

static void look_at_where(Shown *s, const AstWhereClause *w) {
    for (uint32_t i = 0; i < w->req_count; i++) {
        look(s, w->reqs[i].lhs);
        look(s, w->reqs[i].rhs);
    }
}

/* "must be declared private" if nobody wrote how much it shows, "cannot be declared public" if somebody did. */
static const char *advice(const Dcl *d, const Shown *s) {
    const bool written = (dcl_mods(d) & (MOD_PUBLIC | MOD_OPEN | MOD_PACKAGE | MOD_INTERNAL | MOD_FILEPRIVATE | MOD_PRIVATE)) != 0;
    const DclAccess level = s->decl.level;
    if (written) return one_printf(s->cx->arena, "cannot be declared %s", level == DCL_PRIVATE ? "in this context" : ck_access_name(level));
    return one_printf(s->cx->arena, "must be declared %s", s->least.level == DCL_PRIVATE ? "private" : s->least.level == DCL_FILEPRIVATE
                      ? d->parent && d->parent->kind == DCL_MODULE ? "private or fileprivate" : "fileprivate" : ck_access_name(s->least.level));
}

static const char *word_of(const Dcl *d) {
    switch (d->kind) {
        case DCL_FUNC: return d->parent && d->parent->kind == DCL_MODULE ? "function" : "method";
        case DCL_INIT: return "initializer";
        case DCL_SUBSCRIPT: return "subscript";
        case DCL_STRUCT: return "struct";
        case DCL_CLASS: return "class";
        case DCL_ENUM: return "enum";
        case DCL_ACTOR: return "actor";
        case DCL_TYPEALIAS: return "type alias";
        default: return "declaration";
    }
}

static void check_generics(Shown s, const Dcl *d, const AstGenericClause *g, const AstWhereClause *w) {
    for (uint32_t i = 0; i < g->param_count; i++) look(&s, g->params[i].constraint);
    const bool in_params = s.found;
    look_at_where(&s, &g->where);
    look_at_where(&s, w);
    if (s.found)
        (void)ck_error(s.cx, ck_loc(s.cx, d), "generic_param_access", "%s %s because its generic %s uses %s type", word_of(d), advice(d, &s),
                       in_params ? "parameter" : "requirement", a_name(s.least.level));
}

/* `some P` of a parameter is a generic parameter without a name. */
static void look_for_some(Shown *s, const AstType *t) {
    if (!t) return;
    switch (t->kind) {
        case TYPE_OPAQUE: look(s, t->as.unary.inner); return;
        case TYPE_OPTIONAL: case TYPE_IUO: case TYPE_ARRAY: look_for_some(s, t->as.unary.inner); return;
        case TYPE_DICT:
            look_for_some(s, t->as.dict.key);
            look_for_some(s, t->as.dict.value);
            return;
        case TYPE_TUPLE:
            for (uint32_t i = 0; i < t->as.tuple.elem_count; i++) look_for_some(s, t->as.tuple.elems[i].type);
            return;
        case TYPE_ATTRIBUTED: look_for_some(s, t->as.attributed.inner); return;
        case TYPE_NAMED:
            for (uint32_t i = 0; i < t->as.named.generic_arg_count; i++) look_for_some(s, t->as.named.generic_args[i]);
            return;
        default: return;
    }
}

typedef struct BodyAvail { OneCx *cx; const Dcl *at; } BodyAvail;

static DsWalk body_avail_type(void *ctx, AstType **slot, const DsScope *scope) {
    const BodyAvail *ba = ctx;
    const AstType *t = *slot;
    (void)scope;
    if (t->kind == TYPE_NAMED) {
        const Dcl *d = dcl_type_written(ba->cx, t, ba->at, dcl_rec(ba->at)->in, false);
        if (d) {
            const DclFile *file = dcl_rec(ba->at)->in;
            if (file && file->has_implementation_only && body_need_of(ba->at) >= DCL_PUBLIC)
                (void)check_import(ba->cx, d, file, t->as.named.name.loc);
            (void)ck_check_available(ba->cx, d, ba->at, t->as.named.name.loc);
        }
    }
    return DS_GO;
}

static DsWalk body_avail_decl(void *ctx, AstDecl **slot, const DsScope *scope) {
    (void)ctx, (void)scope;
    const AstDecl *d = *slot;
    if (d->kind == DECL_STRUCT || d->kind == DECL_CLASS || d->kind == DECL_ENUM || d->kind == DECL_ACTOR || d->kind == DECL_PROTOCOL)
        return DS_SKIP;
    return DS_GO;
}

static void check_body_type_avail(OneCx *cx, const Dcl *from, AstStmt *const *body, uint32_t count) {
    if (!body || !count) return;
    BodyAvail ba = {cx, from};
    const DsVisitor v = {.ctx = &ba, .decl = body_avail_decl, .type = body_avail_type};
    for (uint32_t i = 0; i < count; i++) {
        AstStmt *s = body[i];
        if (s) (void)ds_walk_stmt(&v, &s, NULL);
    }
}

static void check_callable(Shown s, const Dcl *d) {
    const AstDecl *a = d->ast;
    check_generics(s, d, &a->as.func_decl.generics, &a->as.func_decl.where_clause);
    Shown some = s;
    for (uint32_t i = 0; i < a->as.func_decl.param_count; i++) look_for_some(&some, a->as.func_decl.params[i].type);
    if (some.found)
        (void)ck_error(s.cx, ck_loc(s.cx, d), "generic_param_access", "%s %s because its generic parameter uses %s type", word_of(d), advice(d, &some),
                       a_name(some.least.level));
    const char *part = NULL;
    for (uint32_t i = 0; i < a->as.func_decl.param_count; i++) look(&s, a->as.func_decl.params[i].type);
    if (s.found) part = d->kind == DCL_SUBSCRIPT ? "index" : "parameter";
    look(&s, a->as.func_decl.throws_type);
    if (s.found && !part) part = "thrown error";
    look(&s, a->as.func_decl.ret_type);
    if (s.found && !part) part = d->kind == DCL_SUBSCRIPT ? "element type" : "result";
    check_body_type_avail(s.cx, d, a->as.func_decl.body, a->as.func_decl.body_count);
    for (uint32_t i = 0; i < a->as.func_decl.accessor_count; i++)
        check_body_type_avail(s.cx, d, a->as.func_decl.accessors[i].body, a->as.func_decl.accessors[i].body_count);
    if (!s.found) return;
    (void)ck_error(s.cx, ck_loc(s.cx, d), d->kind == DCL_SUBSCRIPT ? "subscript_type_access" : "function_type_access",
                   "%s %s because its %s uses %s type", word_of(d), advice(d, &s), part, a_name(s.least.level));
}

static void check_variable(Shown s, const Dcl *d) {
    uint32_t binding = 0;
    const AstPattern *pattern = NULL;
    (void)dcl_name_at(d->ast, d->sub, &binding, &pattern);
    const AstPatternBinding *b = &d->ast->as.var_decl.bindings[binding];
    const char *word = d->parent->kind != DCL_MODULE ? "property" : d->flags & DCL_F_LET ? "constant" : "variable";
    if (b->type) look(&s, b->type);
    else look_at_ty(&s, dcl_type(s.cx, d));
    const Dcl *of = b->type ? NULL : ty_decl(dcl_type(s.cx, d));
    if (!s.found || (of && !ck_sees(s.cx, of, d, d->file))) return;           /* the expression that names it has the error */
    (void)ck_error(s.cx, ck_loc(s.cx, d), b->type ? "pattern_type_access" : "pattern_type_access_inferred", "%s %s because its type uses %s type",
                   word, advice(d, &s), a_name(s.least.level));
}

static void check_type(Shown s, const Dcl *d) {
    const AstDecl *a = d->ast;
    if (d->kind != DCL_PROTOCOL) check_generics(s, d, &a->as.type_decl.generics, &a->as.type_decl.where_clause);
    s.heritage = true;
    if (d->kind == DCL_PROTOCOL) {
        for (uint32_t i = 0; i < a->as.type_decl.inherit_count; i++) look(&s, a->as.type_decl.inherits[i]);
        const bool refines = s.found;
        s.heritage = false;
        look_at_where(&s, &a->as.type_decl.where_clause);
        if (!s.found) return;
        const bool written = (dcl_mods(d) & (MOD_PUBLIC | MOD_PACKAGE | MOD_INTERNAL | MOD_FILEPRIVATE | MOD_PRIVATE)) != 0;
        if (written)
            (void)ck_error(s.cx, ck_loc(s.cx, d), "protocol_access", "%s %s %s protocol", ck_access_name(s.decl.level),
                           refines ? "protocol cannot refine" : "protocol's 'where' clause cannot use", a_name(s.least.level));
        else
            (void)ck_error(s.cx, ck_loc(s.cx, d), "protocol_access", "protocol %s because %s %s protocol", advice(d, &s),
                           refines ? "it refines" : "its 'where' clause uses", a_name(s.least.level));
        return;
    }
    if ((d->kind != DCL_CLASS && d->kind != DCL_ENUM) || !a->as.type_decl.inherit_count) return;
    const AstType *first = a->as.type_decl.inherits[0];
    const Dcl *super = dcl_type_written(s.cx, first, d, dcl_rec(d)->in, true);
    if (!super || super->kind == DCL_PROTOCOL || (super->kind == DCL_TYPEALIAS && dcl_nominal_named(s.cx, first, d, dcl_rec(d)->in) == NULL)) return;
    const Dcl *real = super->kind == DCL_TYPEALIAS ? dcl_nominal_named(s.cx, first, d, dcl_rec(d)->in) : super;
    if (real->kind == DCL_PROTOCOL) return;
    look(&s, first);
    if (!s.found) return;
    if (d->kind == DCL_ENUM)
        (void)ck_error(s.cx, ck_loc(s.cx, d), "enum_raw_type_access", "enum %s because its raw type uses %s type", advice(d, &s), a_name(s.least.level));
    else if (!reaches(scope_of(s.cx, super), s.decl))
        (void)ck_error(s.cx, ck_loc(s.cx, d), "class_super_access", "class %s because its superclass is %s", advice(d, &s), ck_access_name(s.least.level));
    else
        (void)ck_error(s.cx, ck_loc(s.cx, d), "class_super_access", "class %s because its superclass uses %s type as a generic parameter",
                       advice(d, &s), a_name(s.least.level));
}

/* `private public(set) var`, and `public extension` of what fewer can see. */
static void check_own_words(OneCx *cx, const Dcl *d) {
    const uint64_t mods = dcl_mods(d);
    if (d->kind == DCL_EXTENSION) {
        const Dcl *type = type_of(d);
        const DclAccess says = mods & MOD_PUBLIC ? DCL_PUBLIC : mods & MOD_PACKAGE ? DCL_PACKAGE : mods & MOD_INTERNAL ? DCL_INTERNAL : DCL_FILEPRIVATE;
        const DclAccess has = type && in_module(type) ? scope_of(cx, type).level : DCL_PUBLIC;
        if (has < says)
            (void)ck_error(cx, ck_loc(cx, d), "access_control_extension_more", "extension of %s %s cannot be declared %s", ck_access_name(has), word_of(type),
                           ck_access_name(says));
        return;
    }
    if (d->kind != DCL_VAR && d->kind != DCL_SUBSCRIPT) return;
    const DclAccess set = mods & MOD_OPEN_SET ? DCL_OPEN : mods & MOD_PUBLIC_SET ? DCL_PUBLIC : mods & MOD_PACKAGE_SET ? DCL_PACKAGE : mods & MOD_INTERNAL_SET ? DCL_INTERNAL
                        : mods & MOD_FILEPRIV_SET ? DCL_FILEPRIVATE : DCL_PRIVATE;
    const DclAccess get = dcl_formal_access(d);
    if (set > get)
        (void)ck_error(cx, ck_loc(cx, d), "access_control_setter_more", "%s %s cannot have %s setter", ck_access_name(get),
                       d->kind == DCL_SUBSCRIPT ? "subscript" : d->parent->kind == DCL_MODULE ? "variable" : "property", set == DCL_OPEN ? "an open" : a_name(set));
}

/* A field of a value type participates in its layout even when private.
 * Computed and static properties do not affect the layout. */
static bool exposes_layout(OneCx *cx, const Dcl *d) {
    const Dcl *owner = d->parent;
    if (d->kind == DCL_VAR && owner->kind == DCL_STRUCT && !(d->flags & DCL_F_STATIC)) {
        DclStorage storage;
        return !dcl_has_attr(dcl_attrs(owner), "@_implementationOnly") &&
               ((d->flags & DCL_F_LAZY) || (dcl_storage(cx, d, &storage) && storage.stored));
    }
    if (d->kind == DCL_CASE) return !dcl_has_attr(dcl_attrs(owner), "@_implementationOnly");
    return (dcl_is_type(d) || d->kind == DCL_PROTOCOL) && !dcl_has_attr(dcl_attrs(d), "@_implementationOnly");
}

static void check_implementation(Shown *s, const DclFile *file) {
    OneCx *cx = s->cx;
    const Dcl *d = s->at;
    if ((dcl_is_type(d) || d->kind == DCL_PROTOCOL) && s->decl.level >= DCL_PACKAGE && dcl_has_attr(dcl_attrs(d), "@_implementationOnly"))
        (void)ck_error(cx, ck_loc(cx, d), "implementation_only_visibility", "'@_implementationOnly' may not be used on %s declarations",
                       ck_access_name(s->decl.level));
    const bool layout = exposes_layout(cx, d);
    const bool fixed = layout && !cx->options->evolution;
    s->layout = file->mod->has_implementation_type && fixed;
    if (file->has_implementation_only && (need_of(d) >= DCL_PUBLIC || body_need_of(d) >= DCL_PUBLIC ||
        (layout && d->kind == DCL_VAR && usable_of(d) >= DCL_PUBLIC) ||
        (fixed && one_feature(cx->options, "CheckImplementationOnly"))))
        s->imports = file;
    if (s->imports || s->layout) {
        if (d->parent->kind == DCL_EXTENSION) {
            const Dcl *ext = d->parent;
            check_boundary(s, type_of(ext), ck_loc(cx, ext));
            if (ext->ast) {
                Shown clause = *s;
                clause.at = ext;
                look_at_where(&clause, &ext->ast->as.type_decl.where_clause);
            }
        }
        if (dcl_is_type(d)) {
            for (uint32_t i = 0; i < d->ast->as.type_decl.inherit_count; ++i) {
                const AstType *t = d->ast->as.type_decl.inherits[i];
                const Dcl *base = dcl_type_written(cx, t, d, file, true);
                if (base && base->kind == DCL_PROTOCOL) check_boundary(s, base, t->loc);
            }
        }
    }
}

void ck_check_access(OneCx *cx, const Dcl *d) {
    Shown s = {.cx = cx, .at = d, .decl = scope_of(cx, d)};
    const DclFile *file = dcl_rec(d)->in;
    if (file && (file->has_implementation_only || file->mod->has_implementation_type)) check_implementation(&s, file);
    check_own_words(cx, d);
    switch (d->kind) {
        case DCL_FUNC: case DCL_INIT: case DCL_SUBSCRIPT: check_callable(s, d); return;
        case DCL_VAR: check_variable(s, d); return;
        case DCL_STRUCT: case DCL_ENUM: case DCL_CLASS: case DCL_ACTOR: case DCL_PROTOCOL: check_type(s, d); return;
        case DCL_TYPEALIAS:
            check_generics(s, d, &d->ast->as.alias_decl.generics, &d->ast->as.alias_decl.where_clause);
            look(&s, d->ast->as.alias_decl.aliased_type);
            if (s.found)
                (void)ck_error(cx, ck_loc(cx, d), "type_alias_underlying_type_access", "type alias %s because its underlying type uses %s type",
                               advice(d, &s), a_name(s.least.level));
            return;
        case DCL_ASSOC:
            for (uint32_t i = 0; i < d->ast->as.alias_decl.inherit_count; i++) look(&s, d->ast->as.alias_decl.inherits[i]);
            const bool requires = s.found;
            look(&s, d->ast->as.alias_decl.aliased_type);
            const bool by_default = s.found && !requires;
            look_at_where(&s, &d->ast->as.alias_decl.where_clause);
            if (s.found)
                (void)ck_error(cx, ck_loc(cx, d), "associated_type_access", "associated type in %s protocol uses %s type in its %s",
                               a_name(s.decl.level), a_name(s.least.level), by_default ? "default definition" : "requirement");
            return;
        case DCL_CASE: {
            const AstEnumCaseElem *e = &d->ast->as.enum_case.elems[d->sub];
            for (uint32_t i = 0; i < e->assoc_count; i++) look(&s, e->assoc_params[i].type);
            if (s.found)
                (void)ck_error(cx, ck_loc(cx, d), "enum_case_access", "enum case in %s enum uses %s type", a_name(s.decl.level), a_name(s.least.level));
            return;
        }
        default: return;
    }
}
