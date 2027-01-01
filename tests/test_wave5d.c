/*
 * test_wave5d.c — Driver emitting Wave5DMod.o (macOS / iOS Simulator protocol,
 *                 existential, and NSObject subclassing tests) and UIKitDemo.o
 *                 (live iOS Simulator UIKit app built via codegen_objc.{h,c}).
 */
#include "../src/codegen_objc.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* ---- Tiny local arm64 helpers for test method bodies ---- */
static inline uint32_t t_ret(void) { return 0xD65F03C0u; }
static inline uint32_t t_blr(int rn) { return 0xD63F0000u | ((uint32_t)rn << 5); }
static inline uint32_t t_ldr_x_reg(int rt, int rn, int rm) {
    return 0xF8606800u | ((uint32_t)rm << 16) | ((uint32_t)rn << 5) | (uint32_t)rt;
}
static inline uint32_t t_str_x_reg(int rt, int rn, int rm) {
    return 0xF8206800u | ((uint32_t)rm << 16) | ((uint32_t)rn << 5) | (uint32_t)rt;
}
static inline uint32_t t_add_x_x(int rd, int rn, int rm) {
    return 0x8B000000u | ((uint32_t)rm << 16) | ((uint32_t)rn << 5) | (uint32_t)rd;
}
static inline uint32_t t_mul_x(int rd, int rn, int rm) {
    return 0x9B007C00u | ((uint32_t)rm << 16) | ((uint32_t)rn << 5) | (uint32_t)rd;
}
static inline uint32_t t_fmov_d(int dd, uint64_t bits) {
    (void)dd; (void)bits;
    return 0;
}

static uint64_t dbl_bits(double v) {
    uint64_t b = 0;
    memcpy(&b, &v, sizeof(b));
    return b;
}

/* =========================================================================
 * Part A: macOS / iOS-Sim Swift Protocol + Existential + NSObject Subclass Mod
 * ========================================================================= */

typedef struct {
    char obj_wvd[CG_SYM_CAP];
    char obj_meta[CG_SYM_CAP];
} ObjItemMeta;

/* ObjItem.greet(_ x: Int) -> Int  (Swift convention: x0=x, x20=self) */
static void emit_obj_greet(CgObjcCtx *ctx, const CgObjcClassDesc *cls,
                           const char *cls_meta_sym, void *user_ctx) {
    (void)cls; (void)cls_meta_sym;
    ObjItemMeta *om = (ObjItemMeta *)user_ctx;
    MeBuilder *m = &ctx->mod->me;
    int tx = ctx->mod->secs.text;
    me_emit_adrp(m, tx, 8, om->obj_wvd);
    me_emit_ldr_pageoff64(m, tx, 8, 8, om->obj_wvd);
    me_emit_u32(m, tx, t_ldr_x_reg(9, 20, 8));
    cg_emit_checked_add(m, tx, 0, 0, 9);
    me_emit_u32(m, tx, t_ret());
}

/* ObjItem.score() -> Int  (Swift convention: x20=self) */
static void emit_obj_score(CgObjcCtx *ctx, const CgObjcClassDesc *cls,
                           const char *cls_meta_sym, void *user_ctx) {
    (void)cls; (void)cls_meta_sym;
    ObjItemMeta *om = (ObjItemMeta *)user_ctx;
    MeBuilder *m = &ctx->mod->me;
    int tx = ctx->mod->secs.text;
    me_emit_adrp(m, tx, 8, om->obj_wvd);
    me_emit_ldr_pageoff64(m, tx, 8, 8, om->obj_wvd);
    me_emit_u32(m, tx, t_ldr_x_reg(9, 20, 8));
    me_emit_mov_imm64(m, tx, 10, 3u);
    cg_emit_checked_mul(m, tx, 0, 9, 10);
    me_emit_u32(m, tx, t_ret());
}

/* ObjItem.description -> String (calls super.description via _objc_msgSendSuper2!) */
static void emit_obj_description(CgObjcCtx *ctx, const CgObjcClassDesc *cls,
                                 const char *cls_meta_sym, void *user_ctx) {
    (void)cls; (void)user_ctx;
    MeBuilder *m = &ctx->mod->me;
    int tx = ctx->mod->secs.text;
    cg_objc_emit_prologue(ctx, 80);
    me_emit_u32(m, tx, me_str_x_imm(20, 31, 0));
    /* super.description -> NSString* (autoreleased) */
    cg_objc_emit_msgsend_super2(ctx, 20, cls_meta_sym, "description", -32);
    cg_objc_emit_retain_autoreleased(ctx);
    me_emit_u32(m, tx, me_str_x_imm(0, 31, 8));
    /* Bridge NSString* -> Swift String (x0, x1) */
    me_emit_bl(m, tx, "_$sSS10FoundationE36_unconditionallyBridgeFromObjectiveCySSSo8NSStringCSgFZ");
    me_emit_u32(m, tx, me_str_x_imm(0, 31, 16));
    me_emit_u32(m, tx, me_str_x_imm(1, 31, 24));
    me_emit_u32(m, tx, me_ldr_x_imm(0, 31, 8));
    me_emit_bl(m, tx, "_objc_release");
    me_emit_u32(m, tx, me_ldr_x_imm(0, 31, 16));
    me_emit_u32(m, tx, me_ldr_x_imm(1, 31, 24));
    cg_objc_emit_epilogue(ctx, 80);
}

/* SubObjItem.greet(_ x: Int) -> Int (calls super.greet: via _objc_msgSendSuper2 + 100!) */
static void emit_subobj_greet(CgObjcCtx *ctx, const CgObjcClassDesc *cls,
                              const char *cls_meta_sym, void *user_ctx) {
    (void)cls; (void)user_ctx;
    MeBuilder *m = &ctx->mod->me;
    int tx = ctx->mod->secs.text;
    cg_objc_emit_prologue(ctx, 64);
    me_emit_u32(m, tx, me_mov_x(2, 0)); /* ObjC arg0 = x */
    cg_objc_emit_msgsend_super2(ctx, 20, cls_meta_sym, "greet:", -32);
    me_emit_mov_imm64(m, tx, 9, 100u);
    cg_emit_checked_add(m, tx, 0, 0, 9);
    cg_objc_emit_epilogue(ctx, 64);
}

/* Witness thunk: SmallItem.score() -> Int (a + b) */
static void emit_small_score_tw(CgObjcCtx *ctx, const char *meta_sym,
                                bool is_class, void *user_ctx) {
    (void)meta_sym; (void)is_class; (void)user_ctx;
    MeBuilder *m = &ctx->mod->me;
    int tx = ctx->mod->secs.text;
    me_emit_u32(m, tx, me_ldr_x_imm(8, 20, 0));
    me_emit_u32(m, tx, me_ldr_x_imm(9, 20, 8));
    cg_emit_checked_add(m, tx, 0, 8, 9);
    me_emit_u32(m, tx, t_ret());
}

/* Witness thunk: BigTrivial.score() -> Int (a + b + c + d) */
static void emit_big_trivial_score_tw(CgObjcCtx *ctx, const char *meta_sym,
                                      bool is_class, void *user_ctx) {
    (void)meta_sym; (void)is_class; (void)user_ctx;
    MeBuilder *m = &ctx->mod->me;
    int tx = ctx->mod->secs.text;
    me_emit_u32(m, tx, me_ldr_x_imm(8, 20, 0));
    me_emit_u32(m, tx, me_ldr_x_imm(9, 20, 8));
    cg_emit_checked_add(m, tx, 8, 8, 9);
    me_emit_u32(m, tx, me_ldr_x_imm(9, 20, 16));
    cg_emit_checked_add(m, tx, 8, 8, 9);
    me_emit_u32(m, tx, me_ldr_x_imm(9, 20, 24));
    cg_emit_checked_add(m, tx, 0, 8, 9);
    me_emit_u32(m, tx, t_ret());
}

/* Witness thunk: LargeItem.score() -> Int (a + b + c + d + tag.count) */
static void emit_large_score_tw(CgObjcCtx *ctx, const char *meta_sym,
                                bool is_class, void *user_ctx) {
    (void)meta_sym; (void)is_class; (void)user_ctx;
    MeBuilder *m = &ctx->mod->me;
    int tx = ctx->mod->secs.text;
    cg_objc_emit_prologue(ctx, 48);
    me_emit_u32(m, tx, me_ldr_x_imm(8, 20, 0));
    me_emit_u32(m, tx, me_ldr_x_imm(9, 20, 8));
    cg_emit_checked_add(m, tx, 8, 8, 9);
    me_emit_u32(m, tx, me_ldr_x_imm(9, 20, 16));
    cg_emit_checked_add(m, tx, 8, 8, 9);
    me_emit_u32(m, tx, me_ldr_x_imm(9, 20, 24));
    cg_emit_checked_add(m, tx, 8, 8, 9);
    me_emit_u32(m, tx, me_str_x_imm(8, 31, 0));
    /* tag: String at offset +32 (x0=lo, x1=hi) */
    me_emit_u32(m, tx, me_ldr_x_imm(0, 20, 32));
    me_emit_u32(m, tx, me_ldr_x_imm(1, 20, 40));
    me_emit_bl(m, tx, "_$sSS5countSivg");
    me_emit_u32(m, tx, me_ldr_x_imm(8, 31, 0));
    cg_emit_checked_add(m, tx, 0, 8, 0);
    cg_objc_emit_epilogue(ctx, 48);
}

static bool emit_wave5d_module(const char *out_path, CgPlatform plat) {
    CgModule mod;
    cg_mod_init(&mod, "Wave5DMod");
    CgObjcCtx ob;
    cg_objc_init(&ob, &mod);
    cg_objc_emit_existential_helpers(&ob);

    /* 1. Protocol Scorable { func score() -> Int } */
    CgProtoDesc proto = {0};
    proto.name = "Scorable";
    proto.is_public = true;
    proto.nreqs = 1;
    proto.reqs[0].name = "score";
    proto.reqs[0].ret_ty = cg_ty_int();
    char proto_mp[CG_SYM_CAP];
    if (!cg_proto_emit_descriptor(&ob, &proto, proto_mp, sizeof(proto_mp))) return false;

    /* 2. SmallItem (16B <= 24B inline) */
    CgStructDesc sm = {0};
    sm.name = "SmallItem";
    sm.is_public = true;
    sm.nfields = 2;
    sm.fields[0] = (CgField){ "a", cg_ty_int(), 0, true };
    sm.fields[1] = (CgField){ "b", cg_ty_int(), 0, true };
    char sm_meta[CG_SYM_CAP], sm_mn[CG_SYM_CAP], sm_wp[CG_SYM_CAP];
    cg_objc_emit_struct_metadata(&ob, &sm, sm_meta, sizeof(sm_meta), sm_mn, sizeof(sm_mn));
    CgProtoConformance sm_conf = {0};
    sm_conf.proto_name = "Scorable";
    sm_conf.type_name = "SmallItem";
    sm_conf.type_kind = 'V';
    sm_conf.type_meta_sym = sm_meta;
    sm_conf.type_mn_sym = sm_mn;
    sm_conf.is_public = true;
    sm_conf.req_thunk_cbs[0] = emit_small_score_tw;
    cg_proto_emit_conformance(&ob, &proto, &sm_conf, sm_wp, sizeof(sm_wp));

    /* 3. BigTrivial (32B > 24B non-inline, trivial) */
    CgStructDesc bt = {0};
    bt.name = "BigTrivial";
    bt.is_public = true;
    bt.nfields = 4;
    bt.fields[0] = (CgField){ "a", cg_ty_int(), 0, true };
    bt.fields[1] = (CgField){ "b", cg_ty_int(), 0, true };
    bt.fields[2] = (CgField){ "c", cg_ty_int(), 0, true };
    bt.fields[3] = (CgField){ "d", cg_ty_int(), 0, true };
    char bt_meta[CG_SYM_CAP], bt_mn[CG_SYM_CAP], bt_wp[CG_SYM_CAP];
    cg_objc_emit_struct_metadata(&ob, &bt, bt_meta, sizeof(bt_meta), bt_mn, sizeof(bt_mn));
    CgProtoConformance bt_conf = {0};
    bt_conf.proto_name = "Scorable";
    bt_conf.type_name = "BigTrivial";
    bt_conf.type_kind = 'V';
    bt_conf.type_meta_sym = bt_meta;
    bt_conf.type_mn_sym = bt_mn;
    bt_conf.is_public = true;
    bt_conf.req_thunk_cbs[0] = emit_big_trivial_score_tw;
    cg_proto_emit_conformance(&ob, &proto, &bt_conf, bt_wp, sizeof(bt_wp));

    /* 4. LargeItem (48B > 24B non-inline, ARC String at +32) */
    CgStructDesc lg = {0};
    lg.name = "LargeItem";
    lg.is_public = true;
    lg.nfields = 5;
    lg.fields[0] = (CgField){ "a", cg_ty_int(), 0, true };
    lg.fields[1] = (CgField){ "b", cg_ty_int(), 0, true };
    lg.fields[2] = (CgField){ "c", cg_ty_int(), 0, true };
    lg.fields[3] = (CgField){ "d", cg_ty_int(), 0, true };
    lg.fields[4] = (CgField){ "tag", cg_ty_string(), 0, true };
    char lg_meta[CG_SYM_CAP], lg_mn[CG_SYM_CAP], lg_wp[CG_SYM_CAP];
    cg_objc_emit_struct_metadata(&ob, &lg, lg_meta, sizeof(lg_meta), lg_mn, sizeof(lg_mn));
    CgProtoConformance lg_conf = {0};
    lg_conf.proto_name = "Scorable";
    lg_conf.type_name = "LargeItem";
    lg_conf.type_kind = 'V';
    lg_conf.type_meta_sym = lg_meta;
    lg_conf.type_mn_sym = lg_mn;
    lg_conf.is_public = true;
    lg_conf.req_thunk_cbs[0] = emit_large_score_tw;
    cg_proto_emit_conformance(&ob, &proto, &lg_conf, lg_wp, sizeof(lg_wp));

    /* 5. ObjItem: NSObject, Scorable */
    ObjItemMeta om = {0};
    CgObjcClassDesc oc = {0};
    oc.name = "ObjItem";
    oc.super_name = "NSObject";
    oc.is_public = true;
    oc.emit_default_init = true;
    oc.nivars = 2;
    oc.ivars[0] = (CgObjcIvarDesc){ "base", CGOBJC_IVAR_INT, "q", true, 10, 0.0 };
    oc.ivars[1] = (CgObjcIvarDesc){ "note", CGOBJC_IVAR_SWIFT_STR, "", true, 0, 0.0 };
    cg_objc_format_ivar_wvd(&ob, &oc, "base", om.obj_wvd, sizeof(om.obj_wvd));

    oc.ninst_methods = 3;
    oc.inst_methods[0] = (CgObjcMethodDesc){
        .sel_name = "greet:",
        .type_enc = "q24@0:8q16",
        .swift_name = "greet",
        .params = { CGOBJC_VAL_INT },
        .nparams = 1,
        .ret_kind = CGOBJC_VAL_INT,
        .emit_objc_thunk = true,
        .body_cb = emit_obj_greet,
        .user_ctx = &om,
    };
    oc.inst_methods[1] = (CgObjcMethodDesc){
        .sel_name = "score",
        .type_enc = "q16@0:8",
        .swift_name = "score",
        .ret_kind = CGOBJC_VAL_INT,
        .emit_objc_thunk = true,
        .body_cb = emit_obj_score,
        .user_ctx = &om,
    };
    oc.inst_methods[2] = (CgObjcMethodDesc){
        .sel_name = "description",
        .type_enc = "@16@0:8",
        .swift_name = "description",
        .ret_kind = CGOBJC_VAL_SWIFT_STR,
        .is_override = true,
        .emit_objc_thunk = true,
        .body_cb = emit_obj_description,
    };
    char oc_meta[CG_SYM_CAP], oc_mn[CG_SYM_CAP], oc_wp[CG_SYM_CAP];
    cg_objc_emit_class(&ob, &oc, oc_meta, sizeof(oc_meta));
    cg_mangle_type_nominal(oc_mn, sizeof(oc_mn), "Wave5DMod", "ObjItem", 'C', "Mn");

    char oc_score_sw[CG_SYM_CAP];
    snprintf(oc_score_sw, sizeof(oc_score_sw), "_$s9Wave5DMod7ObjItemC5scoreF");
    /* Match exact symbol generated by ob_format_method_swift_sym: */
    snprintf(oc_score_sw, sizeof(oc_score_sw), "_$s9Wave5DMod7ObjItemC5scoreF");
    CgProtoConformance oc_conf = {0};
    oc_conf.proto_name = "Scorable";
    oc_conf.type_name = "ObjItem";
    oc_conf.type_kind = 'C';
    oc_conf.is_class = true;
    oc_conf.is_objc_class = true;
    oc_conf.type_meta_sym = oc_meta;
    oc_conf.type_mn_sym = oc_mn;
    oc_conf.is_public = true;
    oc_conf.req_impl_syms[0] = oc_score_sw;
    cg_proto_emit_conformance(&ob, &proto, &oc_conf, oc_wp, sizeof(oc_wp));

    /* 6. SubObjItem: ObjItem (local subclass overriding greet: with super.greet:) */
    CgObjcClassDesc soc = {0};
    soc.name = "SubObjItem";
    soc.super_name = "ObjItem";
    soc.super_is_local = true;
    soc.is_public = true;
    soc.emit_default_init = true;
    soc.ninst_methods = 1;
    soc.inst_methods[0] = (CgObjcMethodDesc){
        .sel_name = "greet:",
        .type_enc = "q24@0:8q16",
        .swift_name = "greet",
        .params = { CGOBJC_VAL_INT },
        .nparams = 1,
        .ret_kind = CGOBJC_VAL_INT,
        .is_override = true,
        .emit_objc_thunk = true,
        .body_cb = emit_subobj_greet,
    };
    char soc_meta[CG_SYM_CAP];
    cg_objc_emit_class(&ob, &soc, soc_meta, sizeof(soc_meta));

    /* 7. Existential entry points */
    cg_proto_emit_box_existential(&ob, "_w5d_box_small", sm_meta, sm_wp, 16u, false, false);
    cg_proto_emit_box_existential(&ob, "_w5d_box_big_trivial", bt_meta, bt_wp, 32u, false, false);
    cg_proto_emit_box_existential(&ob, "_w5d_box_large", lg_meta, lg_wp, 48u, false, false);
    cg_proto_emit_box_existential(&ob, "_w5d_box_obj", oc_meta, oc_wp, 8u, true, true);
    cg_proto_emit_existential_dispatch_int(&ob, "_w5d_eval_any", 0);
    cg_proto_emit_existential_copy(&ob, "_w5d_copy_any");
    cg_proto_emit_existential_destroy(&ob, "_w5d_destroy_any");
    cg_proto_emit_existential_array_sum(&ob, "_w5d_eval_array", proto_mp, 0);

    cg_proto_emit_existential_stress(&ob, "_w5d_stress_small",
        "_w5d_box_small", "_w5d_copy_any", "_w5d_eval_any", "_w5d_destroy_any", 16u);
    cg_proto_emit_existential_stress(&ob, "_w5d_stress_large",
        "_w5d_box_large", "_w5d_copy_any", "_w5d_eval_any", "_w5d_destroy_any", 48u);
    cg_proto_emit_existential_stress(&ob, "_w5d_stress_big_trivial",
        "_w5d_box_big_trivial", "_w5d_copy_any", "_w5d_eval_any", "_w5d_destroy_any", 32u);

    /* Helper: _w5d_make_large_item(out_ptr, a, b, c, d, utf8_cstr) */
    {
        MeBuilder *m = &mod.me;
        int tx = mod.secs.text;
        cg_emit_align_text(&mod);
        me_def_here(m, "_w5d_make_large_item", tx, true, false, false);
        cg_objc_emit_prologue(&ob, 64);
        me_emit_u32(m, tx, me_str_x_imm(0, 31, 0)); /* out */
        me_emit_u32(m, tx, me_str_x_imm(1, 0, 0));
        me_emit_u32(m, tx, me_str_x_imm(2, 0, 8));
        me_emit_u32(m, tx, me_str_x_imm(3, 0, 16));
        me_emit_u32(m, tx, me_str_x_imm(4, 0, 24));
        /* Build a real >15B heap String from utf8_cstr in x5 */
        me_emit_u32(m, tx, me_mov_x(19, 5));
        me_emit_u32(m, tx, me_mov_x(0, 19));
        me_emit_bl(m, tx, "_strlen");
        me_emit_u32(m, tx, me_mov_x(1, 0));
        me_emit_u32(m, tx, me_mov_x(0, 19));
        me_emit_u32(m, tx, me_movz_w(2, 1));
        me_emit_bl(m, tx, "_$sSS21_builtinStringLiteral17utf8CodeUnitCount7isASCIISSBp_BwBi1_tcfC");
        me_emit_u32(m, tx, me_ldr_x_imm(8, 31, 0));
        me_emit_u32(m, tx, me_str_x_imm(0, 8, 32));
        me_emit_u32(m, tx, me_str_x_imm(1, 8, 40));
        cg_objc_emit_epilogue(&ob, 64);
    }

    /* Helper: _w5d_destroy_large_item(ptr) */
    {
        MeBuilder *m = &mod.me;
        int tx = mod.secs.text;
        cg_emit_align_text(&mod);
        me_def_here(m, "_w5d_destroy_large_item", tx, true, false, false);
        cg_objc_emit_prologue(&ob, 32);
        me_emit_u32(m, tx, me_ldr_x_imm(0, 0, 40));
        me_emit_bl(m, tx, "_swift_bridgeObjectRelease");
        cg_objc_emit_epilogue(&ob, 32);
    }

    /* Helper: _w5d_make_any_array(out_count_ptr, ...) -> builds [any Scorable] and calls _w5d_eval_array!
     * Actually we can test _w5d_eval_array directly from a tiny Swift driver linking Wave5DMod.o!
     * Export protocol descriptor symbol pointer & small/large WP getters for Swift test harness. */
    (void)t_blr; (void)t_add_x_x; (void)t_mul_x; (void)t_str_x_reg; (void)t_fmov_d;

    bool ok = cg_mod_write_obj(&mod, out_path, plat);
    cg_mod_free(&mod);
    return ok;
}

/* =========================================================================
 * Part B: Live iOS Simulator UIKit App (`UIKitDemo.o`)
 * ========================================================================= */

typedef struct {
    char window_wvd[CG_SYM_CAP];
} SceneDelMeta;

static void emit_set_corner_radius(CgObjcCtx *ctx, int view_reg, double radius) {
    MeBuilder *m = &ctx->mod->me;
    int tx = ctx->mod->secs.text;
    me_emit_u32(m, tx, me_mov_x(0, view_reg));
    cg_objc_emit_msgsend(ctx, "layer");
    cg_objc_emit_retain_autoreleased(ctx);
    me_emit_u32(m, tx, me_str_x_imm(0, 31, 48));
    me_emit_fmov_d_imm64(m, tx, 0, dbl_bits(radius));
    cg_objc_emit_msgsend(ctx, "setCornerRadius:");
    me_emit_u32(m, tx, me_ldr_x_imm(0, 31, 48));
    cg_objc_emit_release(ctx, 0);
}

static void emit_set_label_style(CgObjcCtx *ctx, int lbl_reg, const char *text,
                                 double font_size, bool bold,
                                 double r, double g, double b, int lines) {
    MeBuilder *m = &ctx->mod->me;
    int tx = ctx->mod->secs.text;

    /* text */
    cg_objc_emit_nsstring_lit(ctx, text);
    me_emit_u32(m, tx, me_str_x_imm(0, 31, 48));
    me_emit_u32(m, tx, me_mov_x(2, 0));
    me_emit_u32(m, tx, me_mov_x(0, lbl_reg));
    cg_objc_emit_msgsend(ctx, "setText:");
    me_emit_u32(m, tx, me_ldr_x_imm(0, 31, 48));
    cg_objc_emit_release(ctx, 0);

    /* font */
    cg_objc_emit_load_class(ctx, 0, "UIFont");
    me_emit_fmov_d_imm64(m, tx, 0, dbl_bits(font_size));
    cg_objc_emit_msgsend(ctx, bold ? "boldSystemFontOfSize:" : "systemFontOfSize:");
    cg_objc_emit_retain_autoreleased(ctx);
    me_emit_u32(m, tx, me_str_x_imm(0, 31, 48));
    me_emit_u32(m, tx, me_mov_x(2, 0));
    me_emit_u32(m, tx, me_mov_x(0, lbl_reg));
    cg_objc_emit_msgsend(ctx, "setFont:");
    me_emit_u32(m, tx, me_ldr_x_imm(0, 31, 48));
    cg_objc_emit_release(ctx, 0);

    /* textColor */
    cg_objc_emit_uicolor_rgba(ctx, r, g, b, 1.0);
    me_emit_u32(m, tx, me_str_x_imm(0, 31, 48));
    me_emit_u32(m, tx, me_mov_x(2, 0));
    me_emit_u32(m, tx, me_mov_x(0, lbl_reg));
    cg_objc_emit_msgsend(ctx, "setTextColor:");
    me_emit_u32(m, tx, me_ldr_x_imm(0, 31, 48));
    cg_objc_emit_release(ctx, 0);

    /* textAlignment = NSTextAlignmentCenter (1) */
    me_emit_u32(m, tx, me_mov_x(0, lbl_reg));
    me_emit_mov_imm64(m, tx, 2, 1u);
    cg_objc_emit_msgsend(ctx, "setTextAlignment:");

    /* numberOfLines */
    me_emit_u32(m, tx, me_mov_x(0, lbl_reg));
    me_emit_mov_imm64(m, tx, 2, (uint64_t)lines);
    cg_objc_emit_msgsend(ctx, "setNumberOfLines:");
}

/* -[DemoViewController viewDidLoad] */
static void emit_demo_vc_view_did_load(CgObjcCtx *ctx, const CgObjcClassDesc *cls,
                                       const char *cls_meta_sym, void *user_ctx) {
    (void)cls; (void)user_ctx;
    MeBuilder *m = &ctx->mod->me;
    int tx = ctx->mod->secs.text;

    /* Frame (128B):
     *   [sp+0]  self
     *   [sp+8]  rootView
     *   [sp+16] cardView
     *   [sp+24] tmpView / label
     *   [sp+32] badgeView
     *   [sp+40] badgeLabel
     *   [sp+48] scratch retained obj (color/font/string/layer)
     *   [sp+80] objc_super (x29 - 32)
     *   [sp+96] x19/x20, [sp+112] x29/x30 */
    cg_objc_emit_prologue(ctx, 128);
    me_emit_u32(m, tx, me_str_x_imm(0, 31, 0));

    /* [super viewDidLoad] */
    cg_objc_emit_msgsend_super2(ctx, 0, cls_meta_sym, "viewDidLoad", -32);

    /* rootView = [self view] */
    me_emit_u32(m, tx, me_ldr_x_imm(0, 31, 0));
    cg_objc_emit_msgsend(ctx, "view");
    cg_objc_emit_retain_autoreleased(ctx);
    me_emit_u32(m, tx, me_str_x_imm(0, 31, 8));

    /* Deep navy background color */
    cg_objc_emit_uicolor_rgba(ctx, 0.06, 0.09, 0.17, 1.0);
    me_emit_u32(m, tx, me_str_x_imm(0, 31, 48));
    me_emit_u32(m, tx, me_ldr_x_imm(19, 31, 8));
    cg_objc_emit_set_bg_color(ctx, 19, 0);
    me_emit_u32(m, tx, me_ldr_x_imm(0, 31, 48));
    cg_objc_emit_release(ctx, 0);

    /* Styled card UIView centered on 402x874 iPhone 18 Pro viewport */
    cg_objc_emit_alloc_init(ctx, "UIView");
    me_emit_u32(m, tx, me_str_x_imm(0, 31, 16));
    me_emit_u32(m, tx, me_mov_x(19, 0));
    cg_objc_emit_set_frame(ctx, 19, 31.0, 265.0, 340.0, 340.0);
    cg_objc_emit_uicolor_rgba(ctx, 0.12, 0.17, 0.31, 1.0);
    me_emit_u32(m, tx, me_str_x_imm(0, 31, 48));
    me_emit_u32(m, tx, me_ldr_x_imm(19, 31, 16));
    cg_objc_emit_set_bg_color(ctx, 19, 0);
    me_emit_u32(m, tx, me_ldr_x_imm(0, 31, 48));
    cg_objc_emit_release(ctx, 0);
    me_emit_u32(m, tx, me_ldr_x_imm(19, 31, 16));
    emit_set_corner_radius(ctx, 19, 28.0);
    me_emit_u32(m, tx, me_ldr_x_imm(19, 31, 8));
    me_emit_u32(m, tx, me_ldr_x_imm(20, 31, 16));
    cg_objc_emit_add_subview(ctx, 19, 20);

    /* Top cyan accent bar inside card */
    cg_objc_emit_alloc_init(ctx, "UIView");
    me_emit_u32(m, tx, me_str_x_imm(0, 31, 24));
    me_emit_u32(m, tx, me_mov_x(19, 0));
    cg_objc_emit_set_frame(ctx, 19, 120.0, 48.0, 100.0, 6.0);
    cg_objc_emit_uicolor_rgba(ctx, 0.24, 0.78, 0.96, 1.0);
    me_emit_u32(m, tx, me_str_x_imm(0, 31, 48));
    me_emit_u32(m, tx, me_ldr_x_imm(19, 31, 24));
    cg_objc_emit_set_bg_color(ctx, 19, 0);
    me_emit_u32(m, tx, me_ldr_x_imm(0, 31, 48));
    cg_objc_emit_release(ctx, 0);
    me_emit_u32(m, tx, me_ldr_x_imm(19, 31, 24));
    emit_set_corner_radius(ctx, 19, 3.0);
    me_emit_u32(m, tx, me_ldr_x_imm(19, 31, 16));
    me_emit_u32(m, tx, me_ldr_x_imm(20, 31, 24));
    cg_objc_emit_add_subview(ctx, 19, 20);
    me_emit_u32(m, tx, me_ldr_x_imm(0, 31, 24));
    cg_objc_emit_release(ctx, 0);

    /* Title UILabel */
    cg_objc_emit_alloc_init(ctx, "UILabel");
    me_emit_u32(m, tx, me_str_x_imm(0, 31, 24));
    me_emit_u32(m, tx, me_mov_x(19, 0));
    cg_objc_emit_set_frame(ctx, 19, 20.0, 88.0, 300.0, 72.0);
    me_emit_u32(m, tx, me_ldr_x_imm(19, 31, 24));
    emit_set_label_style(ctx, 19, "Direct arm64\nUIKit App", 28.0, true, 0.96, 0.98, 1.0, 2);
    me_emit_u32(m, tx, me_ldr_x_imm(19, 31, 16));
    me_emit_u32(m, tx, me_ldr_x_imm(20, 31, 24));
    cg_objc_emit_add_subview(ctx, 19, 20);
    me_emit_u32(m, tx, me_ldr_x_imm(0, 31, 24));
    cg_objc_emit_release(ctx, 0);

    /* Subtitle UILabel */
    cg_objc_emit_alloc_init(ctx, "UILabel");
    me_emit_u32(m, tx, me_str_x_imm(0, 31, 24));
    me_emit_u32(m, tx, me_mov_x(19, 0));
    cg_objc_emit_set_frame(ctx, 19, 24.0, 174.0, 292.0, 56.0);
    me_emit_u32(m, tx, me_ldr_x_imm(19, 31, 24));
    emit_set_label_style(ctx, 19, "UIViewController subclass\nwith super.viewDidLoad()", 16.0, false, 0.68, 0.77, 0.92, 2);
    me_emit_u32(m, tx, me_ldr_x_imm(19, 31, 16));
    me_emit_u32(m, tx, me_ldr_x_imm(20, 31, 24));
    cg_objc_emit_add_subview(ctx, 19, 20);
    me_emit_u32(m, tx, me_ldr_x_imm(0, 31, 24));
    cg_objc_emit_release(ctx, 0);

    /* Status badge pill */
    cg_objc_emit_alloc_init(ctx, "UIView");
    me_emit_u32(m, tx, me_str_x_imm(0, 31, 32));
    me_emit_u32(m, tx, me_mov_x(19, 0));
    cg_objc_emit_set_frame(ctx, 19, 86.0, 256.0, 168.0, 42.0);
    cg_objc_emit_uicolor_rgba(ctx, 0.13, 0.62, 0.45, 1.0);
    me_emit_u32(m, tx, me_str_x_imm(0, 31, 48));
    me_emit_u32(m, tx, me_ldr_x_imm(19, 31, 32));
    cg_objc_emit_set_bg_color(ctx, 19, 0);
    me_emit_u32(m, tx, me_ldr_x_imm(0, 31, 48));
    cg_objc_emit_release(ctx, 0);
    me_emit_u32(m, tx, me_ldr_x_imm(19, 31, 32));
    emit_set_corner_radius(ctx, 19, 21.0);

    cg_objc_emit_alloc_init(ctx, "UILabel");
    me_emit_u32(m, tx, me_str_x_imm(0, 31, 40));
    me_emit_u32(m, tx, me_mov_x(19, 0));
    cg_objc_emit_set_frame(ctx, 19, 0.0, 0.0, 168.0, 42.0);
    me_emit_u32(m, tx, me_ldr_x_imm(19, 31, 40));
    emit_set_label_style(ctx, 19, "ObjC ABI LIVE", 14.0, true, 1.0, 1.0, 1.0, 1);
    me_emit_u32(m, tx, me_ldr_x_imm(19, 31, 32));
    me_emit_u32(m, tx, me_ldr_x_imm(20, 31, 40));
    cg_objc_emit_add_subview(ctx, 19, 20);
    me_emit_u32(m, tx, me_ldr_x_imm(0, 31, 40));
    cg_objc_emit_release(ctx, 0);

    me_emit_u32(m, tx, me_ldr_x_imm(19, 31, 16));
    me_emit_u32(m, tx, me_ldr_x_imm(20, 31, 32));
    cg_objc_emit_add_subview(ctx, 19, 20);
    me_emit_u32(m, tx, me_ldr_x_imm(0, 31, 32));
    cg_objc_emit_release(ctx, 0);

    /* Release cardView & rootView */
    me_emit_u32(m, tx, me_ldr_x_imm(0, 31, 16));
    cg_objc_emit_release(ctx, 0);
    me_emit_u32(m, tx, me_ldr_x_imm(0, 31, 8));
    cg_objc_emit_release(ctx, 0);

    cg_objc_emit_epilogue(ctx, 128);
}

/* -[SceneDelegate scene:willConnectToSession:options:] */
static void emit_scene_will_connect(CgObjcCtx *ctx, const CgObjcClassDesc *cls,
                                    const char *cls_meta_sym, void *user_ctx) {
    (void)cls; (void)cls_meta_sym;
    SceneDelMeta *sm = (SceneDelMeta *)user_ctx;
    MeBuilder *m = &ctx->mod->me;
    int tx = ctx->mod->secs.text;

    cg_objc_emit_prologue(ctx, 64);
    me_emit_u32(m, tx, me_str_x_imm(0, 31, 0)); /* self */
    me_emit_u32(m, tx, me_str_x_imm(2, 31, 8)); /* scene (UIScene*) */

    /* window = [[UIWindow alloc] initWithWindowScene:scene] */
    cg_objc_emit_load_class(ctx, 0, "UIWindow");
    me_emit_bl(m, tx, "_objc_alloc");
    me_emit_u32(m, tx, me_ldr_x_imm(2, 31, 8));
    cg_objc_emit_msgsend(ctx, "initWithWindowScene:");
    me_emit_u32(m, tx, me_str_x_imm(0, 31, 16)); /* owned window */

    /* vc = [[DemoViewController alloc] init] */
    cg_objc_emit_alloc_init(ctx, "DemoViewController");
    me_emit_u32(m, tx, me_str_x_imm(0, 31, 24)); /* owned vc */

    /* [window setRootViewController:vc] */
    me_emit_u32(m, tx, me_mov_x(2, 0));
    me_emit_u32(m, tx, me_ldr_x_imm(0, 31, 16));
    cg_objc_emit_msgsend(ctx, "setRootViewController:");

    /* Store window into self.window ivar */
    me_emit_u32(m, tx, me_ldr_x_imm(19, 31, 0));
    me_emit_adrp(m, tx, 8, sm->window_wvd);
    me_emit_ldr_pageoff64(m, tx, 8, 8, sm->window_wvd);
    me_emit_u32(m, tx, me_ldr_x_imm(9, 31, 16));
    me_emit_u32(m, tx, t_str_x_reg(9, 19, 8));

    /* [window makeKeyAndVisible] */
    me_emit_u32(m, tx, me_mov_x(0, 9));
    cg_objc_emit_msgsend(ctx, "makeKeyAndVisible");

    /* Release local vc ref (window retains it) */
    me_emit_u32(m, tx, me_ldr_x_imm(0, 31, 24));
    cg_objc_emit_release(ctx, 0);

    cg_objc_emit_epilogue(ctx, 64);
}

/* -[AppDelegate application:didFinishLaunchingWithOptions:] -> YES */
static void emit_app_did_finish(CgObjcCtx *ctx, const CgObjcClassDesc *cls,
                                const char *cls_meta_sym, void *user_ctx) {
    (void)cls; (void)cls_meta_sym; (void)user_ctx;
    MeBuilder *m = &ctx->mod->me;
    int tx = ctx->mod->secs.text;
    me_emit_u32(m, tx, me_movz_w(0, 1));
    me_emit_u32(m, tx, t_ret());
}

/* -[AppDelegate application:configurationForConnectingSceneSession:options:] */
static void emit_app_scene_config(CgObjcCtx *ctx, const CgObjcClassDesc *cls,
                                  const char *cls_meta_sym, void *user_ctx) {
    (void)cls; (void)cls_meta_sym; (void)user_ctx;
    MeBuilder *m = &ctx->mod->me;
    int tx = ctx->mod->secs.text;
    cg_objc_emit_prologue(ctx, 64);
    me_emit_u32(m, tx, me_str_x_imm(3, 31, 0)); /* connectingSceneSession */
    /* role = [session role] */
    me_emit_u32(m, tx, me_mov_x(0, 3));
    cg_objc_emit_msgsend(ctx, "role");
    cg_objc_emit_retain_autoreleased(ctx);
    me_emit_u32(m, tx, me_str_x_imm(0, 31, 8));
    /* name = @"Default Configuration" */
    cg_objc_emit_nsstring_lit(ctx, "Default Configuration");
    me_emit_u32(m, tx, me_str_x_imm(0, 31, 16));
    /* cfg = [[UISceneConfiguration alloc] initWithName:name sessionRole:role] */
    cg_objc_emit_load_class(ctx, 0, "UISceneConfiguration");
    me_emit_bl(m, tx, "_objc_alloc");
    me_emit_u32(m, tx, me_ldr_x_imm(2, 31, 16));
    me_emit_u32(m, tx, me_ldr_x_imm(3, 31, 8));
    cg_objc_emit_msgsend(ctx, "initWithName:sessionRole:");
    me_emit_u32(m, tx, me_str_x_imm(0, 31, 24));
    /* [cfg setDelegateClass:[SceneDelegate class]] */
    cg_objc_emit_load_class(ctx, 2, "SceneDelegate");
    me_emit_u32(m, tx, me_ldr_x_imm(0, 31, 24));
    cg_objc_emit_msgsend(ctx, "setDelegateClass:");
    /* Clean up locals & autorelease return cfg */
    me_emit_u32(m, tx, me_ldr_x_imm(0, 31, 16));
    cg_objc_emit_release(ctx, 0);
    me_emit_u32(m, tx, me_ldr_x_imm(0, 31, 8));
    cg_objc_emit_release(ctx, 0);
    me_emit_u32(m, tx, me_ldr_x_imm(0, 31, 24));
    cg_objc_emit_autorelease_return(ctx);
    cg_objc_emit_epilogue(ctx, 64);
}

static bool emit_uikit_demo_app(const char *out_path) {
    CgModule mod;
    cg_mod_init(&mod, "UIKitDemo");
    CgObjcCtx ob;
    cg_objc_init(&ob, &mod);

    /* DemoViewController: UIViewController */
    CgObjcClassDesc vc = {0};
    vc.name = "DemoViewController";
    vc.objc_name = "DemoViewController";
    vc.super_name = "UIViewController";
    vc.is_public = true;
    vc.emit_default_init = true;
    vc.ninst_methods = 1;
    vc.inst_methods[0] = (CgObjcMethodDesc){
        .sel_name = "viewDidLoad",
        .type_enc = "v16@0:8",
        .swift_name = "viewDidLoad",
        .is_override = true,
        .is_direct_imp = true,
        .body_cb = emit_demo_vc_view_did_load,
    };
    cg_objc_emit_class(&ob, &vc, NULL, 0);

    /* SceneDelegate: UIResponder */
    SceneDelMeta sm = {0};
    CgObjcClassDesc sd = {0};
    sd.name = "SceneDelegate";
    sd.objc_name = "SceneDelegate";
    sd.super_name = "UIResponder";
    sd.is_public = true;
    sd.emit_default_init = true;
    sd.nivars = 1;
    sd.ivars[0] = (CgObjcIvarDesc){ "window", CGOBJC_IVAR_OBJC_OBJ, "@\"UIWindow\"", true, 0, 0.0 };
    cg_objc_format_ivar_wvd(&ob, &sd, "window", sm.window_wvd, sizeof(sm.window_wvd));
    sd.protocols[0] = "UIWindowSceneDelegate";
    sd.protocols[1] = "UISceneDelegate";
    sd.nprotocols = 2;
    sd.ninst_methods = 1;
    sd.inst_methods[0] = (CgObjcMethodDesc){
        .sel_name = "scene:willConnectToSession:options:",
        .type_enc = "v40@0:8@16@24@32",
        .swift_name = "sceneWillConnect",
        .is_direct_imp = true,
        .body_cb = emit_scene_will_connect,
        .user_ctx = &sm,
    };
    cg_objc_emit_class(&ob, &sd, NULL, 0);

    /* AppDelegate: UIResponder */
    CgObjcClassDesc ad = {0};
    ad.name = "AppDelegate";
    ad.objc_name = "AppDelegate";
    ad.super_name = "UIResponder";
    ad.is_public = true;
    ad.emit_default_init = true;
    ad.protocols[0] = "UIApplicationDelegate";
    ad.nprotocols = 1;
    ad.ninst_methods = 2;
    ad.inst_methods[0] = (CgObjcMethodDesc){
        .sel_name = "application:didFinishLaunchingWithOptions:",
        .type_enc = "B32@0:8@16@24",
        .swift_name = "didFinishLaunching",
        .is_direct_imp = true,
        .body_cb = emit_app_did_finish,
    };
    ad.inst_methods[1] = (CgObjcMethodDesc){
        .sel_name = "application:configurationForConnectingSceneSession:options:",
        .type_enc = "@40@0:8@16@24@32",
        .swift_name = "sceneConfig",
        .is_direct_imp = true,
        .body_cb = emit_app_scene_config,
    };
    cg_objc_emit_class(&ob, &ad, NULL, 0);

    cg_objc_emit_ui_main(&ob, "_main", "AppDelegate");

    bool ok = cg_mod_write_obj(&mod, out_path, CGOBJC_PLAT_IOSSIM);
    cg_mod_free(&mod);
    return ok;
}

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

int main(int argc, char **argv) {
    const char *mode = "macos-mod";
    const char *out_path = NULL;
    int repeat = 1;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--mode") == 0 && i + 1 < argc) {
            mode = argv[++i];
        } else if (strcmp(argv[i], "--out") == 0 && i + 1 < argc) {
            out_path = argv[++i];
        } else if (strcmp(argv[i], "--repeat") == 0 && i + 1 < argc) {
            repeat = atoi(argv[++i]);
            if (repeat < 1) repeat = 1;
        } else {
            fprintf(stderr, "Usage: %s --mode <macos-mod|iossim-mod|ios-app> --out <file.o> [--repeat N]\n", argv[0]);
            return 2;
        }
    }
    if (!out_path) {
        fprintf(stderr, "Missing --out <file.o>\n");
        return 2;
    }

    double t0 = now_ms();
    bool ok = true;
    for (int i = 0; i < repeat && ok; i++) {
        if (strcmp(mode, "macos-mod") == 0) ok = emit_wave5d_module(out_path, CGOBJC_PLAT_MACOS);
        else if (strcmp(mode, "iossim-mod") == 0) ok = emit_wave5d_module(out_path, CGOBJC_PLAT_IOSSIM);
        else if (strcmp(mode, "ios-app") == 0) ok = emit_uikit_demo_app(out_path);
        else {
            fprintf(stderr, "Unknown mode: %s\n", mode);
            return 2;
        }
    }
    double dt = now_ms() - t0;
    if (!ok) {
        fprintf(stderr, "Failed to emit %s\n", out_path);
        return 1;
    }
    printf("emitted %s (%s) %d iter(s) in %.4f ms/iter\n", out_path, mode, repeat, dt / (double)repeat);
    return 0;
}
