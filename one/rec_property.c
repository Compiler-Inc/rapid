/*
 * rec_property.c: which properties and subscripts of a file have a descriptor, by which key paths of other modules find
 * them. How one is written is in rec_keypath.c.
 */
#include "em_internal.h"
#include "keypath.h"
#include "rec_property.h"

/* Whether code of another module may use the getter: then its key paths ask for the descriptor. That subclasses there name
 * it in their tables is not enough. */
static bool is_seen(OneCx *cx, const Dcl *getter, bool *out) {
    SymLink link;
    if (!sym_link_data(cx, getter, NULL, &link)) return false;
    *out = link.linkage == IR_PUBLIC;
    return true;
}

/* Whether any value of the type can be copied; conditions do not count. */
static TyAnswer some_are_copied(OneCx *cx, const Dcl *type) {
    const DclConf *const *confs;
    uint32_t count;
    if (!dcl_conformances(cx, type, &confs, &count)) return TY_CANNOT_TELL;
    for (uint32_t i = 0; i < count; i++) if (dcl_is_known(cx, confs[i]->proto, DCL_K_COPYABLE)) return TY_YES;
    return TY_NO;
}

/* A key path starts from a value that can be copied. */
static TyAnswer self_is_copied(OneCx *cx, const Dcl *d) {
    const Dcl *copyable = dcl_known(cx, DCL_K_COPYABLE), *type = dcl_nominal(cx, d);
    const Ty *self = d->flags & DCL_F_STATIC || !type ? NULL : dcl_self_type(cx, d->parent);
    const GenSig *sig;
    const Conf *how;
    /* A protocol extension can be used on a copyable conformer even if Self need not be copyable. */
    if (!self || type->kind == DCL_PROTOCOL || !(type->flags & DCL_F_NONCOPYABLE)) return TY_YES;
    if (!copyable || !ty_known(self) || !dcl_sig(cx, d, &sig)) return TY_CANNOT_TELL;
    const TyAnswer here = ty_conforms(cx, self, copyable, sig, &how);
    return here == TY_NO ? some_are_copied(cx, type) : here;
}

/* A key path reads its value by copying it, and the instance is not changed by that. */
static bool one_property(EmModule *em, const Dcl *d) {
    OneCx *cx = em->cx;
    DclStorage st;
    if (d->flags & DCL_F_OVERRIDE) return true;
    if (!dcl_storage(cx, d, &st))
        return one_refuse(cx, ONE_DATA, ONE_WHY_UNKNOWN, ONE_CAP_BASE, d->loc, "it is not known how a property is stored");
    if (!(st.entry_points >> DCL_GET & 1u) || st.get_mutating) return true;
    if (d->flags & DCL_F_STATIC && st.stored && d->parent->kind == DCL_EXTENSION) return true;
    const Dcl *getter = dcl_accessor(cx, d, DCL_GET);
    if (!getter) return one_refuse(cx, ONE_DATA, ONE_WHY_UNKNOWN, ONE_CAP_BASE, d->loc, "the getter of a property is not known");
    bool seen;
    if (!is_seen(cx, getter, &seen)) return one_refuse(cx, ONE_DATA, ONE_WHY_UNKNOWN, ONE_CAP_BASE, d->loc, "who may see the getter of a property is not known");
    if (!seen) return true;
    const Dcl *copyable = dcl_known(cx, DCL_K_COPYABLE);
    const Ty *type = dcl_type(cx, d);
    const GenSig *sig;
    const Conf *how;
    if (d->kind == DCL_SUBSCRIPT && ty_is(type, TY_FUNC)) type = type->as.func.result;
    TyAnswer copied = copyable && ty_known(type) && dcl_sig(cx, d, &sig) ? ty_conforms(cx, type, copyable, sig, &how) : TY_CANNOT_TELL;
    if (copied == TY_YES) copied = self_is_copied(cx, d);
    if (copied == TY_CANNOT_TELL)
        return one_refuse(cx, ONE_DATA, ONE_WHY_UNKNOWN, ONE_CAP_BASE, d->loc, "it is not known whether a property can be copied");
    return copied != TY_YES || rec_property_descriptor(em, d, d->loc);
}

static bool those_in(EmModule *em, const Dcl *type_or_ext) {
    DclList members;
    if (!dcl_members(em->cx, type_or_ext, &members))
        return one_refuse(em->cx, ONE_DATA, ONE_WHY_UNKNOWN, ONE_CAP_BASE, type_or_ext->loc, "the members of a type are not known");
    bool ok = true;
    for (uint32_t i = 0; i < members.count; i++) {
        const Dcl *d = members.items[i];
        if (dcl_is_type(d)) ok = those_in(em, d) && ok;
        else if ((d->kind == DCL_VAR || d->kind == DCL_SUBSCRIPT) && type_or_ext->kind != DCL_PROTOCOL) ok = one_property(em, d) && ok;
    }
    return ok;
}

bool rec_properties(EmModule *em) {
    DclList list;
    if (!dcl_top_level(em->cx, em->cx->file, &list)) return true;       /* said before */
    bool ok = true;
    for (uint32_t i = 0; i < list.count; i++)
        if (dcl_is_type(list.items[i]) || list.items[i]->kind == DCL_EXTENSION) ok = those_in(em, list.items[i]) && ok;
    return ok;
}
