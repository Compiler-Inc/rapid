/* library_plain.c: conformances of the library in prelude.swift, which are read from an SDK image elsewhere. Only what a
 * type or protocol states itself, by plain names. */
#include "dcl.h"

static bool states(OneCx *cx, const Dcl *d, const Dcl *proto) {
    if (!d || !d->ast) return false;
    for (uint32_t i = 0; i < d->ast->as.type_decl.inherit_count; i++) {
        const AstType *t = d->ast->as.type_decl.inherits[i];
        if (t->kind != TYPE_NAMED) continue;
        const char *name = arena_copy_bytes(cx->arena, t->as.named.name.name.ptr, t->as.named.name.name.len);
        const Dcl *stated = dcl_find_type(cx, "Swift", name);
        if (!stated) stated = dcl_find_type(cx, "_Concurrency", name);
        if (stated && (stated == proto || states(cx, stated, proto))) return true;
    }
    return false;
}

bool dcl_image_conformance(OneCx *cx, const Dcl *type, const Dcl *proto, const Dcl **where, bool *implied,
                           bool *unavailable) {
    *where = states(cx, type, proto) ? type : NULL;
    *implied = *unavailable = false;
    return true;
}
