/*
 * types.c: world.c and interp.c of P08, and what is different here: types that cannot be copied, structs with a deinit,
 * and a trace that shows in which order things go away and not only which.
 */
#include "types.h"

#include "tl.h"

TlClass world_tl_class(OneCx *cx, const Ty *t, const GenSig *sig);
bool world_dcl_members(OneCx *cx, const Dcl *type, DclList *out);

#define tl_class world_tl_class
#define dcl_members world_dcl_members
#include "../P08/world.c"
#undef tl_class
#undef dcl_members

TlClass tl_class(OneCx *cx, const Ty *t, const GenSig *sig) {
    static const char *const names[] = {"Solo", "Quad", "Outer", "Mixed", "Trio2"};
    TlClass c = world_tl_class(cx, t, sig);
    for (size_t n = 0; ty_decl(t) && n < sizeof names / sizeof *names; n++) {
        if (!sv_eq_cstr(ty_decl(t)->name, names[n])) continue;
        c.copyable = c.trivial = false;
    }
    return c;
}

bool dcl_members(OneCx *cx, const Dcl *type, DclList *out) {
    if (type->kind != DCL_STRUCT) return world_dcl_members(cx, type, out);
    *out = (DclList){fake(type)->members, fake(type)->member_count};
    return true;
}

static const Ty *a_struct(World *w, const char *name, const char *fields, const Ty *const *types, bool deinit) {
    static const char *const letters[] = {"a", "b", "c", "d", "i", "o", "q", "r", "z"};
    const Dcl *d = add(DCL_STRUCT, name, w->module, 0, NULL);
    for (size_t n = 0; fields[n]; n++)
        for (size_t k = 0; k < sizeof letters / sizeof *letters; k++) if (*letters[k] == fields[n]) field(d, letters[k], types[n], false);
    if (deinit) add(DCL_DEINIT, "deinit", d, 0, NULL);
    return ty_nominal(w->cx, d, NULL, 0);
}

Types types_new(World *w) {
    Types t;
    t.Solo = a_struct(w, "Solo", "o", &w->Obj, true);
    t.Quad = a_struct(w, "Quad", "abcd", (const Ty *[]){t.Solo, t.Solo, t.Solo, t.Solo}, false);
    t.Outer = a_struct(w, "Outer", "qz", (const Ty *[]){t.Quad, t.Solo}, false);
    t.Mixed = a_struct(w, "Mixed", "airb", (const Ty *[]){t.Solo, w->Int64, w->Obj, t.Solo}, false);
    t.Trio = a_struct(w, "Trio2", "abc", (const Ty *[]){t.Solo, t.Solo, t.Solo}, true);
    return t;
}

/* The interpreter sorts what goes away between two calls; here the order is what we want to see. */
#define qsort(items, count, size, compare) ((void)(compare))
/* It does not know what takes the deinit off a value; the object is the same. */
#define IR_MOVE_VALUE_OP IR_MOVE_VALUE_OP: case IR_DROP_DEINIT_OP
#include "../P08/interp.c"
