/*
 * image.c: which library type conforms to what. The library of this test is source, so the clauses of its types and
 * extensions say it.
 */
#include "dcl_in.h"

/* Whether `proto` is `from` or stands behind it. */
static bool reaches(OneCx *cx, const Dcl *from, const Dcl *proto) {
    const DclVec *protocols;
    const Ty *superclass;
    if (from == proto) return true;
    if (!dcl_heritage(cx, from, &protocols, &superclass)) return false;
    for (uint32_t i = 0; i < protocols->count; i++) if (reaches(cx, protocols->items[i], proto)) return true;
    return false;
}

bool dcl_image_conformance(OneCx *cx, const Dcl *type, const Dcl *proto, const Dcl **where, bool *implied, bool *unavailable) {
    DclTable *t = dcl_table(cx);
    *where = NULL;
    *implied = *unavailable = false;
    for (uint32_t i = 0; i < t->all.count; i++) {
        const Dcl *d = &t->all.items[i]->d;
        const DclVec *protocols;
        const Ty *superclass;
        if (!d->image || (d != type && (d->kind != DCL_EXTENSION || dcl_nominal(cx, d) != type))) continue;
        if (!dcl_heritage(cx, d, &protocols, &superclass)) return false;
        for (uint32_t k = 0; k < protocols->count; k++) {
            if (!reaches(cx, protocols->items[k], proto)) continue;
            *where = d;
            *implied = protocols->items[k] != proto;
            return true;
        }
    }
    return true;
}
