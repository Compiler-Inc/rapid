/*
 * Cross-file lifetime check for dcl_note_named:
 * An AstType allocated in a per-file arena and noted via dcl_note_named during file 1
 * must never match an AstType at a reused address during file 2 of the same module.
 */
#include "check.h"
#include "dcl_in.h"

static bool img_named(OneCx *cx, void *ctx, const AstType *type, const Dcl **out) {
    (void)cx; (void)ctx; (void)type;
    *out = NULL;
    return true;
}

static bool img_sig(OneCx *cx, void *ctx, const Dcl *d, const GenSig **out) {
    (void)cx; (void)ctx; (void)d;
    *out = NULL;
    return true;
}

static const Dcl *make_type(OneCx *cx, DclMod *mod, uint32_t id, const char *name) {
    const Dcl like = {.kind = DCL_STRUCT, .name = sv_from_cstr(name), .parent = mod->dcl, .access = DCL_PUBLIC};
    DclRec *r = dcl_make_imported(cx, mod, id, &like);
    r->mod = mod;
    return &r->d;
}

int main(void) {
    static const DclImageOps ops = {.named = img_named, .sig = img_sig};
    OneCx *cx = one_test_cx("M");
    DclMod *mod = dcl_add_image(cx, "Lib", &ops, NULL);
    const Dcl *double_ty = make_type(cx, mod, 1, "Double");
    const Dcl *target_ty = make_type(cx, mod, 2, "Target");

    /* Per-file context 1 notes a temporary AstType pointing to Lib.Double. */
    Arena arena1;
    arena_init(&arena1, 4096);
    OneCx cx1 = {.arena = &arena1, .scratch = &arena1, .options = cx->options, .module = cx->module, .file = 0};
    AstType slot = {.kind = TYPE_NAMED, .as.named.name.name = sv_from_cstr("Double")};
    dcl_note_named(&cx1, &slot, double_ty);

    const Ty *first = dcl_resolve_open(&cx1, &slot, target_ty, NULL);
    CHECK(first && ty_decl(first) == double_ty);
    arena_free(&arena1);

    /* Per-file context 2 reuses the same AstType address for an unnoted lookup of Self. */
    Arena arena2;
    arena_init(&arena2, 4096);
    OneCx cx2 = {.arena = &arena2, .scratch = &arena2, .options = cx->options, .module = cx->module, .file = 1};
    slot = (AstType){.kind = TYPE_NAMED, .as.named.name.name = sv_from_cstr("Self")};

    const Ty *second = dcl_resolve_open(&cx2, &slot, target_ty, NULL);
    CHECK(second && ty_decl(second) == target_ty);
    arena_free(&arena2);

    one_test_cx_free(cx);
    return check_done("named lifetime across files");
}
