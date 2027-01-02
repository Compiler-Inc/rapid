/* dcl_isolation.c: which actor a declaration belongs to: written, inherited, taken from a requirement, or the default
 * of the module. */
#include "dcl_in.h"
#include "sdk_image.h"
#include "desugar.h"

#include <string.h>

static const DclIso nothing = {.kind = DCL_ISO_NONE};
static const DclIso not_known = {.kind = DCL_ISO_UNKNOWN};

static DclIso unknown_iso(OneCx *cx, const Dcl *d, const char *why) {
    dcl_unknown(cx, d, "%s", why);
    return not_known;
}

static bool decides(DclIso iso) {
    return iso.kind != DCL_ISO_NONE;
}

/* ---- Written ---- */

static bool isolated_param(const Dcl *d, uint32_t *number) {
    const AstParam *params;
    uint32_t count;
    if (!dcl_param_list(d, &params, &count) || d->kind == DCL_CASE) return false;
    for (uint32_t i = 0; i < count; i++) {
        for (const AstType *x = params[i].type; x && x->kind == TYPE_ATTRIBUTED; x = x->as.attributed.inner) {
            if (!ast_has_specifier(x, "isolated")) continue;
            *number = i;
            return true;
        }
    }
    return false;
}

/* True: *out is what the declaration itself says. */
static bool written(OneCx *cx, const Dcl *d, DclIso *out) {
    bool known;
    uint32_t number;
    if (isolated_param(d, &number)) {
        *out = (DclIso){.kind = DCL_ISO_PARAM, .param = number};
        return true;
    }
    if (dcl_has_attr(dcl_attrs(d), "@concurrent")) {
        *out = nothing;
        return true;
    }
    if (dcl_mods(d) & MOD_NONISOLATED) {
        *out = nothing;
        const bool is_code = d->kind == DCL_FUNC || d->kind == DCL_INIT || d->kind == DCL_VAR || d->kind == DCL_SUBSCRIPT;
        if (!is_code || !(d->flags & DCL_F_ASYNC)) return true;
        if (dcl_mods(d) & MOD_NONSENDING) *out = (DclIso){.kind = DCL_ISO_CALLER};
        return true;
    }
    const Ty *actor = dcl_global_actor(cx, dcl_attrs(d), d, &known);
    if (actor) {
        *out = (DclIso){.kind = DCL_ISO_GLOBAL_ACTOR, .actor = actor,
                        .older = dcl_is_from_before_concurrency(cx, d)};
        return true;
    }
    if (known || d->kind == DCL_CASE || d->kind == DCL_TYPEALIAS) return false;
    *out = unknown_iso(cx, d, "an attribute is not known, which may be a global actor");
    return true;
}

static DclIso main_actor(OneCx *cx, const Dcl *d) {
    const Dcl *actor = dcl_known(cx, DCL_K_MAIN_ACTOR);
    if (!actor) return unknown_iso(cx, d, "MainActor is not available");
    return (DclIso){.kind = DCL_ISO_GLOBAL_ACTOR, .actor = ty_nominal(cx, actor, NULL, 0)};
}

/* Written, not only what remains when nothing is said. */
static bool is_nonisolated(const Dcl *d) {
    return d->ast && (dcl_mods(d) & MOD_NONISOLATED);
}

/* ---- Types ---- */

/* `protocol P: Actor`: whoever conforms is an actor, so its members belong to `self`. */
static bool demands_actor(OneCx *cx, const Dcl *protocol, bool *known) {
    const Dcl *actor = dcl_known(cx, DCL_K_ACTOR);
    DclVec start = {0}, all = {0};
    *ONE_PUSH(cx->scratch, &start) = protocol;
    *known = dcl_protocol_closure(cx, &start, &all);
    for (uint32_t i = 0; actor && i < all.count; i++) {
        if (all.items[i] == actor) return true;
    }
    return false;
}

/* With `-default-isolation MainActor` a type that states a protocol which itself demands Sendable stays free. */
static bool free_by_protocol(OneCx *cx, const DclVec *protocols, bool *known) {
    const Dcl *sendable = dcl_known(cx, DCL_K_SENDABLE);
    *known = sendable != NULL;
    for (uint32_t i = 0; i < protocols->count && *known; i++) {
        const Dcl *p = protocols->items[i];
        if (p == sendable) continue;
        DclVec start = {0}, all = {0};
        *ONE_PUSH(cx->scratch, &start) = p;
        if (!dcl_protocol_closure(cx, &start, &all)) *known = false;
        for (uint32_t k = 0; k < all.count; k++) {
            if (all.items[k] != p && (all.items[k] == sendable || (sv_eq_cstr(all.items[k]->name, "SendableMetatype") &&
                                                                   dcl_module_of(all.items[k]) == dcl_module_of(sendable)))) return true;
        }
    }
    return false;
}

/* The same for the protocols of the type and of its superclasses. With `written_too` a class also stays free if a superclass
 * is written `nonisolated`; one that is free for another reason counts for nothing (measured). */
static bool stands_apart(OneCx *cx, const Dcl *type, bool written_too, bool *known) {
    for (const Ty *superclass = NULL; type; type = superclass ? ty_decl(superclass) : NULL) {
        const DclVec *protocols;
        if (written_too && !type->image && is_nonisolated(type)) return true;
        if (!(*known = dcl_heritage(cx, type, &protocols, &superclass))) return false;
        const bool is_free = free_by_protocol(cx, protocols, known);
        if (is_free || !*known) return is_free;
    }
    return false;
}

/* Until language mode 6 a wrapper whose value belongs to an actor makes the whole type belong to it. The interface of
 * another module says so in the type's attributes. */
static DclIso from_wrappers(OneCx *cx, const Dcl *type) {
    if (type->image || one_has_6(cx->options, "DisableOutwardActorInference") || !type->ast) return nothing;
    for (uint32_t i = 0; i < type->ast->as.type_decl.member_count; i++) {
        const AstDecl *m = type->ast->as.type_decl.members[i];
        if (m->kind != DECL_VAR) continue;
        for (uint32_t k = 0; k < m->attrs.count; k++) {
            const Dcl *wrapper;
            DclList values;
            const DclAttr role = dcl_attr(cx, &m->attrs.items[k], type, type->file, &wrapper);
            if (role == DCL_ATTR_UNKNOWN) return unknown_iso(cx, type, "an attribute of a property is not known");
            if (role != DCL_ATTR_WRAPPER) continue;
            if (!dcl_lookup(cx, wrapper, sv_from_cstr("wrappedValue"), &values) || !values.count) {
                return unknown_iso(cx, type, "a property wrapper is not known");
            }
            const DclIso iso = dcl_isolation(cx, values.items[0]);
            if (iso.kind == DCL_ISO_GLOBAL_ACTOR || iso.kind == DCL_ISO_UNKNOWN) return iso;
        }
    }
    return nothing;
}


/* Whether `-default-isolation MainActor` applies to a type written in `around`: not inside an actor or a type that is free.
 * An extension that says nothing starts anew, except for a type that a protocol keeps free. False: *why is not known. */
static bool default_reaches(OneCx *cx, const Dcl *around, bool *reaches) {
    DclIso iso;
    bool known = true;
    *reaches = true;
    if (!around || around->kind == DCL_MODULE) return true;
    if (around->kind != DCL_EXTENSION || written(cx, around, &iso)) {
        if (around->kind != DCL_EXTENSION) iso = dcl_isolation(cx, around);
        const Dcl *actor = dcl_known(cx, DCL_K_MAIN_ACTOR);
        *reaches = iso.kind == DCL_ISO_GLOBAL_ACTOR && ty_decl(iso.actor) == actor;
        return iso.kind != DCL_ISO_UNKNOWN;
    }
    const Dcl *type = dcl_nominal(cx, around);
    if (!type) return false;
    if (type->kind == DCL_PROTOCOL) {
        *reaches = !demands_actor(cx, type, &known);
        return known;
    }
    *reaches = type->kind != DCL_ACTOR;
    if (!*reaches) return true;
    *reaches = !stands_apart(cx, type, false, &known);
    return known;
}

/* Measured: before language mode 6 a protocol takes no actor from what it refines, be it a protocol or a class. What
 * conforms to it still does, however many protocols lie between. A library states every actor that it has. */
static bool refines_freely(OneCx *cx, const Dcl *d) {
    const DclMod *mod = dcl_rec(d)->mod;
    if (d->kind != DCL_PROTOCOL || (d->image && !mod->built_here)) return false;
    return !one_has_6(mod->built_here && mod->options ? mod->options : cx->options, "GlobalActorIsolatedTypesUsability");
}

static DclIso iso_for_conforming(OneCx *cx, const Dcl *protocol, uint32_t depth) {
    const DclIso own = dcl_isolation(cx, protocol);
    const DclVec *refined;
    const Ty *superclass;
    if (decides(own) || !refines_freely(cx, protocol)) return own;
    if (depth > 64 || !dcl_heritage(cx, protocol, &refined, &superclass)) return not_known;
    DclIso found = nothing;
    bool conflict = false;
    for (uint32_t i = 0; i < refined->count; i++) {
        const DclIso iso = iso_for_conforming(cx, refined->items[i], depth + 1);
        if (iso.kind == DCL_ISO_UNKNOWN) return not_known;
        if (!decides(iso)) continue;
        if (decides(found) && found.actor != iso.actor) conflict = true;
        else if (!decides(found)) found = iso;
    }
    return conflict ? nothing : found;
}

static DclIso type_iso(OneCx *cx, const Dcl *d) {
    const DclVec *protocols;
    const Ty *superclass;
    if (d->kind == DCL_ACTOR) return nothing;
    if (!dcl_heritage(cx, d, &protocols, &superclass)) return unknown_iso(cx, d, "a type in its inheritance clause is not found");
    const bool starts_free = refines_freely(cx, d);
    if (superclass && !starts_free) {
        const DclIso iso = ty_decl(superclass) ? dcl_isolation(cx, ty_decl(superclass)) : not_known;
        if (decides(iso)) return iso;
    }
    DclIso found = nothing;
    bool conflict = false;
    for (uint32_t i = 0; i < protocols->count && !starts_free; i++) {
        const DclIso iso = iso_for_conforming(cx, protocols->items[i], 0);
        if (iso.kind == DCL_ISO_UNKNOWN) return unknown_iso(cx, d, "the isolation of a protocol is not known");
        if (!decides(iso)) continue;
        if (decides(found) && found.actor != iso.actor) conflict = true;
        else if (!decides(found)) found = iso;
    }
    if (conflict) found = nothing;
    if (decides(found)) return found;
    bool known = true;
    if (d->kind == DCL_PROTOCOL && demands_actor(cx, d, &known)) return nothing;
    if (!known) return unknown_iso(cx, d, "a protocol that it refines is not found");
    const DclIso wrapped = from_wrappers(cx, d);
    if (decides(wrapped)) return wrapped;
    if (!cx->options->default_main_actor || d->image) return nothing;
    bool reaches;
    if (!default_reaches(cx, d->parent, &reaches)) return unknown_iso(cx, d, "whether the default actor reaches the type is not known");
    const bool is_free = !reaches || (d->kind != DCL_PROTOCOL && stands_apart(cx, d, true, &known));
    if (!known) return unknown_iso(cx, d, "the protocols of the type are not known");
    return is_free ? nothing : main_actor(cx, d);
}

/* ---- Members ---- */

/* Measured: making a literal never needs an actor, whatever type it gets. */
static bool is_free_literal(const AstExpr *e) {
    if (!e) return false;
    switch (e->kind) {
        case EXPR_INT: case EXPR_FLOAT: case EXPR_STRING: case EXPR_BOOL: case EXPR_NIL: return true;
        case EXPR_ARRAY:
            for (uint32_t i = 0; i < e->as.array.elem_count; i++) if (!is_free_literal(e->as.array.elems[i])) return false;
            return true;
        case EXPR_DICT:
            for (uint32_t i = 0; i < e->as.dict.elem_count; i++) {
                if (!is_free_literal(e->as.dict.elems[i].key) || !is_free_literal(e->as.dict.elems[i].value)) return false;
            }
            return true;
        default: return false;
    }
}

/* Whether a value of `type` can be handed from one actor to another. A type of the program or of a header can be
 * Sendable without stating it, or conditionally (as `Array`, `Dictionary`, and `Set` are if their elements are). */
static TyAnswer type_is_sendable(OneCx *cx, const Ty *type, const GenSig *sig, const Dcl *sendable, uint32_t depth) {
    const Conf *conf;
    if (!type || !ty_known(type) || depth > 8) return TY_CANNOT_TELL;
    while (ty_wrapped(cx, type)) type = ty_wrapped(cx, type);
    if (type->kind == TY_TUPLE) {
        TyAnswer out = TY_YES;
        for (uint32_t i = 0; i < type->as.tuple.count; i++) {
            const TyAnswer one = type_is_sendable(cx, type->as.tuple.elems[i].type, sig, sendable, depth + 1);
            if (one == TY_NO) return TY_NO;
            if (one != TY_YES) out = TY_CANNOT_TELL;
        }
        return out;
    }
    if (type->kind == TY_FUNC) return type->as.func.sendable || type->as.func.iso == TY_ISO_GLOBAL_ACTOR ? TY_YES : TY_NO;
    if (type->kind == TY_BUILTIN || type->kind == TY_METATYPE || type->kind == TY_EXIST_META || type->kind == TY_INTEGER)
        return TY_YES;
    const Dcl *decl = ty_decl(type);
    if (decl && dcl_is_type(decl) && dcl_isolation(cx, decl).kind == DCL_ISO_GLOBAL_ACTOR) return TY_YES;
    const TyAnswer stated = ty_conforms(cx, type, sendable, sig, &conf);
    if (stated == TY_YES || type->kind == TY_PARAM || type->kind == TY_EXIST) return stated;
    if (type->kind == TY_NOMINAL && decl && decl->kind == DCL_ACTOR) return TY_YES;
    if (type->kind == TY_NOMINAL && decl) {
        const DclConf *dc = NULL;
        if (!dcl_find_conformance_raw(cx, decl, sendable, &dc)) return TY_CANNOT_TELL;
        if (dc) {
            if (dc->unavailable) return TY_NO;
            if (!dc->conditional) return TY_YES;
            const GenSig *own = NULL;
            if (!dc->sig || !dcl_sig(cx, decl, &own) || !own || own->param_count != dc->sig->param_count ||
                type->as.nominal.arg_count != own->param_count) return TY_CANNOT_TELL;
            const Substs *subs = ty_nominal_substs(cx, type, sig);
            TyAnswer out = TY_YES;
            for (uint32_t i = 0; i < dc->sig->req_count; i++) {
                const GenReq *r = &dc->sig->reqs[i];
                bool is_own = false;
                for (uint32_t k = 0; k < own->req_count; k++) {
                    const GenReq *o = &own->reqs[k];
                    is_own |= o->kind == r->kind && o->subject == r->subject && o->proto == r->proto && o->type == r->type;
                }
                if (is_own || r->kind == GEN_INVERSE || r->kind == GEN_SAME_SHAPE) continue;
                const Ty *subj = subs ? ty_subst(cx, r->subject, subs, sig) : NULL;
                if (!subj && r->subject->kind == TY_PARAM) {
                    const uint32_t flat = dcl_sig_param(own, r->subject->as.param.depth, r->subject->as.param.index);
                    if (flat < type->as.nominal.arg_count) subj = type->as.nominal.args[flat];
                }
                if (!subj || !ty_known(subj)) return TY_CANNOT_TELL;
                if (r->kind == GEN_CONFORMS && r->proto == sendable) {
                    const TyAnswer one = type_is_sendable(cx, subj, sig, sendable, depth + 1);
                    if (one == TY_NO) return TY_NO;
                    if (one != TY_YES) out = TY_CANNOT_TELL;
                } else if (r->kind == GEN_CONFORMS && r->proto && (r->proto->flags & DCL_F_MARKER) &&
                           sv_eq_cstr(r->proto->name, "SendableMetatype") &&
                           dcl_module_of(r->proto) == dcl_module_of(sendable)) {
                    if (subj->kind != TY_NOMINAL && subj->kind != TY_BUILTIN && subj->kind != TY_METATYPE &&
                        subj->kind != TY_EXIST_META && subj->kind != TY_INTEGER && subj->kind != TY_FUNC)
                        out = TY_CANNOT_TELL;
                } else if (r->kind == GEN_CONFORMS) {
                    const TyAnswer met = ty_conforms(cx, subj, r->proto, sig, NULL);
                    if (met == TY_NO) return TY_NO;
                    if (met != TY_YES) out = TY_CANNOT_TELL;
                } else {
                    out = TY_CANNOT_TELL;
                }
            }
            return out;
        }
    }
    if (type->kind == TY_NOMINAL && decl && (decl->kind == DCL_STRUCT || decl->kind == DCL_ENUM) &&
        !dcl_foreign(cx, decl) && !decl->image && dcl_module_of(decl) == dcl_this_module(cx)) {
        const bool inferred = (decl->access < DCL_PUBLIC && !dcl_has_attr(dcl_attrs(decl), "@usableFromInline")) ||
                              (decl->flags & DCL_F_FROZEN);
        if (!inferred) return TY_NO;
        if (decl->kind == DCL_STRUCT) {
            /* An inferred conformance must hold for the declaration. A
             * concrete argument cannot supply a missing generic bound. */
            if (type->as.nominal.arg_count) {
                if (!dcl_sig(cx, decl, &sig)) return TY_CANNOT_TELL;
                type = dcl_self_type(cx, decl);
            }
            DclList fields;
            if (!dcl_fields(cx, decl, &fields)) return TY_CANNOT_TELL;
            TyAnswer out = TY_YES;
            for (uint32_t i = 0; i < fields.count; i++) {
                const Dcl *f = fields.items[i];
                if (f->ast && (dcl_mods(f) & MOD_NONISOLATED)) continue;
                const Ty *ft = ty_of_member(cx, type, f, sig);
                const TyAnswer one = type_is_sendable(cx, ft, sig, sendable, depth + 1);
                if (one == TY_NO) return TY_NO;
                if (one != TY_YES) out = TY_CANNOT_TELL;
            }
            return out;
        }
    }
    if (stated != TY_NO) return stated;
    if (decl && decl->kind == DCL_CLASS && !dcl_foreign(cx, decl)) return TY_NO;             /* these have to say it */
    const bool states = type->kind == TY_NOMINAL && decl && decl->image && !dcl_built_here(decl) && !dcl_foreign(cx, decl);
    return states ? TY_NO : TY_CANNOT_TELL;
}

/* Whether an initializer call like `Foo(0)` is guaranteed not to need an actor: its callee names
 * the field's own non-isolated type in this module, every argument is a free literal, and every
 * possibly matching initializer on the type (or its extensions in this module) is nonisolated. */
static bool is_free_init_call(OneCx *cx, const Dcl *field, const Dcl *owner, const AstExpr *e) {
    if (!e || e->kind != EXPR_CALL || e->as.call.trailer_count) return false;
    const AstExpr *callee = e->as.call.callee;
    while (callee && callee->kind == EXPR_TUPLE && callee->as.tuple.elem_count == 1 && !callee->as.tuple.elems[0].label.len)
        callee = callee->as.tuple.elems[0].value;
    if (!callee || callee->kind != EXPR_IDENT) return false;
    const Ty *fty = dcl_type(cx, field);
    const Dcl *td = fty ? ty_decl(fty) : NULL;
    if (!td || td == owner || (td->kind != DCL_STRUCT && td->kind != DCL_CLASS && td->kind != DCL_ENUM)) return false;
    if (dcl_module_of(td) != dcl_this_module(cx) || !sv_eq(td->name, callee->as.ident.name)) return false;
    const DclIso td_iso = dcl_isolation(cx, td);
    if (td_iso.kind != DCL_ISO_NONE || td_iso.maybe) return false;
    for (uint32_t i = 0; i < e->as.call.arg_count; i++)
        if (!is_free_literal(e->as.call.args[i].value)) return false;
    DclList lists[16];
    uint32_t nlists = 0;
    if (!dcl_members(cx, td, &lists[nlists++])) return false;
    DclList exts;
    if (!dcl_extensions(cx, td, &exts)) return false;
    for (uint32_t i = 0; i < exts.count; i++) {
        if (nlists >= 16 || !dcl_members(cx, exts.items[i], &lists[nlists++])) return false;
    }
    bool found = false;
    for (uint32_t l = 0; l < nlists; l++) {
        for (uint32_t i = 0; i < lists[l].count; i++) {
            const Dcl *m = lists[l].items[i];
            if (m->kind != DCL_INIT) continue;
            const DclParam *ps = NULL;
            uint32_t pc = 0;
            if (!dcl_params(cx, m, &ps, &pc)) return false;
            bool flex = false;
            for (uint32_t p = 0; p < pc; p++) flex |= ps[p].def != DCL_DEF_NONE || ps[p].variadic;
            bool match = !flex && pc == e->as.call.arg_count;
            for (uint32_t p = 0; p < pc && match; p++)
                match = sv_eq(ps[p].label, e->as.call.args[p].label);
            if (!match && !flex) continue;
            const DclIso iso = dcl_isolation(cx, m);
            if (iso.kind != DCL_ISO_NONE || iso.maybe) return false;
            if (match) found = true;
        }
    }
    return found;
}

/* A direct call of a top-level function or a read of a static property
 * can require the actor of an implicit initializer. */
static bool init_uses_actor(OneCx *cx, const Dcl *owner, DclIso around, const AstExpr *e) {
    if (around.kind != DCL_ISO_GLOBAL_ACTOR || !e) return false;
    if (!owner || !owner->parent || owner->parent->kind != DCL_MODULE) return false;
    const bool member = e->kind == EXPR_MEMBER;
    if (!member && (e->kind != EXPR_CALL || e->as.call.trailer_count)) return false;
    const AstExpr *base = member ? e->as.member.base : e->as.call.callee;
    while (base && base->kind == EXPR_TUPLE && base->as.tuple.elem_count == 1 && !base->as.tuple.elems[0].label.len)
        base = base->as.tuple.elems[0].value;
    if (!base || base->kind != EXPR_IDENT) return false;
    const StrView name = base->as.ident.name;
    DclList owned = {0};
    if (dcl_lookup(cx, owner, name, &owned) && owned.count) return false;
    const DclFile *file = dcl_rec(owner)->in;
    DclVec found = {0};
    if (!file || !dcl_lookup_top(cx, file, name, false, &found) || !found.count) return false;
    if (member) {
        DclList values;
        if (found.count != 1 || !dcl_is_type(found.items[0]) ||
            !dcl_lookup(cx, found.items[0], e->as.member.member.name, &values) || values.count != 1) return false;
        const Dcl *value = values.items[0];
        if (value->kind != DCL_VAR || !(value->flags & DCL_F_STATIC)) return false;
        const DclIso iso = dcl_isolation(cx, value);
        return iso.kind == DCL_ISO_GLOBAL_ACTOR && iso.actor == around.actor && !iso.maybe;
    }
    bool matched = false;
    for (uint32_t i = 0; i < found.count; i++) {
        const Dcl *m = found.items[i];
        if (m->kind != DCL_FUNC) continue;
        const DclParam *ps = NULL;
        uint32_t pc = 0;
        if (!dcl_params(cx, m, &ps, &pc)) return false;
        bool flex = false;
        for (uint32_t p = 0; p < pc; p++) flex |= ps[p].def != DCL_DEF_NONE || ps[p].variadic;
        bool match = !flex && pc == e->as.call.arg_count;
        for (uint32_t p = 0; p < pc && match; p++)
            match = sv_eq(ps[p].label, e->as.call.args[p].label);
        if (!match && !flex) continue;
        const DclIso iso = dcl_isolation(cx, m);
        if (iso.kind != DCL_ISO_GLOBAL_ACTOR || iso.actor != around.actor || iso.maybe) return false;
        matched = true;
    }
    return matched;
}

/* Measured: from language mode 6 on, an init that nobody wrote belongs to the actor of the type only if a stored property
 * of it has an initial value that needs the actor, a type that is not Sendable, or an init accessor. Before that the memberwise one belongs to
 * none, and the one without arguments to the actor. */
static DclIso unwritten_init(OneCx *cx, const Dcl *d, DclIso around) {
    DclList members;
    bool open = false;
    const DclMod *mod = dcl_rec(d)->mod;                                     /* its mode counts, not that of who imports it */
    const uint32_t mode = mod->built_here ? mod->language_mode : one_feature(cx->options, "IsolatedDefaultValues") ? 6 : cx->options->language_mode;
    if (!mode) return unknown_iso(cx, d, "the language mode of its module is not known");
    if (mode < 6) {
        const bool memberwise = d->ast ? d->ast->as.func_decl.memberwise : dcl_rec(d)->facts->memberwise;
        return memberwise ? nothing : around;
    }
    /* Wrapper expansion can move a stored property's initial value into
     * the default argument of a memberwise initializer. */
    if (d->ast && d->ast->kind == DECL_INIT && d->ast->as.func_decl.memberwise) {
        for (uint32_t i = 0; i < d->ast->as.func_decl.param_count; i++)
            if (init_uses_actor(cx, d->parent, around, d->ast->as.func_decl.params[i].default_val)) return around;
    }
    if (!dcl_members(cx, d->parent, &members)) return not_known;
    for (uint32_t i = 0; i < members.count; i++) {
        const Dcl *field = members.items[i];
        const AstExpr *init;
        const bool own = field->kind == DCL_VAR && !(field->flags & DCL_F_STATIC);
        if (own && !is_nonisolated(field) && dcl_calls_init_accessor(field)) return around;
        if (!own || !dcl_storage_ast(field, NULL, NULL, &init, NULL)) continue;
        if (!is_nonisolated(field) && init && init_uses_actor(cx, d->parent, around, init)) return around;
        TyAnswer sendable = TY_YES;
        if (!is_nonisolated(field)) {
            const Dcl *proto = dcl_known(cx, DCL_K_SENDABLE);
            const Ty *ftype = proto ? dcl_type(cx, field) : NULL;
            const GenSig *fsig;
            sendable = ftype && ty_known(ftype) && dcl_sig(cx, field, &fsig)
                           ? type_is_sendable(cx, ftype, fsig, proto, 0) : TY_CANNOT_TELL;
        }
        if (sendable == TY_NO) return around;
        open |= sendable != TY_YES || (init && !is_free_literal(init) && !is_free_init_call(cx, field, d->parent, init));
    }
    around.maybe = open;
    return open ? around : nothing;
}

/* Measured: the init that takes the stored properties hides concurrency where it belongs to the actor of the type, which in
 * language mode 5 it does not. A property with a value that uses the actor counts for that too, but is not looked at. */
static bool unwritten_is_older(OneCx *cx, const Dcl *d) {
    const DclIso around = dcl_isolation(cx, d->parent);
    const DclMod *mod = dcl_rec(d)->mod;
    if (!around.older || (mod->built_here ? mod->language_mode : cx->options->language_mode) < 6) return false;
    const DclIso iso = unwritten_init(cx, d, around);
    return iso.older && !iso.maybe;
}

/* Another member of the same name and labels, or a default implementation, may be what satisfies the requirement. */
static bool answers(OneCx *cx, const Dcl *d, const Dcl *requirement, bool *known) {
    const DclConf *conf;
    DclWitness w;
    *known = true;
    if (d->kind == DCL_VAR) return true;
    *known = dcl_find_conformance_raw(cx, dcl_nominal(cx, d), requirement->parent, &conf) && conf && dcl_witness(cx, conf, requirement, &w);
    return *known && w.decl == d;
}

/* A member takes over the actor of the requirement it answers, if the conformance is stated right there. One that is
 * written `nonisolated`, or whose protocol is, makes the member that too (*freed). With `-default-isolation MainActor` the
 * conformances to the protocols stated there belong to the main actor, and only the ones behind them still do so.
 * `by`: which requirement gave the actor, if not NULL. */
static DclIso from_requirement(OneCx *cx, const Dcl *d, bool *freed, const Dcl **by) {
    const DclVec *stated;
    const Ty *superclass;
    DclVec all = {0};
    if (!dcl_heritage(cx, d->parent, &stated, &superclass)) return unknown_iso(cx, d, "a protocol in the clause is not found");
    if (!stated->count) return nothing;
    if (!dcl_protocol_closure(cx, stated, &all)) return unknown_iso(cx, d, "an inherited protocol is not found");
    for (uint32_t i = 0; i < all.count; i++) {
        DclList found;
        if (!dcl_lookup(cx, all.items[i], d->name, &found)) return unknown_iso(cx, d, "the members of a protocol are not known");
        for (uint32_t k = 0; k < found.count; k++) {
            const Dcl *q = found.items[k];
            if (q->parent != all.items[i] || !dcl_same_shape(cx, d, q)) continue;
            const DclIso iso = dcl_isolation(cx, q);
            const bool gives = decides(iso) && iso.kind != DCL_ISO_CALLER;
            bool direct = false, known;
            if (!gives && !is_nonisolated(q) && !is_nonisolated(all.items[i])) continue;
            if (!answers(cx, d, q, &known)) {
                if (!known) return unknown_iso(cx, d, "whether it satisfies a requirement of an actor is not known");
                continue;
            }
            if (gives) {
                if (by) *by = q;
                return iso;
            }
            for (uint32_t n = 0; n < stated->count; n++) direct |= stated->items[n] == all.items[i];
            *freed = (is_nonisolated(q) || is_nonisolated(all.items[i])) && !(direct && cx->options->default_main_actor);
            if (*freed) return nothing;
        }
    }
    return nothing;
}

/* The members of a type that is written `nonisolated` keep out of the actor of a requirement; those of an extension
 * written so do not (measured). With the main actor as the default the conformance belongs to it all the same. */
static bool asks_requirements(OneCx *cx, const Dcl *type) {
    return type->kind != DCL_PROTOCOL && (!is_nonisolated(type) || cx->options->default_main_actor);
}

/* `static func main()` of a type with `@main` is called on the main actor, and belongs to it. */
static bool is_program_start(const Dcl *d, const Dcl *type) {
    const AstParam *params;
    uint32_t count;
    return d->kind == DCL_FUNC && (d->flags & DCL_F_STATIC) && sv_eq_cstr(d->name, "main") &&
           dcl_has_attr(dcl_attrs(type), "@main") && dcl_param_list(d, &params, &count) && !count;
}

/* Who calls a synchronous member through the one that it overrides does not hop, so it stays on no actor if that one is on
 * none, even in a class that belongs to an actor (measured). Not so for NSObject.init and, in language mode 5, for
 * anything of a header. */
static bool stays_free(OneCx *cx, const Dcl *d, const Dcl *base, bool *known) {
    *known = true;
    if (d->flags & DCL_F_ASYNC) return false;
    if (!dcl_foreign(cx, base) || is_nonisolated(base)) return true;
    const Dcl *owner = dcl_nominal(cx, base);
    if (base->kind == DCL_INIT && owner && dcl_is_known(cx, owner, DCL_K_NSOBJECT)) return false;
    const DclMod *mod = dcl_rec(d)->mod;
    const uint32_t mode = mod->built_here ? mod->language_mode : cx->options->language_mode;
    *known = mode != 0;
    return mode >= 6;
}

/* When a subclass overrides a member that a foreign superclass only inherits from an adopted ObjC protocol
 * (such as `UIView.layoutSublayers(of:)` from `CALayerDelegate` or `UIView.encode(with:)` from `NSCoding`),
 * Swift infers the isolation of the adopting superclass rather than the nonisolated protocol itself. */
DclIso dcl_override_base_iso(OneCx *cx, const Dcl *d, const Dcl *base) {
    DclIso iso = dcl_isolation(cx, base);
    if (decides(iso) || !base->parent || base->parent->kind != DCL_PROTOCOL || !dcl_foreign(cx, base) || is_nonisolated(base))
        return iso;
    const Dcl *proto = base->parent, *adopter = NULL;
    for (const Dcl *cls = dcl_class_around(d); cls; ) {
        const DclVec *protocols;
        const Ty *superclass;
        if (!dcl_heritage(cx, cls, &protocols, &superclass)) break;
        cls = superclass ? ty_decl(superclass) : NULL;
        if (!cls) break;
        if (!dcl_foreign(cx, cls)) continue;
        DclVec adopted = {0};
        if (!dcl_image_protocols(cx, cls, &adopted)) return not_known;
        for (uint32_t i = 0; i < adopted.count; i++) {
            if (adopted.items[i] == proto) { adopter = cls; break; }
        }
    }
    return adopter ? dcl_isolation(cx, adopter) : iso;
}

static DclIso member_iso(OneCx *cx, const Dcl *d) {
    const Dcl *type = dcl_nominal(cx, d);
    if (!type) return unknown_iso(cx, d, "the extended type is not found");
    if (is_program_start(d, type)) return main_actor(cx, d);
    bool freed = false, known = true;
    if ((d->flags & DCL_F_OVERRIDE) && type->kind != DCL_PROTOCOL) {
        const Dcl *made_for = d->ast || dcl_from_image(d) ? NULL : dcl_rec(d)->facts->base_init;
        const Dcl *base = made_for ? made_for : dcl_override_base(cx, d, &known);
        if (!base) {
            const char *why = known ? NULL : dcl_why(cx, d);
            dcl_unknown(cx, d, "the overridden member is not known%s%s", why ? ": " : "", why ? why : "");
            return not_known;
        }
        const DclIso iso = dcl_override_base_iso(cx, d, base);
        if (iso.kind == DCL_ISO_CALLER) {
            const DclIso around = dcl_isolation(cx, d->parent);
            return decides(around) ? around : iso;
        }
        if (decides(iso)) return iso;
        bool has_mode;
        if (stays_free(cx, d, base, &has_mode)) return nothing;
        if (!has_mode) return unknown_iso(cx, d, "the language mode of its module is not known");
    }
    DclIso said;
    const bool can_differ = type->kind == DCL_ACTOR || type->kind == DCL_PROTOCOL;             /* else the last line says it */
    if (can_differ && d->parent->kind == DCL_EXTENSION && written(cx, d->parent, &said)) return said;
    if (type->kind == DCL_ACTOR) {
        if (d->flags & DCL_F_STATIC) return nothing;
        if (d->kind != DCL_INIT) return (DclIso){.kind = DCL_ISO_SELF};
        return d->flags & DCL_F_ASYNC ? (DclIso){.kind = DCL_ISO_SELF} : nothing;
    }
    /* The copy that a class of a header has of an inherited init is no such one: it belongs where its class does.
     * Synthesized Decodable.init(from:) has an AST and follows type/conformance isolation rather than default/memberwise
     * rules; synthesized enum RawRepresentable.init?(rawValue:) is always nonisolated. */
    if (d->kind == DCL_INIT && d->ast && d->ast->kind == DECL_INIT && d->ast->as.func_decl.memberwise) {
        const DclIso around = dcl_isolation(cx, d->parent);
        return decides(around) ? unwritten_init(cx, d, around) : around;
    }
    if (d->kind == DCL_INIT && (d->flags & DCL_F_IMPLICIT) && !dcl_rec(d)->facts->base_init && !dcl_foreign(cx, d)) {
        if (!d->ast) {
            const DclIso around = dcl_isolation(cx, d->parent);
            return decides(around) ? unwritten_init(cx, d, around) : around;
        }
        if (d->parent->kind == DCL_ENUM && (d->flags & DCL_F_FAILABLE) && d->ast->kind == DECL_INIT &&
            d->ast->as.func_decl.param_count == 1 && sv_eq_cstr(d->ast->as.func_decl.params[0].label, "rawValue")) {
            return nothing;
        }
    }
    if (!(d->flags & DCL_F_IMPLICIT) && asks_requirements(cx, type)) {
        const DclIso iso = from_requirement(cx, d, &freed, NULL);
        if (decides(iso) || freed) return iso;
    }
    if (type->kind == DCL_PROTOCOL && !(d->flags & DCL_F_STATIC) && demands_actor(cx, type, &known)) {
        return (DclIso){.kind = DCL_ISO_SELF};
    }
    if (!known) return unknown_iso(cx, d, "a protocol that it refines is not found");
    return dcl_isolation(cx, d->parent);
}

/* ---- Local declarations ---- */

static const Dcl *function_around(const Dcl *d) {
    const Dcl *p = d->parent;
    return p && p->kind != DCL_MODULE ? p : NULL;
}

static DclIso local_iso(OneCx *cx, const Dcl *d) {
    if (d->kind != DCL_FUNC) return nothing;
    const Dcl *around = function_around(d);
    if (!around) {
        const DclLocal *l = dcl_local_of(dcl_locals(cx, d->parent, dcl_rec(d)->in), d->name, d->ast, d->sub);
        if (l && l->closure) return nothing;
        /* A local function in a script block inherits the isolation of the script body. */
        const bool on_main = cx->options->language_mode >= 6 || cx->options->default_main_actor || dcl_script_waits(cx, d->file);
        return on_main ? main_actor(cx, d) : nothing;
    }
    const DclLocal *l = dcl_local_of(dcl_locals(cx, around, dcl_rec(around)->in), d->name, d->ast, d->sub);
    if (!l) return unknown_iso(cx, d, "a function in a closure");
    if (l->closure) return nothing;                          /* whatever the closure runs on, and whatever is the default (measured) */
    DclIso iso = dcl_isolation(cx, around);
    iso.older = false;                                       /* measured: its symbol says everything */
    if (iso.kind == DCL_ISO_CALLER) return (d->flags & DCL_F_ASYNC) ? iso : nothing;
    if (iso.kind == DCL_ISO_NONE || iso.kind == DCL_ISO_GLOBAL_ACTOR) return iso;
    /* On the actor of the function around it, which it always captures, needed or not (measured). */
    const bool has_actor = around->kind == DCL_FUNC || around->kind == DCL_ACCESSOR;
    if (has_actor && (iso.kind == DCL_ISO_SELF || iso.kind == DCL_ISO_PARAM)) return iso;
    return unknown_iso(cx, d, "a function inside an init or deinit of an actor");
}

/* ---- dcl_isolation ---- */

/* Kept once expansion no longer changes the code: every variable of the script asks. */
bool dcl_script_waits(OneCx *cx, uint32_t file) {
    DclFile *of = dcl_file_of(cx, file);
    if (!of || !of->source) return false;
    if (of->waits) return of->waits == DCL_WAITS;
    const bool found = dcl_main_waits(of->source);
    if (of->members_in) of->waits = found ? DCL_WAITS : DCL_WAITS_NOT;
    return found;
}

/* Variables of a script belong to the main actor; in language mode 5 only if the script waits or concurrency is checked in
 * full (measured). That holds in the other files of the module too. */
bool dcl_is_script_variable(const OneCx *cx, const Dcl *d) {
    if (d->kind != DCL_VAR || d->parent->kind != DCL_MODULE || d->image) return false;
    return one_is_script_file(cx->module, d->file);
}

static DclIso iso_of(OneCx *cx, const Dcl *d) {
    DclIso iso;
    switch (d->kind) {
        case DCL_MODULE: case DCL_ASSOC: case DCL_TYPEALIAS: case DCL_CASE: case DCL_OPERATOR: case DCL_PRECEDENCE:
        case DCL_MACRO: return nothing;
        case DCL_ACCESSOR: case DCL_PARAM: return dcl_isolation(cx, d->parent);
        case DCL_DEINIT:
            if (written(cx, d, &iso)) return iso;
            return d->flags & DCL_F_ISOLATED_DEINIT ? dcl_nominal(cx, d)->kind == DCL_ACTOR ? (DclIso){.kind = DCL_ISO_SELF}
                                                                                           : dcl_isolation(cx, d->parent)
                                                    : nothing;
        default: break;
    }
    if (written(cx, d, &iso)) return iso;
    if (dcl_rec(d)->local && !dcl_is_type(d) && d->kind != DCL_PROTOCOL) return local_iso(cx, d);
    if (dcl_is_type(d) || d->kind == DCL_PROTOCOL) return type_iso(cx, d);
    if (d->kind == DCL_EXTENSION) {
        const Dcl *type = dcl_nominal(cx, d);
        const Dcl *extended = dcl_from_image(d) ? type : dcl_rec(d)->body->nominal;
        if (!extended) return unknown_iso(cx, d, "the extended type is not found");
        iso = dcl_isolation(cx, extended);
        if (decides(iso) || extended->kind == DCL_ACTOR || !cx->options->default_main_actor || d->image) return iso;
        bool reaches;
        if (!default_reaches(cx, d, &reaches)) return unknown_iso(cx, d, "whether the default actor reaches the extension is not known");
        return reaches ? main_actor(cx, d) : nothing;
    }
    if (d->parent->kind != DCL_MODULE) return member_iso(cx, d);
    if (dcl_is_script_variable(cx, d) && (one_has_6(cx->options, "StrictConcurrency") || dcl_script_waits(cx, d->file))) return main_actor(cx, d);
    return cx->options->default_main_actor && !d->image ? main_actor(cx, d) : nothing;
}

/* NonisolatedNonsendingByDefault: async code of no actor stays on the one of its caller, unless it is `@concurrent`. */
static DclIso stay_with_caller(OneCx *cx, const Dcl *d, DclIso iso) {
    const bool is_code = d->kind == DCL_FUNC || d->kind == DCL_INIT || d->kind == DCL_VAR || d->kind == DCL_SUBSCRIPT;
    if (iso.kind != DCL_ISO_NONE || !is_code || !(d->flags & DCL_F_ASYNC) || d->image) return iso;
    if (!one_feature(cx->options, "NonisolatedNonsendingByDefault") || dcl_has_attr(dcl_attrs(d), "@concurrent")) return iso;
    return (DclIso){.kind = DCL_ISO_CALLER};
}

/* Whether memory of the class is given back on its actor: said by `isolated deinit`, taken over by every subclass that
 * writes no deinit, and the rule for a class without one that `-default-isolation MainActor` puts on an actor. */
bool dcl_deinit_is_isolated(OneCx *cx, const Dcl *cls) {
    const Dcl *lowest = cls;
    while (cls && cls->kind == DCL_CLASS && !dcl_from_image(cls)) {
        const DclVec *protocols, *members = &dcl_body_of(cx, cls)->members;
        const Ty *superclass;
        for (uint32_t i = 0; i < members->count; i++) {
            const Dcl *d = members->items[i];
            if (d->kind == DCL_DEINIT && d->ast) return (d->flags & DCL_F_ISOLATED_DEINIT) != 0;
        }
        if (!dcl_heritage(cx, cls, &protocols, &superclass) || !superclass) break;
        cls = ty_decl(superclass);
    }
    DclList found;
    if (cls && dcl_from_image(cls) && dcl_lookup(cx, cls, sv_from_cstr("deinit"), &found) && found.count) {
        if (found.items[0]->flags & DCL_F_ISOLATED_DEINIT) return true;
    }
    return cx->options->default_main_actor && !lowest->image && lowest->kind == DCL_CLASS &&
           dcl_isolation(cx, lowest).kind == DCL_ISO_GLOBAL_ACTOR;
}

DclIso dcl_isolation(OneCx *cx, const Dcl *d) {
    dcl_settle(cx);
    if (d->kind == DCL_PARAM) return dcl_isolation(cx, d->parent);          /* an image knows only the function */
    if (dcl_from_image(d)) {
        if (d->kind == DCL_INIT && (d->flags & DCL_F_IMPLICIT) && d->image_id == SDK_NONE) return nothing;
        const DclImageOps *ops = DCL_OPS(d);
        if (ops->isolation) return ops->isolation(cx, DCL_OPS_CTX(d), d);
        /* An interface does not write every accessor that a library has; each belongs where its property does, as a
         * parameter does where its function does. */
        if (d->kind == DCL_ACCESSOR || d->kind == DCL_PARAM) return dcl_isolation(cx, d->parent);
        if (!d->ast && !d->acc_ast && d->kind != DCL_MODULE) return not_known;      /* else the rules for source hold */
    }
    const DclMod *mod = dcl_rec(d)->mod;
    if (mod && mod->over && mod->over->isolation) return mod->over->isolation(cx, mod->over_ctx, d);
    DclFacts *f = dcl_facts_of(cx, d);
    const DclAsked asked = dcl_ask(dcl_table(cx), &f->iso);
    if (asked == DCL_ASK_BUSY) return not_known;
    if (asked == DCL_ASK_NEW) {
        f->iso_answer = stay_with_caller(cx, d, iso_of(cx, d));
        dcl_told(dcl_table(cx), &f->iso, f->iso_answer.kind != DCL_ISO_UNKNOWN);
    }
    return f->iso_answer;
}

bool dcl_is_older(OneCx *cx, const Dcl *d, bool *known) {
    /* What expansion made has no text in the source; synthesized Decodable.init(from:) follows its own isolation. */
    const bool made = d->kind == DCL_INIT && d->parent->kind == DCL_STRUCT &&
                      ((d->flags & DCL_F_IMPLICIT) ? !d->ast : (!d->image && d->ast && !d->ast->text.len));
    *known = true;
    if (made) return unwritten_is_older(cx, d);
    const DclIso iso = dcl_isolation(cx, d);
    *known = iso.kind != DCL_ISO_UNKNOWN;
    return iso.older;
}

/* Measured: a `let` that is static or stands in a file is made on its actor when it is first read, so it is none. */
bool dcl_is_shared_memory(OneCx *cx, const Dcl *d) {
    DclStorage st;
    const Dcl *type = d->kind == DCL_VAR && !(d->flags & DCL_F_STATIC) && !dcl_rec(d)->local ? dcl_nominal(cx, d) : NULL;
    if (!type || dcl_module_of(d) != dcl_this_module(cx)) return false;
    if (!(d->flags & DCL_F_LET) && type->kind != DCL_STRUCT) return false;
    return dcl_storage(cx, d, &st) && st.stored;
}

bool dcl_is_from_before_concurrency(OneCx *cx, const Dcl *d) {
    return dcl_foreign(cx, d) || dcl_has_attr(dcl_attrs(d), "@preconcurrency");
}

/* Measured: that goes for isolation from before concurrency, and for a `let` that is static or stands in a file. What the
 * program itself puts on the actor is an error. */
bool dcl_isolation_only_warns(OneCx *cx, const Dcl *d) {
    if (d->kind == DCL_VAR && (d->flags & DCL_F_LET) && ((d->flags & DCL_F_STATIC) || !dcl_nominal(cx, d))) return true;
    return dcl_is_from_before_concurrency(cx, d) || dcl_isolation(cx, d).older;
}

/* An isolated parameter does not count, nor does the actor of a requirement, a superclass or a wrapper (measured). */
static bool says_isolation(OneCx *cx, const Dcl *d, DclIso *iso) {
    uint32_t number;
    *iso = nothing;
    if (d->kind == DCL_ACTOR) return true;
    return !isolated_param(d, &number) && written(cx, d, iso) && iso->kind != DCL_ISO_UNKNOWN;
}

/* Measured: an extension counts if its type says it, but not for an actor that hides it with `@preconcurrency`. */
bool dcl_uses_concurrency(OneCx *cx, const Dcl *d) {
    DclIso iso;
    for (; d && d->kind != DCL_MODULE; d = d->parent) {
        if (says_isolation(cx, d, &iso) || (d->flags & DCL_F_ASYNC) || dcl_has_attr(dcl_attrs(d), "@Sendable")) return true;
        const Dcl *type = d->kind == DCL_EXTENSION ? dcl_nominal(cx, d) : NULL;
        if (type && says_isolation(cx, type, &iso) && !iso.older) return true;
    }
    return false;
}
