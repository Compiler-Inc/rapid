/*
 * Regression check for forward-declared C types qualified by a referencing module:
 * When the image maps `RefMod.FlatInner` directly to a nested type `OwnerMod.Outer.Inner`
 * (and `RefMod` itself has no type mapping, only names a module), resolving it must not
 * try to evaluate `RefMod` as a type.
 */
#include "check.h"
#include "dcl_in.h"

typedef struct Map {
    const AstType *from;
    const Dcl *to;
} Map;

typedef struct ImgCtx {
    const Map *maps;
    uint32_t count;
} ImgCtx;

static bool img_named(OneCx *cx, void *ctx, const AstType *type, const Dcl **out) {
    (void)cx;
    const ImgCtx *m = ctx;
    for (uint32_t i = 0; i < m->count; i++) {
        if (m->maps[i].from == type) { *out = m->maps[i].to; return true; }
    }
    *out = NULL;
    return true;
}

static bool img_sig(OneCx *cx, void *ctx, const Dcl *d, const GenSig **out) {
    (void)cx; (void)ctx; (void)d;
    *out = NULL;
    return true;
}

static const Dcl *make_class(OneCx *cx, DclMod *mod, const Dcl *parent, uint32_t id, const char *name) {
    const Dcl like = {.kind = DCL_CLASS, .name = sv_from_cstr(name), .parent = parent, .access = DCL_PUBLIC};
    DclRec *r = dcl_make_imported(cx, mod, id, &like);
    r->mod = mod;
    return &r->d;
}

int main(void) {
    Map maps[3];
    ImgCtx ictx = {.maps = maps, .count = 0};
    static const DclImageOps ops = {.named = img_named, .sig = img_sig};
    OneCx *cx = one_test_cx("M");
    DclMod *ref_mod = dcl_add_image(cx, "RefMod", &ops, &ictx);
    DclMod *owner_mod = dcl_add_image(cx, "OwnerMod", &ops, &ictx);
    const Dcl *host = make_class(cx, ref_mod, ref_mod->dcl, 1, "Host");
    const Dcl *outer = make_class(cx, owner_mod, owner_mod->dcl, 2, "Outer");
    const Dcl *inner = make_class(cx, owner_mod, outer, 3, "Inner");

    /* Case 1: RefMod.FlatInner mapped directly to OwnerMod.Outer.Inner; RefMod is unmapped. */
    AstType mod_base = {.kind = TYPE_NAMED, .as.named.name.name = sv_from_cstr("RefMod")};
    AstType fwd = {.kind = TYPE_NAMED, .as.named.base = &mod_base, .as.named.name.name = sv_from_cstr("FlatInner")};
    maps[ictx.count++] = (Map){&fwd, inner};

    const Ty *resolved = dcl_resolve_open(cx, &fwd, host, NULL);
    CHECK(resolved && ty_known(resolved) && ty_decl(resolved) == inner);

    /* Case 2: Outer.Inner where Outer IS mapped as a type still resolves cleanly. */
    AstType outer_base = {.kind = TYPE_NAMED, .as.named.name.name = sv_from_cstr("Outer")};
    AstType qualified = {.kind = TYPE_NAMED, .as.named.base = &outer_base, .as.named.name.name = sv_from_cstr("Inner")};
    maps[ictx.count++] = (Map){&outer_base, outer};
    maps[ictx.count++] = (Map){&qualified, inner};

    const Ty *resolved2 = dcl_resolve_open(cx, &qualified, host, NULL);
    CHECK(resolved2 && ty_known(resolved2) && ty_decl(resolved2) == inner);

    one_test_cx_free(cx);
    return check_done("module-qualified nested image type");
}
