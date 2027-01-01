/*
 * test_wave19d.c — Verification suite for Wave-19D UIKit/ObjC subclass codegen.
 *
 * Modes:
 *   --mode unit                 Verify descriptors, mangling, flags, offsets, legacy compat, edge errors.
 *   --mode ios-sim --out <obj>  Emit Wave19DMod.o (iOS Simulator arm64) with UIView, UIViewController,
 *                               UICollectionViewCell, UITableViewCell, and NSObject subclasses.
 *   --mode macos-rt --out <obj> Emit Wave19DMacMod.o (macOS arm64) for host differential/runtime checks.
 */
#include "../src/codegen_abi.h"
#include "../src/codegen_objc.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_pass = 0;
static int g_fail = 0;

static void check(int cond, const char *msg) {
    if (cond) {
        g_pass++;
    } else {
        g_fail++;
        fprintf(stderr, "FAIL: %s\n", msg);
    }
}

static uint32_t read_u32_le(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int find_sym_idx(const MeBuilder *m, const char *name) {
    return me_find_sym((MeBuilder *)m, name);
}

static uint32_t read_sym_u32(const MeBuilder *m, const char *sym, size_t off) {
    int idx = find_sym_idx(m, sym);
    if (idx < 0) return 0xDEADBEEFu;
    const MeSym *s = &m->syms[idx];
    if (s->sec_idx < 0) return 0xDEADBEEFu;
    const MeSec *sec = &m->secs[s->sec_idx];
    if (s->sec_off + off + 4 > sec->len) return 0xDEADBEEFu;
    return read_u32_le(sec->data + s->sec_off + off);
}

static uint64_t read_sym_u64(const MeBuilder *m, const char *sym, size_t off) {
    int idx = find_sym_idx(m, sym);
    if (idx < 0) return 0xDEADBEEFDEADBEEFULL;
    const MeSym *s = &m->syms[idx];
    if (s->sec_idx < 0) return 0xDEADBEEFDEADBEEFULL;
    const MeSec *sec = &m->secs[s->sec_idx];
    if (s->sec_off + off + 8 > sec->len) return 0xDEADBEEFDEADBEEFULL;
    uint32_t lo = read_u32_le(sec->data + s->sec_off + off);
    uint32_t hi = read_u32_le(sec->data + s->sec_off + off + 4);
    return (uint64_t)lo | ((uint64_t)hi << 32);
}

/* Tracks layoutSubviews / viewDidLoad / prepareForReuse invocation count via ivar `overrideHits` (index 0). */
static void cb_bump_first_int_ivar(CgObjcCtx *ctx, const CgObjcClassDesc *cls,
                                   const char *cls_meta_sym, void *user_ctx) {
    (void)cls_meta_sym;
    const char *ivar_name = (const char *)user_ctx;
    char wvd[CG_SYM_CAP];
    CgObjcIvarSpec tmp;
    memset(&tmp, 0, sizeof(tmp));
    tmp.name = ivar_name;
    tmp.kind = CGOBJC_IVAR_INT;
    cg_objc_format_ivar_wvd_typed(ctx, cls->name, &tmp, wvd, sizeof(wvd));
    MeBuilder *m = &ctx->mod->me;
    int t = ctx->mod->secs.text;
    me_emit_adrp(m, t, 8, wvd);
    me_emit_ldr_pageoff64(m, t, 8, 8, wvd);
    me_emit_u32(m, t, 0xF8686A89u); /* ldr x9, [x20, x8] */
    me_emit_u32(m, t, me_add_imm(9, 9, 1));
    me_emit_u32(m, t, 0xF8286A89u); /* str x9, [x20, x8] */
}

/* Adds a fresh UILabel subview inside viewDidLoad after [super viewDidLoad]. */
static void cb_vc_did_load(CgObjcCtx *ctx, const CgObjcClassDesc *cls,
                           const char *cls_meta_sym, void *user_ctx) {
    (void)user_ctx;
    cb_bump_first_int_ivar(ctx, cls, cls_meta_sym, "overrideHits");
    MeBuilder *m = &ctx->mod->me;
    int t = ctx->mod->secs.text;
    /* self is in [sp+0] and x20; preserve across calls via [sp+0]. */
    me_emit_u32(m, t, me_mov_x(0, 20));
    cg_objc_emit_msgsend(ctx, "view");
    cg_objc_emit_retain_autoreleased(ctx);
    me_emit_u32(m, t, me_str_x_imm(0, 31, 8));
    /* UIColor background */
    cg_objc_emit_uicolor_rgba(ctx, 0.08, 0.12, 0.22, 1.0);
    me_emit_u32(m, t, me_str_x_imm(0, 31, 16));
    me_emit_u32(m, t, me_ldr_x_imm(19, 31, 8));
    cg_objc_emit_set_bg_color(ctx, 19, 0);
    me_emit_u32(m, t, me_ldr_x_imm(0, 31, 16));
    cg_objc_emit_release(ctx, 0);
    /* Create UILabel and addSubview */
    cg_objc_emit_alloc_init(ctx, "UILabel");
    me_emit_u32(m, t, me_str_x_imm(0, 31, 16));
    me_emit_u32(m, t, me_mov_x(19, 0));
    cg_objc_emit_set_frame(ctx, 19, 20.0, 80.0, 260.0, 44.0);
    me_emit_u32(m, t, me_ldr_x_imm(19, 31, 8));
    me_emit_u32(m, t, me_ldr_x_imm(20, 31, 16));
    cg_objc_emit_add_subview(ctx, 19, 20);
    /* Save label into self.titleLabel using objc_storeStrong (+0). */
    me_emit_u32(m, t, me_ldr_x_imm(19, 31, 0));
    me_emit_u32(m, t, me_ldr_x_imm(2, 31, 16));
    CgObjcIvarSpec tmp;
    memset(&tmp, 0, sizeof(tmp));
    tmp.name = "titleLabel";
    tmp.kind = CGOBJC_IVAR_OPT_OBJC_OBJ;
    tmp.objc_class_name = "UILabel";
    char wvd[CG_SYM_CAP];
    cg_objc_format_ivar_wvd_typed(ctx, cls->name, &tmp, wvd, sizeof(wvd));
    cg_objc_emit_store_strong(ctx, 19, wvd, 2);
    /* Release owned label & view */
    me_emit_u32(m, t, me_ldr_x_imm(0, 31, 16));
    cg_objc_emit_release(ctx, 0);
    me_emit_u32(m, t, me_ldr_x_imm(0, 31, 8));
    cg_objc_emit_release(ctx, 0);
}

static bool emit_all_subclasses(CgModule *mod, CgObjcCtx *ob, bool ios_mode) {
    /* 1. W19CardView: UIView */
    CgObjcClassSpec card;
    memset(&card, 0, sizeof(card));
    card.name = "W19CardView";
    card.super_name = "UIView";
    card.is_public = true;
    card.emit_default_init = true;
    card.use_cxx_destruct = true;
    card.emit_objc_store_strong = true;
    card.emit_swift_typed_syms = true;
    card.emit_swift_vtable = true;

    card.ivars[0] = (CgObjcIvarSpec){
        .name = "overrideHits", .kind = CGOBJC_IVAR_INT, .is_var = true,
        .default_int = 0, .emit_objc_property = true
    };
    card.ivars[1] = (CgObjcIvarSpec){
        .name = "count", .kind = CGOBJC_IVAR_INT, .is_var = true,
        .default_int = 7, .emit_objc_property = true
    };
    card.ivars[2] = (CgObjcIvarSpec){
        .name = "active", .kind = CGOBJC_IVAR_BOOL, .is_var = true,
        .default_int = 1, .emit_objc_property = true
    };
    card.ivars[3] = (CgObjcIvarSpec){
        .name = "ratio", .kind = CGOBJC_IVAR_DOUBLE, .is_var = true,
        .default_double = 2.5, .emit_objc_property = true
    };
    card.ivars[4] = (CgObjcIvarSpec){
        .name = "pad", .kind = CGOBJC_IVAR_CGFLOAT, .is_var = true,
        .default_double = 12.0, .emit_objc_property = true
    };
    card.ivars[5] = (CgObjcIvarSpec){
        .name = "title", .kind = CGOBJC_IVAR_SWIFT_STR, .is_var = true,
        .default_str = "default-card-title-heap-string!", .emit_objc_property = true
    };
    card.ivars[6] = (CgObjcIvarSpec){
        .name = "optCount", .kind = CGOBJC_IVAR_OPT_INT, .is_var = true,
        .default_is_nil = true
    };
    card.ivars[7] = (CgObjcIvarSpec){
        .name = "optFlag", .kind = CGOBJC_IVAR_OPT_BOOL, .is_var = true,
        .default_is_nil = true
    };
    card.ivars[8] = (CgObjcIvarSpec){
        .name = "optRatio", .kind = CGOBJC_IVAR_OPT_DOUBLE, .is_var = true,
        .default_double = 3.25, .default_is_nil = false
    };
    card.ivars[9] = (CgObjcIvarSpec){
        .name = "optPad", .kind = CGOBJC_IVAR_OPT_CGFLOAT, .is_var = true,
        .default_is_nil = true
    };
    card.ivars[10] = (CgObjcIvarSpec){
        .name = "optNote", .kind = CGOBJC_IVAR_OPT_SWIFT_STR, .is_var = true,
        .default_is_nil = true, .emit_objc_property = true
    };
    card.ivars[11] = (CgObjcIvarSpec){
        .name = "titleLabel", .kind = CGOBJC_IVAR_OPT_OBJC_OBJ, .is_var = true,
        .objc_class_name = "UILabel", .default_is_nil = true, .emit_objc_property = true
    };
    card.ivars[12] = (CgObjcIvarSpec){
        .name = "stackView", .kind = CGOBJC_IVAR_OPT_OBJC_OBJ, .is_var = true,
        .objc_class_name = "UIStackView", .default_is_nil = true, .emit_objc_property = true
    };
    card.ivars[13] = (CgObjcIvarSpec){
        .name = "actionButton", .kind = CGOBJC_IVAR_OPT_OBJC_OBJ, .is_var = true,
        .objc_class_name = "UIButton", .default_is_nil = true, .emit_objc_property = true
    };
    card.nivars = 14;

    /* init(frame:), init?(coder:), init(count:title:label:) */
    card.inits[0].kind = CGOBJC_INIT_FRAME;
    card.inits[0].is_public = true;
    card.inits[0].is_override = true;

    card.inits[1].kind = CGOBJC_INIT_CODER;
    card.inits[1].is_public = true;
    card.inits[1].is_failable = true;

    card.inits[2].kind = CGOBJC_INIT_CUSTOM;
    card.inits[2].is_public = true;
    card.inits[2].nparams = 3;
    card.inits[2].params[0] = (CgObjcInitParam){ .label = "count", .kind = CGOBJC_IVAR_INT, .target_ivar_idx = 1 };
    card.inits[2].params[1] = (CgObjcInitParam){ .label = "title", .kind = CGOBJC_IVAR_SWIFT_STR, .target_ivar_idx = 5 };
    card.inits[2].params[2] = (CgObjcInitParam){ .label = "label", .kind = CGOBJC_IVAR_OPT_OBJC_OBJ, .objc_class_name = "UILabel", .target_ivar_idx = 11 };
    card.ninits = 3;

    card.overrides[0] = (CgObjcOverrideDesc){ "layoutSubviews", cb_bump_first_int_ivar, (void *)"overrideHits" };
    card.noverrides = 1;

    char card_meta[CG_SYM_CAP], card_ma[CG_SYM_CAP], card_mn[CG_SYM_CAP];
    if (!cg_objc_emit_class_ex(ob, &card, card_meta, sizeof(card_meta),
                               card_ma, sizeof(card_ma), card_mn, sizeof(card_mn))) {
        return false;
    }

    /* 2. W19ScreenVC: UIViewController */
    CgObjcClassSpec vc;
    memset(&vc, 0, sizeof(vc));
    vc.name = "W19ScreenVC";
    vc.super_name = "UIViewController";
    vc.is_public = true;
    vc.emit_default_init = true;
    vc.use_cxx_destruct = true;
    vc.emit_objc_store_strong = true;
    vc.emit_swift_typed_syms = true;
    vc.emit_swift_vtable = true;
    vc.ivars[0] = (CgObjcIvarSpec){ .name = "overrideHits", .kind = CGOBJC_IVAR_INT, .is_var = true, .emit_objc_property = true };
    vc.ivars[1] = (CgObjcIvarSpec){ .name = "heading", .kind = CGOBJC_IVAR_SWIFT_STR, .is_var = true, .default_str = "Loaded", .emit_objc_property = true };
    vc.ivars[2] = (CgObjcIvarSpec){ .name = "titleLabel", .kind = CGOBJC_IVAR_OPT_OBJC_OBJ, .is_var = true, .objc_class_name = "UILabel", .default_is_nil = true, .emit_objc_property = true };
    vc.ivars[3] = (CgObjcIvarSpec){ .name = "bodyStack", .kind = CGOBJC_IVAR_OPT_OBJC_OBJ, .is_var = true, .objc_class_name = "UIStackView", .default_is_nil = true, .emit_objc_property = true };
    vc.ivars[4] = (CgObjcIvarSpec){ .name = "ctaButton", .kind = CGOBJC_IVAR_OPT_OBJC_OBJ, .is_var = true, .objc_class_name = "UIButton", .default_is_nil = true, .emit_objc_property = true };
    vc.nivars = 5;
    vc.inits[0].kind = CGOBJC_INIT_CODER;
    vc.inits[0].is_public = true;
    vc.inits[0].is_failable = true;
    vc.ninits = 1;
    vc.overrides[0] = (CgObjcOverrideDesc){ "viewDidLoad", ios_mode ? cb_vc_did_load : cb_bump_first_int_ivar, (void *)"overrideHits" };
    vc.noverrides = 1;
    if (!cg_objc_emit_class_ex(ob, &vc, NULL, 0, NULL, 0, NULL, 0)) return false;

    /* 3. W19GridCell: UICollectionViewCell */
    CgObjcClassSpec cell;
    memset(&cell, 0, sizeof(cell));
    cell.name = "W19GridCell";
    cell.super_name = "UICollectionViewCell";
    cell.is_public = true;
    cell.emit_default_init = true;
    cell.use_cxx_destruct = true;
    cell.emit_swift_typed_syms = true;
    cell.emit_swift_vtable = true;
    cell.ivars[0] = (CgObjcIvarSpec){ .name = "overrideHits", .kind = CGOBJC_IVAR_INT, .is_var = true, .emit_objc_property = true };
    cell.ivars[1] = (CgObjcIvarSpec){ .name = "badge", .kind = CGOBJC_IVAR_OPT_SWIFT_STR, .is_var = true, .default_is_nil = true, .emit_objc_property = true };
    cell.ivars[2] = (CgObjcIvarSpec){ .name = "badgeLabel", .kind = CGOBJC_IVAR_OPT_OBJC_OBJ, .is_var = true, .objc_class_name = "UILabel", .default_is_nil = true, .emit_objc_property = true };
    cell.nivars = 3;
    cell.inits[0].kind = CGOBJC_INIT_FRAME;
    cell.inits[0].is_public = true;
    cell.inits[1].kind = CGOBJC_INIT_CODER;
    cell.inits[1].is_public = true;
    cell.inits[1].is_failable = true;
    cell.ninits = 2;
    cell.overrides[0] = (CgObjcOverrideDesc){ "prepareForReuse", cb_bump_first_int_ivar, (void *)"overrideHits" };
    cell.noverrides = 1;
    if (!cg_objc_emit_class_ex(ob, &cell, NULL, 0, NULL, 0, NULL, 0)) return false;

    /* 4. W19ListRow: UITableViewCell */
    CgObjcClassSpec row;
    memset(&row, 0, sizeof(row));
    row.name = "W19ListRow";
    row.super_name = "UITableViewCell";
    row.is_public = true;
    row.emit_default_init = true;
    row.use_cxx_destruct = true;
    row.emit_swift_typed_syms = true;
    row.emit_swift_vtable = true;
    row.ivars[0] = (CgObjcIvarSpec){ .name = "overrideHits", .kind = CGOBJC_IVAR_INT, .is_var = true, .emit_objc_property = true };
    row.ivars[1] = (CgObjcIvarSpec){ .name = "selectedFlag", .kind = CGOBJC_IVAR_BOOL, .is_var = true, .default_int = 0, .emit_objc_property = true };
    row.ivars[2] = (CgObjcIvarSpec){ .name = "caption", .kind = CGOBJC_IVAR_SWIFT_STR, .is_var = true, .default_str = "row", .emit_objc_property = true };
    row.ivars[3] = (CgObjcIvarSpec){ .name = "iconLabel", .kind = CGOBJC_IVAR_OPT_OBJC_OBJ, .is_var = true, .objc_class_name = "UILabel", .default_is_nil = true, .emit_objc_property = true };
    row.nivars = 4;
    row.inits[0].kind = CGOBJC_INIT_CODER;
    row.inits[0].is_public = true;
    row.inits[0].is_failable = true;
    row.ninits = 1;
    row.overrides[0] = (CgObjcOverrideDesc){ "prepareForReuse", cb_bump_first_int_ivar, (void *)"overrideHits" };
    row.noverrides = 1;
    if (!cg_objc_emit_class_ex(ob, &row, NULL, 0, NULL, 0, NULL, 0)) return false;

    /* 5. W19ModelObj: NSObject */
    CgObjcClassSpec model;
    memset(&model, 0, sizeof(model));
    model.name = "W19ModelObj";
    model.super_name = "NSObject";
    model.is_public = true;
    model.emit_default_init = true;
    model.use_cxx_destruct = true;
    model.emit_objc_store_strong = true;
    model.emit_swift_typed_syms = true;
    model.emit_swift_vtable = true;
    model.ivars[0] = (CgObjcIvarSpec){ .name = "id", .kind = CGOBJC_IVAR_INT, .is_var = true, .default_int = 42, .emit_objc_property = true };
    model.ivars[1] = (CgObjcIvarSpec){ .name = "enabled", .kind = CGOBJC_IVAR_BOOL, .is_var = true, .default_int = 1, .emit_objc_property = true };
    model.ivars[2] = (CgObjcIvarSpec){ .name = "weight", .kind = CGOBJC_IVAR_DOUBLE, .is_var = true, .default_double = 9.5, .emit_objc_property = true };
    model.ivars[3] = (CgObjcIvarSpec){ .name = "scale", .kind = CGOBJC_IVAR_CGFLOAT, .is_var = true, .default_double = 2.0, .emit_objc_property = true };
    model.ivars[4] = (CgObjcIvarSpec){ .name = "name", .kind = CGOBJC_IVAR_SWIFT_STR, .is_var = true, .default_str = "model-default-heap-string-12345!", .emit_objc_property = true };
    model.ivars[5] = (CgObjcIvarSpec){ .name = "optId", .kind = CGOBJC_IVAR_OPT_INT, .is_var = true, .default_is_nil = true };
    model.ivars[6] = (CgObjcIvarSpec){ .name = "optNote", .kind = CGOBJC_IVAR_OPT_SWIFT_STR, .is_var = true, .default_is_nil = true, .emit_objc_property = true };
    model.ivars[7] = (CgObjcIvarSpec){ .name = "tagObj", .kind = CGOBJC_IVAR_OPT_OBJC_OBJ, .is_var = true, .objc_class_name = "NSObject", .default_is_nil = true, .emit_objc_property = true };
    model.nivars = 8;
    model.inits[0].kind = CGOBJC_INIT_CUSTOM;
    model.inits[0].is_public = true;
    model.inits[0].nparams = 3;
    model.inits[0].params[0] = (CgObjcInitParam){ .label = "id", .kind = CGOBJC_IVAR_INT, .target_ivar_idx = 0 };
    model.inits[0].params[1] = (CgObjcInitParam){ .label = "name", .kind = CGOBJC_IVAR_SWIFT_STR, .target_ivar_idx = 4 };
    model.inits[0].params[2] = (CgObjcInitParam){ .label = "tagObj", .kind = CGOBJC_IVAR_OPT_OBJC_OBJ, .objc_class_name = "NSObject", .target_ivar_idx = 7 };
    model.inits[1].kind = CGOBJC_INIT_CUSTOM;
    model.inits[1].is_public = true;
    model.inits[1].nparams = 2;
    model.inits[1].params[0] = (CgObjcInitParam){ .label = "_", .kind = CGOBJC_IVAR_INT, .target_ivar_idx = 0 };
    model.inits[1].params[1] = (CgObjcInitParam){ .label = "weight", .kind = CGOBJC_IVAR_DOUBLE, .target_ivar_idx = 2 };
    model.ninits = 2;
    if (!cg_objc_emit_class_ex(ob, &model, NULL, 0, NULL, 0, NULL, 0)) return false;

    (void)mod;
    return true;
}

static bool emit_macos_rt_module(const char *out_path) {
    CgModule mod;
    CgObjcCtx ob;
    cg_mod_init(&mod, "Wave19DMacMod");
    cg_objc_init(&ob, &mod);

    CgObjcClassSpec m;
    memset(&m, 0, sizeof(m));
    m.name = "W19HostObj";
    m.super_name = "NSObject";
    m.is_public = true;
    m.emit_default_init = true;
    m.use_cxx_destruct = true;
    m.emit_objc_store_strong = true;
    m.emit_swift_typed_syms = true;
    m.emit_swift_vtable = true;
    m.ivars[0] = (CgObjcIvarSpec){ .name = "count", .kind = CGOBJC_IVAR_INT, .is_var = true, .default_int = 11, .emit_objc_property = true };
    m.ivars[1] = (CgObjcIvarSpec){ .name = "active", .kind = CGOBJC_IVAR_BOOL, .is_var = true, .default_int = 1, .emit_objc_property = true };
    m.ivars[2] = (CgObjcIvarSpec){ .name = "ratio", .kind = CGOBJC_IVAR_DOUBLE, .is_var = true, .default_double = 3.5, .emit_objc_property = true };
    m.ivars[3] = (CgObjcIvarSpec){ .name = "title", .kind = CGOBJC_IVAR_SWIFT_STR, .is_var = true, .default_str = "host-default-long-string-value!", .emit_objc_property = true };
    m.ivars[4] = (CgObjcIvarSpec){ .name = "optCount", .kind = CGOBJC_IVAR_OPT_INT, .is_var = true, .default_is_nil = true };
    m.ivars[5] = (CgObjcIvarSpec){ .name = "optBool", .kind = CGOBJC_IVAR_OPT_BOOL, .is_var = true, .default_is_nil = true };
    m.ivars[6] = (CgObjcIvarSpec){ .name = "optRatio", .kind = CGOBJC_IVAR_OPT_DOUBLE, .is_var = true, .default_double = 1.25, .default_is_nil = false };
    m.ivars[7] = (CgObjcIvarSpec){ .name = "optNote", .kind = CGOBJC_IVAR_OPT_SWIFT_STR, .is_var = true, .default_is_nil = true, .emit_objc_property = true };
    m.ivars[8] = (CgObjcIvarSpec){ .name = "tagObj", .kind = CGOBJC_IVAR_OPT_OBJC_OBJ, .is_var = true, .objc_class_name = "NSObject", .default_is_nil = true, .emit_objc_property = true };
    m.nivars = 9;
    m.inits[0].kind = CGOBJC_INIT_CUSTOM;
    m.inits[0].is_public = true;
    m.inits[0].nparams = 3;
    m.inits[0].params[0] = (CgObjcInitParam){ .label = "count", .kind = CGOBJC_IVAR_INT, .target_ivar_idx = 0 };
    m.inits[0].params[1] = (CgObjcInitParam){ .label = "title", .kind = CGOBJC_IVAR_SWIFT_STR, .target_ivar_idx = 3 };
    m.inits[0].params[2] = (CgObjcInitParam){ .label = "tagObj", .kind = CGOBJC_IVAR_OPT_OBJC_OBJ, .objc_class_name = "NSObject", .target_ivar_idx = 8 };
    m.ninits = 1;

    bool ok = cg_objc_emit_class_ex(&ob, &m, NULL, 0, NULL, 0, NULL, 0) && cg_mod_write_obj(&mod, out_path, CG_PLAT_MACOS);
    cg_mod_free(&mod);
    return ok;
}

static int run_unit_tests(void) {
    CgModule mod;
    CgObjcCtx ob;
    cg_mod_init(&mod, "Wave19DMod");
    cg_objc_init(&ob, &mod);

    check(emit_all_subclasses(&mod, &ob, true), "emit_all_subclasses succeeds");

    const char *expected_syms[] = {
        "_$s10Wave19DMod11W19CardViewCMn",
        "_$s10Wave19DMod11W19CardViewCMa",
        "_$s10Wave19DMod11W19CardViewCN",
        "_$s10Wave19DMod11W19CardViewCfETo",
        "_$s10Wave19DMod11W19CardViewC5frameACSo6CGRectV_tcfC",
        "_$s10Wave19DMod11W19CardViewC5frameACSo6CGRectV_tcfc",
        "_$s10Wave19DMod11W19CardViewC5frameACSo6CGRectV_tcfcTo",
        "_$s10Wave19DMod11W19CardViewC5coderACSgSo7NSCoderC_tcfC",
        "_$s10Wave19DMod11W19CardViewC5coderACSgSo7NSCoderC_tcfc",
        "_$s10Wave19DMod11W19CardViewC5coderACSgSo7NSCoderC_tcfcTo",
        "_$s10Wave19DMod11W19CardViewC5count5title5labelACSi_SSSo7UILabelCSgtcfC",
        "_$s10Wave19DMod11W19CardViewC5countSivpWvd",
        "_$s10Wave19DMod11W19CardViewC5countSivg",
        "_$s10Wave19DMod11W19CardViewC5countSivs",
        "_$s10Wave19DMod11W19CardViewC6activeSbvg",
        "_$s10Wave19DMod11W19CardViewC3pad12CoreGraphics7CGFloatVvg",
        "_$s10Wave19DMod11W19CardViewC5titleSSvg",
        "_$s10Wave19DMod11W19CardViewC8optCountSiSgvg",
        "_$s10Wave19DMod11W19CardViewC7optFlagSbSgvg",
        "_$s10Wave19DMod11W19CardViewC8optRatioSdSgvg",
        "_$s10Wave19DMod11W19CardViewC6optPad12CoreGraphics7CGFloatVSgvg",
        "_$s10Wave19DMod11W19CardViewC7optNoteSSSgvg",
        "_$s10Wave19DMod11W19CardViewC10titleLabelSo7UILabelCSgvg",
        "_$s10Wave19DMod11W19CardViewC05stackE0So11UIStackViewCSgvg",
        "_$s10Wave19DMod11W19CardViewC12actionButtonSo8UIButtonCSgvg",
        "_$s10Wave19DMod11W19CardViewC14layoutSubviewsyyFTo",
        "_$s10Wave19DMod11W19ScreenVCCMn",
        "_$s10Wave19DMod11W19ScreenVCCMa",
        "_$s10Wave19DMod11W19ScreenVCC11viewDidLoadyyFTo",
        "_$s10Wave19DMod11W19GridCellCMn",
        "_$s10Wave19DMod11W19GridCellC15prepareForReuseyyFTo",
        "_$s10Wave19DMod10W19ListRowCMn",
        "_$s10Wave19DMod10W19ListRowC15prepareForReuseyyFTo",
        "_$s10Wave19DMod11W19ModelObjCMn",
        "_$s10Wave19DMod11W19ModelObjC2id4name03tagE0ACSi_SSSo8NSObjectCSgtcfC",
        "_$s10Wave19DMod11W19ModelObjC_6weightACSi_SdtcfC",
        "_objc_storeStrong",
    };
    for (size_t i = 0; i < sizeof(expected_syms) / sizeof(expected_syms[0]); i++) {
        check(find_sym_idx(&mod.me, expected_syms[i]) >= 0, expected_syms[i]);
    }

    check(read_sym_u32(&mod.me, "_$s10Wave19DMod11W19CardViewCMn", 0) == 0x80000050u, "CMn flags == 0x80000050");
    check(read_sym_u32(&mod.me, "__DATA__TtC10Wave19DMod11W19CardView", 0) == 0x184u, "class_ro_t flags == 0x184 (.cxx_destruct)");
    check(read_sym_u32(&mod.me, "_$s10Wave19DMod11W19CardViewCMn", 24) == 3u, "CMn MetadataNegativeSizeInWords == 3");
    check(read_sym_u32(&mod.me, "_$s10Wave19DMod11W19CardViewCMn", 36) == 14u, "CMn NumFields == 14");
    check(read_sym_u32(&mod.me, "_$s10Wave19DMod11W19CardViewCMn", 40) == 10u, "CMn FieldOffsetVectorOffset == 10");
    check(read_sym_u32(&mod.me, "_$s10Wave19DMod11W19CardViewCMn", 44) == 24u, "CMn VTableOffset == 24");
    check(read_sym_u32(&mod.me, "_$s10Wave19DMod11W19CardViewCMn", 48) == 42u, "CMn VTableSize == 42 (14 vars * 3)");

    check(read_sym_u64(&mod.me, "_$s10Wave19DMod11W19CardViewC12overrideHitsSivpWvd", 0) == 8u, "offset overrideHits == 8");
    check(read_sym_u64(&mod.me, "_$s10Wave19DMod11W19CardViewC5countSivpWvd", 0) == 16u, "offset count == 16");
    check(read_sym_u64(&mod.me, "_$s10Wave19DMod11W19CardViewC6activeSbvpWvd", 0) == 24u, "offset active == 24");
    check(read_sym_u64(&mod.me, "_$s10Wave19DMod11W19CardViewC5ratioSdvpWvd", 0) == 32u, "offset ratio == 32 (aligned 8)");
    check(read_sym_u64(&mod.me, "_$s10Wave19DMod11W19CardViewC3pad12CoreGraphics7CGFloatVvpWvd", 0) == 40u, "offset pad == 40");
    check(read_sym_u64(&mod.me, "_$s10Wave19DMod11W19CardViewC5titleSSvpWvd", 0) == 48u, "offset title == 48");
    check(read_sym_u64(&mod.me, "_$s10Wave19DMod11W19CardViewC8optCountSiSgvpWvd", 0) == 64u, "offset optCount == 64 (9B)");
    check(read_sym_u64(&mod.me, "_$s10Wave19DMod11W19CardViewC7optFlagSbSgvpWvd", 0) == 73u, "offset optFlag == 73 (1B)");
    check(read_sym_u64(&mod.me, "_$s10Wave19DMod11W19CardViewC8optRatioSdSgvpWvd", 0) == 80u, "offset optRatio == 80 (aligned 8)");
    check(read_sym_u64(&mod.me, "_$s10Wave19DMod11W19CardViewC6optPad12CoreGraphics7CGFloatVSgvpWvd", 0) == 96u, "offset optPad == 96");
    check(read_sym_u64(&mod.me, "_$s10Wave19DMod11W19CardViewC7optNoteSSSgvpWvd", 0) == 112u, "offset optNote == 112");
    check(read_sym_u64(&mod.me, "_$s10Wave19DMod11W19CardViewC10titleLabelSo7UILabelCSgvpWvd", 0) == 128u, "offset titleLabel == 128");
    check(read_sym_u64(&mod.me, "_$s10Wave19DMod11W19CardViewC05stackE0So11UIStackViewCSgvpWvd", 0) == 136u, "offset stackView == 136");
    check(read_sym_u64(&mod.me, "_$s10Wave19DMod11W19CardViewC12actionButtonSo8UIButtonCSgvpWvd", 0) == 144u, "offset actionButton == 144");

    check(find_sym_idx(&mod.me, "_symbolic So7UILabelCSg") >= 0, "typeref So7UILabelCSg");
    check(find_sym_idx(&mod.me, "_symbolic So11UIStackViewCSg") >= 0, "typeref So11UIStackViewCSg");
    check(find_sym_idx(&mod.me, "_symbolic So8UIButtonCSg") >= 0, "typeref So8UIButtonCSg");
    check(find_sym_idx(&mod.me, "_symbolic SiSg") >= 0, "typeref SiSg");
    check(find_sym_idx(&mod.me, "_symbolic SbSg") >= 0, "typeref SbSg");
    check(find_sym_idx(&mod.me, "_symbolic SSSg") >= 0, "typeref SSSg");

    CgObjcClassDesc legacy;
    memset(&legacy, 0, sizeof(legacy));
    legacy.name = "LegacyItem";
    legacy.super_name = "NSObject";
    legacy.is_public = true;
    legacy.emit_default_init = true;
    legacy.emit_dealloc = true;
    legacy.ivars[0] = (CgObjcIvarDesc){ .name = "base", .kind = CGOBJC_IVAR_INT, .is_var = true, .default_int = 10 };
    legacy.ivars[1] = (CgObjcIvarDesc){ .name = "obj", .kind = CGOBJC_IVAR_OBJC_OBJ, .is_var = true };
    legacy.nivars = 2;
    check(cg_objc_emit_class(&ob, &legacy, NULL, 0), "legacy class emits cleanly");
    check(find_sym_idx(&mod.me, "_$s10Wave19DMod10LegacyItemC4baseWvd") >= 0, "legacy untyped baseWvd preserved");
    check(find_sym_idx(&mod.me, "_$s10Wave19DMod10LegacyItemC4basevg") >= 0, "legacy untyped basevg preserved");
    check(find_sym_idx(&mod.me, "_$s10Wave19DMod10LegacyItemC4basevs") >= 0, "legacy untyped basevs preserved");
    check(find_sym_idx(&mod.me, "_$s10Wave19DMod10LegacyItemC7deallocyyFTo") >= 0, "legacy -dealloc preserved");
    check(read_sym_u32(&mod.me, "__DATA__TtC10Wave19DMod10LegacyItem", 0) == 0x80u, "legacy class_ro_t flags == 0x80");
    check(read_sym_u32(&mod.me, "_$s10Wave19DMod10LegacyItemCMn", 0) == 0x00000050u, "legacy CMn flags == 0x50");

    check(!cg_objc_emit_class(NULL, &legacy, NULL, 0), "NULL ctx rejected");
    check(!cg_objc_emit_class(&ob, NULL, NULL, 0), "NULL cls rejected");
    CgObjcClassSpec bad;
    memset(&bad, 0, sizeof(bad));
    bad.name = "TooManyIvars";
    bad.super_name = "NSObject";
    bad.nivars = CGOBJC_MAX_IVARS + 1;
    check(!cg_objc_emit_class_ex(&ob, &bad, NULL, 0, NULL, 0, NULL, 0), "nivars overflow rejected");
    bad.nivars = 0;
    bad.ninits = CGOBJC_MAX_INITS + 1;
    check(!cg_objc_emit_class_ex(&ob, &bad, NULL, 0, NULL, 0, NULL, 0), "ninits overflow rejected");
    bad.ninits = 1;
    bad.inits[0].kind = CGOBJC_INIT_CUSTOM;
    bad.inits[0].nparams = 5;
    for (int i = 0; i < 5; i++) {
        bad.inits[0].params[i].label = "s";
        bad.inits[0].params[i].kind = CGOBJC_IVAR_SWIFT_STR;
        bad.inits[0].params[i].target_ivar_idx = -1;
    }
    check(!cg_objc_emit_class_ex(&ob, &bad, NULL, 0, NULL, 0, NULL, 0), "GP register overflow (>8 regs) rejected");

    check(cg_mod_write_obj(&mod, "/tmp/w19d_unit_ios.o", CG_PLAT_IOS_SIM), "write ios sim .o");
    cg_mod_free(&mod);

    check(emit_macos_rt_module("/tmp/w19d_unit_mac.o"), "write macos .o");

    printf("WAVE19D_UNIT_SUMMARY: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}

int main(int argc, char **argv) {
    const char *mode = "unit";
    const char *out_path = NULL;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--mode") == 0 && i + 1 < argc) mode = argv[++i];
        else if (strcmp(argv[i], "--out") == 0 && i + 1 < argc) out_path = argv[++i];
    }
    if (strcmp(mode, "unit") == 0) {
        return run_unit_tests();
    }
    if (strcmp(mode, "ios-sim") == 0 && out_path) {
        CgModule mod;
        CgObjcCtx ob;
        cg_mod_init(&mod, "Wave19DMod");
        cg_objc_init(&ob, &mod);
        bool ok = emit_all_subclasses(&mod, &ob, true) && cg_mod_write_obj(&mod, out_path, CG_PLAT_IOS_SIM);
        cg_mod_free(&mod);
        if (!ok) { fprintf(stderr, "ios-sim emit failed\n"); return 1; }
        printf("EMIT_IOS_SIM_OK: %s\n", out_path);
        return 0;
    }
    if (strcmp(mode, "macos-rt") == 0 && out_path) {
        if (!emit_macos_rt_module(out_path)) { fprintf(stderr, "macos-rt emit failed\n"); return 1; }
        printf("EMIT_MACOS_RT_OK: %s\n", out_path);
        return 0;
    }
    fprintf(stderr, "usage: %s --mode [unit|ios-sim|macos-rt] [--out path]\n", argv[0]);
    return 2;
}
