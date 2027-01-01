/* race_decl.c: data races that a declaration alone shows. See race.h. */
#include "race.h"

#include "dcl_in.h"
#include "tt_priv.h"

typedef struct Check {
    OneCx *cx;
    bool ok;
} Check;

static void hold(Check *c, bool ok) { c->ok = c->ok && ok; }

/* ---- Globals and statics ---- */

/* Everything that runs can reach them. Fine are those of a global actor, constants that are Sendable, and what is
 * `nonisolated(unsafe)`. */
static void check_global(Check *c, const Dcl *d) {
    DclStorage s;
    if (d->image || dcl_is_unsafe(d)) return;
    if (!dcl_storage(c->cx, d, &s)) {
        hold(c, race_unknown(c->cx, ONE_TREE, RACE_shared_mutable_state_decl, d->loc, "the storage of a global is not known"));
        return;
    }
    if (!s.stored) return;
    const DclIso iso = dcl_isolation(c->cx, d);
    if (iso.kind == DCL_ISO_GLOBAL_ACTOR) return;
    if (iso.kind == DCL_ISO_UNKNOWN) {
        hold(c, race_unknown(c->cx, ONE_TREE, RACE_shared_mutable_state_decl, d->loc, "the isolation of a global is not known"));
        return;
    }
    if (!(d->flags & DCL_F_LET)) hold(c, race_error(c->cx, ONE_TREE, RACE_shared_mutable_state_decl, d->loc));
    else {
        const GenSig *sig = NULL;
        (void)dcl_sig(c->cx, d, &sig);
        hold(c, race_type(c->cx, ONE_TREE, RACE_shared_immutable_state_decl, d->loc, dcl_sendable(c->cx, dcl_type(c->cx, d), sig)));
    }
}

/* ---- Types that state Sendable ---- */

/* False: a class that can change is wrong as a whole, the rest of it is not looked at. */
static bool check_part(Check *c, const Dcl *type, const Dcl *part, const GenSig *sig) {
    if (type->kind != DCL_ENUM) {
        const DclIso iso = dcl_isolation(c->cx, part);
        /* An actor guards a property of an object; of a struct everybody has a copy (measured). */
        if (dcl_is_unsafe(part) || (iso.kind == DCL_ISO_GLOBAL_ACTOR && type->kind == DCL_CLASS)) return true;
        if (iso.kind == DCL_ISO_UNKNOWN) {
            hold(c, race_unknown(c->cx, ONE_TREE, RACE_non_concurrent_type_member, part->loc, "the isolation of a property is not known"));
            return true;
        }
        if (type->kind == DCL_CLASS && !(part->flags & DCL_F_LET)) {
            hold(c, race_error(c->cx, ONE_TREE, RACE_concurrent_value_class_mutable_property, part->loc));
            return false;
        }
    }
    if (part->ast && (part->ast->mods & MOD_NONISOLATED) && (part->flags & DCL_F_LET)) return true;     /* race_attrs.c judges it */
    const Ty *of = ty_of_member(c->cx, dcl_self_type(c->cx, type), part, sig);
    if (!of && type->kind == DCL_ENUM) return true;                           /* a case without a payload */
    hold(c, race_type(c->cx, ONE_TREE, RACE_non_concurrent_type_member, part->loc, dcl_sendable(c->cx, of, sig)));
    return true;
}

/* A class has to be final and stands alone, or below NSObject. */
static bool class_can(Check *c, const Dcl *type, const GenSig *sig) {
    if (!(type->flags & DCL_F_FINAL)) return race_error(c->cx, ONE_TREE, RACE_concurrent_value_nonfinal_class, type->loc);
    const Ty *up = NULL;
    if (!dcl_superclass(c->cx, type, &up))
        return race_unknown(c->cx, ONE_TREE, RACE_concurrent_value_nonsendable_superclass, type->loc, "the superclass is not known");
    if (!up || ty_decl(up) == dcl_known(c->cx, DCL_K_NSOBJECT)) return true;
    const DclSendable above = dcl_sendable(c->cx, up, sig);
    if (above.answer == TY_YES) return true;
    if (above.answer == TY_CANNOT_TELL)
        return race_unknown(c->cx, ONE_TREE, RACE_concurrent_value_nonsendable_superclass, type->loc, "it cannot be told if the superclass is Sendable");
    return race_error(c->cx, ONE_TREE, RACE_concurrent_value_nonsendable_superclass, type->loc);
}

/* It is only a warning if the promise comes from Error alone. */
static TyAnswer comes_from_error(OneCx *cx, const Dcl *type, const DclConf *sendable) {
    if (!sendable->implied) return TY_NO;
    const DclConf *error = NULL;
    const Dcl *proto = dcl_known(cx, DCL_K_ERROR);
    if (!proto || !dcl_find_conformance(cx, type, proto, &error)) return TY_CANNOT_TELL;
    return error ? TY_YES : TY_NO;
}

/* A class outside of any actor, below one that belongs to an actor and is Sendable by that: so is this one. */
static bool below_actor(OneCx *cx, const Dcl *type) {
    const Ty *up = NULL;
    return type->kind == DCL_CLASS && dcl_superclass(cx, type, &up) && up && dcl_isolation(cx, type).kind == DCL_ISO_NONE &&
           dcl_isolation(cx, ty_decl(up)).kind == DCL_ISO_GLOBAL_ACTOR;
}

static void check_parts(Check *c, const Dcl *type, const GenSig *sig) {
    DclList parts;
    if (type->kind == DCL_CLASS) hold(c, class_can(c, type, sig));
    if (!(type->kind == DCL_ENUM ? dcl_cases(c->cx, type, &parts) : dcl_fields(c->cx, type, &parts))) {
        hold(c, race_unknown(c->cx, ONE_TREE, RACE_non_concurrent_type_member, type->loc, "the parts of a type are not known"));
        return;
    }
    for (uint32_t i = 0; i < parts.count; i++) if (!check_part(c, type, parts.items[i], sig)) return;
}

/* ---- Inits that nobody wrote ---- */

/* Does the type have an init of its own that sets its properties and that nobody wrote? */
static bool has_unwritten_init(OneCx *cx, const Dcl *type, bool *has) {
    DclList members;
    *has = false;
    if (!dcl_members(cx, type, &members)) return false;
    for (uint32_t i = 0; i < members.count; i++) {
        const Dcl *d = members.items[i];
        const DclFacts *facts = d->kind == DCL_INIT && (d->flags & DCL_F_IMPLICIT) ? dcl_rec(d)->facts : NULL;
        *has |= d->kind == DCL_INIT && (d->flags & DCL_F_IMPLICIT) && !(facts && facts->base_init);
    }
    return true;
}

/* Such an init runs where the type belongs. A property of another actor is in its way if its value cannot go from one to the
 * other, or if making the value needs that actor (measured; an extension that adds an init changes nothing). */
static void check_unwritten_init(Check *c, const Dcl *type) {
    OneCx *cx = c->cx;
    DclList fields;
    bool has;
    const GenSig *sig = NULL;
    if (type->kind != DCL_STRUCT && type->kind != DCL_CLASS) return;
    if (!has_unwritten_init(cx, type, &has) || (has && (!dcl_fields(cx, type, &fields) || !dcl_sig(cx, type, &sig)))) {
        hold(c, race_unknown(cx, ONE_TREE, RACE_conflicting_stored_property_isolation, type->loc, "the members of a type are not known"));
        return;
    }
    const DclIso own = dcl_isolation(cx, type);
    for (uint32_t i = 0; has && i < fields.count; i++) {
        const Dcl *field = fields.items[i];
        const DclIso iso = dcl_isolation(cx, field);
        if (iso.kind != DCL_ISO_GLOBAL_ACTOR || tt_iso_same(iso, own)) continue;
        TyAnswer hinders = dcl_sendable(cx, dcl_type(cx, field), sig).answer;
        hinders = hinders == TY_YES ? TY_NO : hinders == TY_NO ? TY_YES : hinders;
        if (hinders == TY_NO) hinders = tt_value_needs(cx, field, iso);
        if (hinders == TY_NO) continue;
        if (hinders == TY_YES) hold(c, race_error(cx, ONE_TREE, RACE_conflicting_stored_property_isolation, type->loc));
        else hold(c, race_unknown(cx, ONE_TREE, RACE_conflicting_stored_property_isolation, field->loc, "it cannot be told if the initial value of a property needs its actor"));
        return;
    }
}

static void check_type(Check *c, const Dcl *type) {
    OneCx *cx = c->cx;
    if (type->image || type->file != cx->file || (type->kind != DCL_STRUCT && type->kind != DCL_ENUM && type->kind != DCL_CLASS)) return;
    check_unwritten_init(c, type);
    const DclConf *const *all = NULL, *conf = NULL;
    uint32_t count = 0;
    if (!dcl_conformances(cx, type, &all, &count)) {
        hold(c, race_unknown(cx, ONE_TREE, RACE_non_concurrent_type_member, type->loc, "the conformances of a type are not known"));
        return;
    }
    const Dcl *sendable = dcl_known(cx, DCL_K_SENDABLE);
    for (uint32_t i = 0; i < count; i++) if (all[i]->proto == sendable) conf = all[i];
    if (below_actor(cx, type)) {                                         /* @unchecked changes nothing there */
        const GenSig *sig = NULL;
        if (dcl_sig(cx, type, &sig)) check_parts(c, type, sig);
        else hold(c, race_unknown(cx, ONE_TREE, RACE_non_concurrent_type_member, type->loc, "the signature of a type is not known"));
        return;
    }
    if (!conf || conf->unchecked || conf->unavailable) return;
    /* Stated a second time below a class that conforms already, it is that conformance, and was judged there (measured). */
    const Ty *up = NULL;
    const DclConf *inherited = NULL;
    if (type->kind == DCL_CLASS && dcl_superclass(cx, type, &up) && up && ty_decl(up) &&
        dcl_find_conformance(cx, ty_decl(up), sendable, &inherited) && inherited && !inherited->unavailable) return;
    const DclIso iso = dcl_isolation(cx, type);
    if (iso.kind == DCL_ISO_GLOBAL_ACTOR) return;                        /* the actor guards what is in it */
    const TyAnswer from_error = comes_from_error(cx, type, conf);
    if (from_error == TY_YES) return;
    if (from_error == TY_CANNOT_TELL || iso.kind == DCL_ISO_UNKNOWN) {
        hold(c, race_unknown(cx, ONE_TREE, RACE_non_concurrent_type_member, type->loc, "what makes a type Sendable is not known"));
        return;
    }
    if (conf->where->file != type->file) hold(c, race_error(cx, ONE_TREE, RACE_concurrent_value_outside_source_file, type->loc));
    check_parts(c, type, conf->sig);
}

bool race_declarations(OneCx *cx, const TtFile *file) {
    Check c = {cx, true};
    if (cx->options->language_mode < 6) return true;
    for (uint32_t i = 0; i < file->globals.count; i++) {
        const TtGlobal *g = &file->globals.items[i];
        for (uint32_t k = 0; k < g->var_count; k++) check_global(&c, g->vars[k]);
    }
    for (uint32_t i = 0; i < file->types.count; i++) check_type(&c, file->types.items[i]);
    return c.ok;
}
