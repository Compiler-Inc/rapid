/* race_attrs.c: attributes, modifiers and overriding that cannot be true together, as far as actors go. See race.h. */
#include "race.h"

#include "dcl_in.h"

typedef struct Check {
    OneCx *cx;
    bool ok;
} Check;

static void hold(Check *c, bool ok) { c->ok = c->ok && ok; }

static bool on_actor(DclIso iso) { return iso.kind == DCL_ISO_GLOBAL_ACTOR || iso.kind == DCL_ISO_SELF; }
static bool same(DclIso a, DclIso b) { return a.kind == b.kind && a.actor == b.actor; }

/* ---- Overriding ---- */

/* What goes in and what comes out when a call through the superclass changes to another actor. */
static void check_crossing(Check *c, const Dcl *d) {
    OneCx *cx = c->cx;
    const DclParam *params = NULL;
    uint32_t count = 0;
    const GenSig *sig = NULL;
    const Ty *type = dcl_type(cx, d);
    if (d->kind == DCL_ACCESSOR || d->kind == DCL_VAR || d->kind == DCL_SUBSCRIPT) {
        const Dcl *owner = d->kind == DCL_ACCESSOR ? d->parent : d;
        type = dcl_type(cx, owner);
        if (ty_is(type, TY_FUNC) && (d->kind == DCL_SUBSCRIPT || d->parent->kind == DCL_SUBSCRIPT)) type = type->as.func.result;
        (void)dcl_sig(cx, owner, &sig);
        hold(c, race_type(cx, ONE_TREE, RACE_non_sendable_result_in_override, d->loc, dcl_sendable(cx, type, sig)));
        return;
    }
    if (!dcl_sig(cx, d, &sig) || !dcl_params(cx, d, &params, &count) || !ty_is(type, TY_FUNC)) {
        hold(c, race_unknown(cx, ONE_TREE, RACE_non_sendable_param_in_override, d->loc, "the type of a member is not known"));
        return;
    }
    if (d->kind != DCL_INIT && !type->as.func.sending_result) {
        hold(c, race_type(cx, ONE_TREE, RACE_non_sendable_result_in_override, d->loc, dcl_sendable(cx, type->as.func.result, sig)));
    }
    for (uint32_t i = 0; i < count; i++) {
        if (params[i].sending) continue;
        hold(c, race_type(cx, ONE_TREE, RACE_non_sendable_param_in_override, d->loc, dcl_sendable(cx, params[i].type, sig)));
    }
}

/* Each getter and setter that is written overrides too. */
static void check_accessors(Check *c, const Dcl *d) {
    const AstDecl *a = d->ast;
    const AstAccessor *all = NULL;
    uint32_t count = 0;
    if (d->kind == DCL_SUBSCRIPT) { all = a->as.func_decl.accessors; count = a->as.func_decl.accessor_count; }
    if (d->kind == DCL_VAR) { all = a->as.var_decl.bindings[0].accessors; count = a->as.var_decl.bindings[0].accessor_count; }
    for (uint32_t i = 0; i < count; i++) {
        if (!sv_eq_cstr(all[i].kind, "get") && !sv_eq_cstr(all[i].kind, "set")) continue;
        hold(c, race_error(c->cx, ONE_TREE, RACE_actor_isolation_override_mismatch, all[i].loc.line ? all[i].loc : d->loc));
    }
}

/* Whoever calls the member of the superclass is where that belongs. An override may be free of any actor, or be waited
 * for, since the call of an async function changes to the actor. */
static void check_override(Check *c, const Dcl *d) {
    OneCx *cx = c->cx;
    bool known = false;
    if (!(d->flags & DCL_F_OVERRIDE) || (d->flags & DCL_F_IMPLICIT) || d->parent->kind == DCL_PROTOCOL) return;
    const Dcl *base = dcl_override_base(cx, d, &known);
    if (!base && (!known || on_actor(dcl_isolation(cx, d)))) {
        hold(c, race_unknown(cx, ONE_TREE, RACE_actor_isolation_override_mismatch, d->loc, "the overridden member is not known"));
        return;
    }
    if (!base) return;
    const DclIso mine = dcl_isolation(cx, d), theirs = dcl_override_base_iso(cx, d, base);
    if (mine.kind == DCL_ISO_UNKNOWN || theirs.kind == DCL_ISO_UNKNOWN) {
        hold(c, race_unknown(cx, ONE_TREE, RACE_actor_isolation_override_mismatch, d->loc, "the isolation of a member is not known"));
        return;
    }
    if (same(mine, theirs) || (!on_actor(mine) && !on_actor(theirs))) return;
    if (base->flags & DCL_F_ASYNC) { check_crossing(c, d); return; }
    if (!on_actor(mine)) return;
    /* NSObject.init does nothing that another actor could see. */
    if (base->kind == DCL_INIT && base->parent && dcl_nominal(cx, base) == dcl_known(cx, DCL_K_NSOBJECT)) return;
    /* Headers from before there were actors say nothing: language mode 5 lets that pass. */
    if (!on_actor(theirs) && dcl_foreign(cx, base) && cx->options->language_mode < 6) return;
    hold(c, race_error(cx, ONE_TREE, RACE_actor_isolation_override_mismatch, d->loc));
    check_accessors(c, d);
}

static void check_superclass(Check *c, const Dcl *type) {
    OneCx *cx = c->cx;
    const Ty *up = NULL;
    if (type->kind != DCL_CLASS || !dcl_superclass(cx, type, &up) || !up) return;
    const DclIso mine = dcl_isolation(cx, type);
    if (mine.kind != DCL_ISO_GLOBAL_ACTOR) return;
    const DclIso theirs = dcl_isolation(cx, ty_decl(up));
    if (theirs.kind == DCL_ISO_GLOBAL_ACTOR && !same(mine, theirs))
        hold(c, race_error(cx, ONE_TREE, RACE_actor_isolation_superclass_mismatch, type->loc));
}

/* ---- nonisolated on variables ---- */

static void check_nonisolated(Check *c, const Dcl *d, const DclIsoWords *w) {
    OneCx *cx = c->cx;
    DclStorage s;
    if (d->kind != DCL_VAR || dcl_is_unsafe(d)) return;
    const bool hidden = w->wrapped || (d->flags & DCL_F_LAZY);              /* the storage is another variable */
    if (!hidden && !dcl_storage(cx, d, &s)) {
        hold(c, race_unknown(cx, ONE_TREE, RACE_nonisolated_mutable_storage, d->loc, "the storage of a variable is not known"));
        return;
    }
    if (!hidden && !s.stored) return;
    if ((d->flags & DCL_F_LAZY) && cx->options->language_mode < 6) return;
    const Dcl *type = dcl_is_in_code(d) ? NULL : dcl_nominal(cx, d);
    const GenSig *sig = NULL, *type_sig = NULL;
    (void)dcl_sig(cx, d, &sig);
    if (type) (void)dcl_sig(cx, type, &type_sig);
    const DclSendable sendable = dcl_sendable(cx, dcl_type(cx, d), sig);
    /* A non-local `nonisolated let` of Sendable type is valid regardless of whether the enclosing type is Sendable. */
    if ((d->flags & DCL_F_LET) && !dcl_is_in_code(d) && sendable.answer == TY_YES) return;
    /* What belongs to a type that several may not share is free anyway. */
    const DclSendable whole = type ? dcl_sendable(cx, dcl_self_type(cx, type), type_sig) : (DclSendable){TY_YES, NULL};
    if (whole.answer == TY_NO) return;
    if (whole.answer == TY_CANNOT_TELL) {
        hold(c, race_type(cx, ONE_TREE, RACE_nonisolated_non_sendable, w->nonisolated_at, whole));
        return;
    }
    if (!(d->flags & DCL_F_LET)) {
        const bool own_copy = type && type->kind == DCL_STRUCT && !(d->flags & DCL_F_STATIC) && !hidden;
        if (!own_copy || sendable.answer == TY_NO) hold(c, race_error(cx, ONE_TREE, RACE_nonisolated_mutable_storage, w->nonisolated_at));
        else hold(c, race_type(cx, ONE_TREE, RACE_nonisolated_non_sendable, w->nonisolated_at, sendable));
        return;
    }
    if (dcl_is_in_code(d) && (sendable.answer == TY_YES || !race_counts(cx, RACE_nonisolated_non_sendable))) {
        hold(c, race_error(cx, ONE_TREE, RACE_nonisolated_local_var, w->nonisolated_at));
        return;
    }
    hold(c, race_type(cx, ONE_TREE, RACE_nonisolated_non_sendable, w->nonisolated_at, sendable));
}

/* ---- @Sendable on functions ---- */

static void check_sendable_func(Check *c, const Dcl *d, const DclIsoWords *w) {
    OneCx *cx = c->cx;
    const DclIso iso = dcl_isolation(cx, d);
    if (iso.kind == DCL_ISO_UNKNOWN) {
        hold(c, race_unknown(cx, ONE_TREE, RACE_sendable_isolated_sync_function, d->loc, "the isolation of a function is not known"));
        return;
    }
    if (on_actor(iso) && !(d->flags & DCL_F_ASYNC)) {
        hold(c, race_error(cx, ONE_TREE, RACE_sendable_isolated_sync_function, w->sendable_at));
        return;
    }
    const Dcl *type = d->flags & DCL_F_STATIC || dcl_is_local(d) ? NULL : dcl_nominal(cx, d);
    const GenSig *sig = NULL;
    if (!type) return;
    if (!dcl_sig(cx, d, &sig)) {
        hold(c, race_unknown(cx, ONE_TREE, RACE_nonsendable_instance_method, d->loc, "the signature of a function is not known"));
        return;
    }
    hold(c, race_type(cx, ONE_TREE, RACE_nonsendable_instance_method, w->sendable_at, dcl_sendable(cx, dcl_self_type(cx, type), sig)));
}

/* ---- Functions with `isolated` parameters, inits of actors ---- */

static void check_actor_type(Check *c, const DclParam *p, const GenSig *sig, SrcLoc loc) {
    OneCx *cx = c->cx;
    const Dcl *actor = dcl_known(cx, DCL_K_ACTOR);
    const Ty *t = p->type, *inner = ty_wrapped(cx, t);
    const Conf *conf;
    if (inner) t = inner;
    TyAnswer is = TY_NO;
    if (!actor || !ty_known(t)) is = TY_CANNOT_TELL;
    else if (t->kind != TY_EXIST) is = ty_conforms(cx, t, actor, sig, &conf);
    for (uint32_t i = 0; t->kind == TY_EXIST && is == TY_NO && i < t->as.exist.proto_count; i++) {
        DclList family;
        bool class_bound = false;
        if (t->as.exist.protos[i] == actor) is = TY_YES;
        else if (!dcl_proto_family(cx, t->as.exist.protos[i], &family, &class_bound)) is = TY_CANNOT_TELL;
        else for (uint32_t k = 0; k < family.count; k++) if (family.items[k] == actor) is = TY_YES;
    }
    if (is == TY_NO) hold(c, race_error(cx, ONE_TREE, RACE_isolated_parameter_not_actor, loc));
    else if (is != TY_YES) hold(c, race_unknown(cx, ONE_TREE, RACE_isolated_parameter_not_actor, loc, "it cannot be told if a type is an actor"));
}

static void check_isolated_params(Check *c, const Dcl *d, const DclIsoWords *w) {
    OneCx *cx = c->cx;
    const DclParam *params = NULL;
    uint32_t count = 0, found = 0;
    const GenSig *sig = NULL;
    const AstParam *written = NULL;
    uint32_t written_count = 0;
    if (d->kind != DCL_FUNC && d->kind != DCL_INIT && d->kind != DCL_SUBSCRIPT) return;
    if (!dcl_params(cx, d, &params, &count) || !dcl_sig(cx, d, &sig)) {
        hold(c, race_unknown(cx, ONE_TREE, RACE_isolated_parameter_duplicate, d->loc, "the parameters of a function are not known"));
        return;
    }
    if (!dcl_param_list(d, &written, &written_count)) written = NULL;
    for (uint32_t i = 0; i < count; i++) {
        if (!params[i].isolated) continue;
        check_actor_type(c, &params[i], sig, written && i < written_count && written[i].type ? written[i].type->loc : d->loc);
        if (++found == 2) hold(c, race_error(cx, ONE_TREE, RACE_isolated_parameter_duplicate, params[i].decl ? params[i].decl->loc : d->loc));
    }
    if (!found) return;
    if (w->actors) hold(c, race_error(cx, ONE_TREE, RACE_isolated_parameter_combined_global_actor_attr, d->loc));
    if (w->nonisolated) hold(c, race_error(cx, ONE_TREE, RACE_isolated_parameter_combined_nonisolated, d->loc));
}

/* ---- All declarations of the file ---- */

static void check(Check *c, const Dcl *d) {
    OneCx *cx = c->cx;
    DclIsoWords w;
    if (d->image || d->file != cx->file || (d->flags & DCL_F_IMPLICIT)) return;
    if (!dcl_iso_words(cx, d, &w)) {
        hold(c, race_unknown(cx, ONE_TREE, RACE_multiple_global_actors, d->loc, "an attribute is not known, which may be a global actor"));
        return;
    }
    if (w.actors > 1) hold(c, race_error(cx, ONE_TREE, RACE_multiple_global_actors, d->loc));
    else if (w.actors && w.nonisolated) hold(c, race_error(cx, ONE_TREE, RACE_actor_isolation_multiple_attr_2, d->loc));
    if (w.actors && d->kind == DCL_ACTOR) hold(c, race_error(cx, ONE_TREE, RACE_global_actor_on_actor_class, d->loc));
    if (w.nonisolated) check_nonisolated(c, d, &w);
    if (w.nonisolated && d->kind == DCL_INIT && !(d->flags & DCL_F_ASYNC) && dcl_nominal(cx, d) && dcl_nominal(cx, d)->kind == DCL_ACTOR)
        hold(c, race_error(cx, ONE_TREE, RACE_nonisolated_actor_sync_init, w.nonisolated_at));
    check_isolated_params(c, d, &w);
    if (w.sendable && (d->kind == DCL_FUNC || d->kind == DCL_INIT)) check_sendable_func(c, d, &w);
    check_override(c, d);
    check_superclass(c, d);
}

bool race_local(OneCx *cx, const Dcl *d) {
    Check c = {cx, true};
    check(&c, d);
    return c.ok;
}

static void check_members(Check *c, const Dcl *type) {
    DclList members;
    if (!dcl_members(c->cx, type, &members)) {
        hold(c, race_unknown(c->cx, ONE_TREE, RACE_multiple_global_actors, type->loc, "the members of a type are not known"));
        return;
    }
    for (uint32_t i = 0; i < members.count; i++) if (!dcl_is_type(members.items[i])) check(c, members.items[i]);
}

bool race_attributes(OneCx *cx, const TtFile *file) {
    Check c = {cx, true};
    DclList top;
    if (cx->file == ONE_NO_FILE) return true;
    if (!dcl_top_level(cx, cx->file, &top))
        return race_unknown(cx, ONE_TREE, RACE_multiple_global_actors, (SrcLoc){0}, "the declarations of a file are not known");
    for (uint32_t i = 0; i < top.count; i++) {
        if (!dcl_is_type(top.items[i])) check(&c, top.items[i]);
        if (top.items[i]->kind == DCL_EXTENSION || top.items[i]->kind == DCL_PROTOCOL) check_members(&c, top.items[i]);
    }
    for (uint32_t i = 0; i < file->types.count; i++) {
        const Dcl *type = file->types.items[i];
        if (type->image || type->file != cx->file) continue;
        check(&c, type);
        check_members(&c, type);
    }
    return c.ok;
}
