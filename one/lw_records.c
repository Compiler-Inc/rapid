/*
 * lw_records.c: asks for the records that other files and the runtime look for. Nobody in the file needs them.
 */
#include "lw.h"
#include "rq.h"

static bool has_witness_table(OneCx *cx, const Dcl *proto) {
    return !(proto->flags & (DCL_F_MARKER | DCL_F_OBJC)) && !dcl_foreign(cx, proto);
}

/* The conformances that `where`, a type or an extension, states. */
static bool conformances(OneCx *cx, const Dcl *where) {
    const Dcl *type = where->kind == DCL_EXTENSION ? dcl_nominal(cx, where) : where;
    const DclConf *const *list;
    uint32_t count;
    if (type && type->kind == DCL_PROTOCOL) return true;
    if (!type || !dcl_conformances(cx, type, &list, &count))
        return one_refuse(cx, ONE_LOWER, ONE_WHY_UNKNOWN, ONE_CAP_PROTOCOLS, where->loc, "the conformances of a type are not known");
    bool ok = true;
    for (uint32_t i = 0; i < count; i++)
        if (list[i]->where == where && has_witness_table(cx, list[i]->proto)) ok = rq_witness_table(cx, list[i], where->loc) && ok;
    return ok;
}

/* What is behind a `some` result. Within the file only the runtime asks for it, and where it does, so does the code. */
static bool opaque_results(OneCx *cx, const Dcl *d) {
    SymLink link;
    if (!dcl_opaque_count(cx, d)) return true;
    if (!sym_link_data(cx, d, NULL, &link))
        return one_refuse(cx, ONE_LOWER, ONE_WHY_UNKNOWN, ONE_CAP_OPAQUE, d->loc, "who can see an opaque result is not known");
    return link.linkage == IR_PRIVATE || rq_opaque_descriptor(cx, d, 0, d->loc);
}

/* Local types are not among the members of anything; they are in TtFile.types. */
static bool records(OneCx *cx, const Dcl *d) {
    DclList list;
    if (d->kind == DCL_PROTOCOL) return !has_witness_table(cx, d) || rq_protocol(cx, d, d->loc);
    if (d->kind == DCL_FUNC || d->kind == DCL_VAR || d->kind == DCL_SUBSCRIPT) return opaque_results(cx, d);
    if (d->kind != DCL_EXTENSION && !dcl_is_type(d)) return true;
    bool ok = dcl_is_local(d) || conformances(cx, d);
    if (!dcl_members(cx, d, &list)) return false;            /* refused when its bodies were looked for */
    for (uint32_t i = 0; i < list.count; i++) ok = records(cx, list.items[i]) && ok;
    return ok;
}

bool lw_records_of_file(OneCx *cx, const TtFile *file) {
    DclList top;
    if (!dcl_top_level(cx, cx->file, &top)) return false;    /* refused in outside_of_types */
    bool ok = true;
    for (uint32_t i = 0; i < top.count; i++) ok = records(cx, top.items[i]) && ok;
    return lw_records_of_types(cx, file) && ok;
}

bool lw_records_of_types(OneCx *cx, const TtFile *file) {
    bool ok = true;
    for (uint32_t i = 0; i < file->types.count; i++) {
        const Dcl *d = file->types.items[i];
        if (dcl_is_local(d)) ok = (d->kind == DCL_PROTOCOL ? records(cx, d) : conformances(cx, d)) && ok;
    }
    return ok;
}
