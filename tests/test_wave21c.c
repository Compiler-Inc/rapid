/*
 * test_wave21c.c — Verification suite for Wave-21C ObjC subclass protocol
 *                  conformances, witness tables, and extended ivar codegen.
 *
 * Modes:
 *   --mode unit                 Verify __swift5_proto, Mc, WP, WI, baseProtocols,
 *                               new ivar layouts/flags, helpers, and error paths.
 *   --mode ios-sim --out <obj>  Emit W21CMod.o (iOS Simulator arm64).
 *   --mode macos-rt --out <obj> Emit W21CMacMod.o (macOS arm64).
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
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int find_sym(const MeBuilder *m, const char *name) {
    return me_find_sym((MeBuilder *)m, name);
}

static uint32_t read_sym_u32(const MeBuilder *m, const char *sym, size_t off) {
    int idx = find_sym(m, sym);
    if (idx < 0) return 0xDEADBEEFu;
    const MeSym *s = &m->syms[idx];
    if (s->sec_idx < 0) return 0xDEADBEEFu;
    const MeSec *sec = &m->secs[s->sec_idx];
    if (s->sec_off + off + 4 > sec->len) return 0xDEADBEEFu;
    return read_u32_le(sec->data + s->sec_off + off);
}

static uint64_t read_sym_u64(const MeBuilder *m, const char *sym, size_t off) {
    int idx = find_sym(m, sym);
    if (idx < 0) return 0xDEADBEEFDEADBEEFULL;
    const MeSym *s = &m->syms[idx];
    if (s->sec_idx < 0) return 0xDEADBEEFDEADBEEFULL;
    const MeSec *sec = &m->secs[s->sec_idx];
    if (s->sec_off + off + 8 > sec->len) return 0xDEADBEEFDEADBEEFULL;
    uint32_t lo = read_u32_le(sec->data + s->sec_off + off);
    uint32_t hi = read_u32_le(sec->data + s->sec_off + off + 4);
    return (uint64_t)lo | ((uint64_t)hi << 32);
}

static int sym_in_sec(const MeBuilder *m, const char *sym, const char *seg, const char *sect) {
    int idx = find_sym(m, sym);
    if (idx < 0) return 0;
    const MeSym *s = &m->syms[idx];
    if (s->sec_idx < 0) return 0;
    const MeSec *sec = &m->secs[s->sec_idx];
    return strcmp(sec->segname, seg) == 0 && strcmp(sec->sectname, sect) == 0;
}

typedef struct {
    const char *ivar_name;
    CgObjcIvarKind kind;
    int64_t add_imm;
} ThunkReadCtx;

/* Emits: x20 = *(x20); return self.<ivar> + add_imm */
static void cb_thunk_read_int_plus(CgObjcCtx *ctx, const char *type_meta_sym,
                                   bool is_class, void *user_ctx) {
    (void)type_meta_sym;
    (void)is_class;
    const ThunkReadCtx *tc = (const ThunkReadCtx *)user_ctx;
    char wvd[CG_SYM_CAP];
    CgObjcIvarSpec tmp;
    memset(&tmp, 0, sizeof(tmp));
    tmp.name = tc->ivar_name;
    tmp.kind = tc->kind;
    cg_objc_format_ivar_wvd_typed(ctx, "W21Widget", &tmp, wvd, sizeof(wvd));
    MeBuilder *m = &ctx->mod->me;
    int t = ctx->mod->secs.text;
    me_emit_u32(m, t, me_ldr_x_imm(20, 20, 0)); /* Self* from existential slot */
    me_emit_adrp(m, t, 8, wvd);
    me_emit_ldr_pageoff64(m, t, 8, 8, wvd);
    me_emit_u32(m, t, 0xF8686A80u); /* ldr x0, [x20, x8] */
    if (tc->add_imm > 0) me_emit_u32(m, t, me_add_imm(0, 0, (uint32_t)tc->add_imm));
    me_emit_u32(m, t, 0xD65F03C0u); /* ret */
}

/* Direct ObjC IMP: - (void)fireTap; invokes self.onTap?() safely. */
static void cb_fire_tap(CgObjcCtx *ctx, const CgObjcClassDesc *cls,
                        const char *cls_meta_sym, void *user_ctx) {
    (void)cls_meta_sym;
    (void)user_ctx;
    char wvd[CG_SYM_CAP];
    CgObjcIvarSpec tmp;
    memset(&tmp, 0, sizeof(tmp));
    tmp.name = "onTap";
    tmp.kind = CGOBJC_IVAR_OPT_CLOSURE_VOID;
    cg_objc_format_ivar_wvd_typed(ctx, cls->name, &tmp, wvd, sizeof(wvd));
    MeBuilder *m = &ctx->mod->me;
    int t = ctx->mod->secs.text;
    cg_objc_emit_prologue(ctx, 48);
    me_emit_u32(m, t, me_mov_x(19, 0));
    me_emit_u32(m, t, me_str_x_imm(19, 31, 0));
    cg_objc_emit_invoke_void_closure(ctx, 19, wvd);
    cg_objc_emit_epilogue(ctx, 48);
}

/* Direct ObjC IMP: - (NSInteger)itemCount; returns Array._countAndFlagsBits via count helper. */
static void cb_array_count(CgObjcCtx *ctx, const CgObjcClassDesc *cls,
                           const char *cls_meta_sym, void *user_ctx) {
    (void)cls_meta_sym;
    (void)user_ctx;
    char wvd[CG_SYM_CAP];
    CgObjcIvarSpec tmp;
    memset(&tmp, 0, sizeof(tmp));
    tmp.name = "items";
    tmp.kind = CGOBJC_IVAR_SWIFT_ARRAY;
    tmp.swift_type_mangle = "SaySiG";
    cg_objc_format_ivar_wvd_typed(ctx, cls->name, &tmp, wvd, sizeof(wvd));
    MeBuilder *m = &ctx->mod->me;
    int t = ctx->mod->secs.text;
    cg_objc_emit_prologue(ctx, 32);
    me_emit_u32(m, t, me_mov_x(19, 0));
    /* Load __swiftEmptyArrayStorage? No, just call _$sSa5countSivg(arr, Int.self) */
    me_emit_adrp(m, t, 8, wvd);
    me_emit_ldr_pageoff64(m, t, 8, 8, wvd);
    me_emit_u32(m, t, 0xF8686A60u); /* ldr x0, [x19, x8] */
    {
        int sym = me_undef(m, "_$sSiN");
        size_t o0 = me_emit_u32(m, t, 0x90000001u); /* adrp x1, _$sSiN@GOTPAGE */
        me_add_reloc(m, t, (uint32_t)o0, sym, 1, 2, 1, ARM64_RELOC_GOT_LOAD_PAGE21);
        size_t o1 = me_emit_u32(m, t, 0xF9400021u); /* ldr x1, [x1, _$sSiN@GOTPAGEOFF] */
        me_add_reloc(m, t, (uint32_t)o1, sym, 0, 2, 1, ARM64_RELOC_GOT_LOAD_PAGEOFF12);
    }
    me_emit_bl(m, t, "_$sSa5countSivg");
    cg_objc_emit_epilogue(ctx, 32);
}

/* Direct ObjC IMP: - (NSInteger)dictCount; returns Dictionary count. */
static void cb_dict_count(CgObjcCtx *ctx, const CgObjcClassDesc *cls,
                          const char *cls_meta_sym, void *user_ctx) {
    (void)cls_meta_sym;
    (void)user_ctx;
    char wvd[CG_SYM_CAP];
    CgObjcIvarSpec tmp;
    memset(&tmp, 0, sizeof(tmp));
    tmp.name = "map";
    tmp.kind = CGOBJC_IVAR_SWIFT_DICT;
    tmp.swift_type_mangle = "SDySSSiG";
    cg_objc_format_ivar_wvd_typed(ctx, cls->name, &tmp, wvd, sizeof(wvd));
    MeBuilder *m = &ctx->mod->me;
    int t = ctx->mod->secs.text;
    me_emit_adrp(m, t, 8, wvd);
    me_emit_ldr_pageoff64(m, t, 8, 8, wvd);
    me_emit_u32(m, t, 0xF8686809u); /* ldr x9, [x0, x8] */
    /* _DictionaryStorage.count is at offset 16 (64-bit Int in __SwiftNativeNSDictionary subclass). */
    me_emit_u32(m, t, me_ldr_x_imm(0, 9, 16));
    me_emit_u32(m, t, 0xD65F03C0u);
}

/* Direct ObjC IMP: - (NSInteger)setCount; returns Set count. */
static void cb_set_count(CgObjcCtx *ctx, const CgObjcClassDesc *cls,
                         const char *cls_meta_sym, void *user_ctx) {
    (void)cls_meta_sym;
    (void)user_ctx;
    char wvd[CG_SYM_CAP];
    CgObjcIvarSpec tmp;
    memset(&tmp, 0, sizeof(tmp));
    tmp.name = "tags";
    tmp.kind = CGOBJC_IVAR_SWIFT_SET;
    tmp.swift_type_mangle = "ShySSG";
    cg_objc_format_ivar_wvd_typed(ctx, cls->name, &tmp, wvd, sizeof(wvd));
    MeBuilder *m = &ctx->mod->me;
    int t = ctx->mod->secs.text;
    me_emit_adrp(m, t, 8, wvd);
    me_emit_ldr_pageoff64(m, t, 8, 8, wvd);
    me_emit_u32(m, t, 0xF8686809u); /* ldr x9, [x0, x8] */
    me_emit_u32(m, t, me_ldr_x_imm(0, 9, 16));
    me_emit_u32(m, t, 0xD65F03C0u);
}

static bool emit_wave21c_module(const char *mod_name, bool ios_mode, const char *out_path,
                                CgModule *out_mod, CgObjcCtx *out_ob) {
    CgModule local_mod;
    CgObjcCtx local_ob;
    CgModule *mod = out_mod ? out_mod : &local_mod;
    CgObjcCtx *ob = out_ob ? out_ob : &local_ob;

    cg_mod_init(mod, mod_name);
    cg_objc_init(ob, mod);

    /* 1. Swift protocol `W21Measurable` with 2 Int requirements. */
    CgProtoDesc meas_pd;
    memset(&meas_pd, 0, sizeof(meas_pd));
    meas_pd.name = "W21Measurable";
    meas_pd.is_public = true;
    meas_pd.nreqs = 2;
    meas_pd.reqs[0] = (CgProtoReq){ .name = "score", .nparams = 0, .ret_ty = { .kind = CG_TY_INT } };
    meas_pd.reqs[1] = (CgProtoReq){ .name = "bonus", .nparams = 0, .ret_ty = { .kind = CG_TY_INT } };
    char meas_mp[CG_SYM_CAP];
    if (!cg_proto_emit_descriptor(ob, &meas_pd, meas_mp, sizeof(meas_mp))) return false;

    /* 2. Swift marker protocol `W21TagMarker` (0 requirements). */
    CgProtoDesc marker_pd;
    memset(&marker_pd, 0, sizeof(marker_pd));
    marker_pd.name = "W21TagMarker";
    marker_pd.is_public = true;
    marker_pd.nreqs = 0;

    static ThunkReadCtx tc_score = { "baseScore", CGOBJC_IVAR_INT, 0 };
    static ThunkReadCtx tc_bonus = { "baseScore", CGOBJC_IVAR_INT, 100 };

    /* 3. Main class `W21Widget` (UIView on iOS sim, NSObject on macOS). */
    CgObjcClassSpec w;
    memset(&w, 0, sizeof(w));
    w.name = "W21Widget";
    w.super_name = ios_mode ? "UIView" : "NSObject";
    w.is_public = true;
    w.emit_default_init = true;
    w.use_cxx_destruct = true;
    w.emit_objc_store_strong = true;
    w.emit_swift_typed_syms = true;
    w.emit_swift_vtable = true;

    w.ivars[0] = (CgObjcIvarSpec){ .name = "baseScore", .kind = CGOBJC_IVAR_INT, .is_var = true, .default_int = 42, .emit_objc_property = true };
    w.ivars[1] = (CgObjcIvarSpec){ .name = "weakDelegate", .kind = CGOBJC_IVAR_WEAK_OBJC_OBJ, .is_var = true, .objc_class_name = "NSObject", .emit_objc_property = true };
    w.ivars[2] = (CgObjcIvarSpec){ .name = "items", .kind = CGOBJC_IVAR_SWIFT_ARRAY, .is_var = true, .swift_type_mangle = "SaySiG" };
    w.ivars[3] = (CgObjcIvarSpec){ .name = "map", .kind = CGOBJC_IVAR_SWIFT_DICT, .is_var = true, .swift_type_mangle = "SDySSSiG" };
    w.ivars[4] = (CgObjcIvarSpec){ .name = "tags", .kind = CGOBJC_IVAR_SWIFT_SET, .is_var = true, .swift_type_mangle = "ShySSG" };
    w.ivars[5] = (CgObjcIvarSpec){ .name = "onTap", .kind = CGOBJC_IVAR_OPT_CLOSURE_VOID, .is_var = true };
    w.ivars[6] = (CgObjcIvarSpec){ .name = "originPt", .kind = CGOBJC_IVAR_CGPOINT, .is_var = true, .default_geom = { 3.5, 4.5, 0, 0 }, .emit_objc_property = true };
    w.ivars[7] = (CgObjcIvarSpec){ .name = "boxSize", .kind = CGOBJC_IVAR_CGSIZE, .is_var = true, .default_geom = { 100.0, 44.0, 0, 0 }, .emit_objc_property = true };
    w.ivars[8] = (CgObjcIvarSpec){ .name = "boundsRect", .kind = CGOBJC_IVAR_CGRECT, .is_var = true, .default_geom = { 1.0, 2.0, 30.0, 40.0 }, .emit_objc_property = true };
    w.ivars[9] = (CgObjcIvarSpec){ .name = "insets", .kind = CGOBJC_IVAR_UIEDGEINSETS, .is_var = true, .default_geom = { 8.0, 12.0, 8.0, 12.0 }, .emit_objc_property = true };
    w.ivars[10] = (CgObjcIvarSpec){ .name = "optCount", .kind = CGOBJC_IVAR_OPT_INT, .is_var = true, .default_is_nil = true };
    w.ivars[11] = (CgObjcIvarSpec){ .name = "optFlag", .kind = CGOBJC_IVAR_OPT_BOOL, .is_var = true, .default_int = 1, .default_is_nil = false };
    w.ivars[12] = (CgObjcIvarSpec){ .name = "optPad", .kind = CGOBJC_IVAR_OPT_CGFLOAT, .is_var = true, .default_double = 16.0, .default_is_nil = false };
    w.nivars = 13;

    /* Custom init taking geometry + weak ref + score. */
    w.inits[0].kind = CGOBJC_INIT_CUSTOM;
    w.inits[0].is_public = true;
    w.inits[0].nparams = 4;
    w.inits[0].params[0] = (CgObjcInitParam){ .label = "score", .kind = CGOBJC_IVAR_INT, .target_ivar_idx = 0 };
    w.inits[0].params[1] = (CgObjcInitParam){ .label = "delegate", .kind = CGOBJC_IVAR_WEAK_OBJC_OBJ, .objc_class_name = "NSObject", .target_ivar_idx = 1 };
    w.inits[0].params[2] = (CgObjcInitParam){ .label = "origin", .kind = CGOBJC_IVAR_CGPOINT, .target_ivar_idx = 6 };
    w.inits[0].params[3] = (CgObjcInitParam){ .label = "rect", .kind = CGOBJC_IVAR_CGRECT, .target_ivar_idx = 8 };
    w.ninits = 1;

    /* Instance methods for firing closure & reading collection counts. */
    w.inst_methods[0] = (CgObjcMethodDesc){ .sel_name = "fireTap", .type_enc = "v16@0:8", .is_direct_imp = true, .body_cb = cb_fire_tap };
    w.inst_methods[1] = (CgObjcMethodDesc){ .sel_name = "itemCount", .type_enc = "q16@0:8", .is_direct_imp = true, .body_cb = cb_array_count };
    w.inst_methods[2] = (CgObjcMethodDesc){ .sel_name = "dictCount", .type_enc = "q16@0:8", .is_direct_imp = true, .body_cb = cb_dict_count };
    w.inst_methods[3] = (CgObjcMethodDesc){ .sel_name = "setCount", .type_enc = "q16@0:8", .is_direct_imp = true, .body_cb = cb_set_count };
    w.ninst_methods = 4;

    /* @objc protocols in baseProtocols. */
    cg_objc_spec_add_objc_protocol(&w, "NSCopying");
    if (ios_mode) cg_objc_spec_add_objc_protocol(&w, "UITextFieldDelegate");
    /* Deduplication check */
    cg_objc_spec_add_objc_protocol(&w, "NSCopying");

    /* Pure Swift protocol conformance: W21Measurable (2 requirements + WI accessor). */
    CgObjcSwiftConfSpec cf_meas;
    memset(&cf_meas, 0, sizeof(cf_meas));
    cf_meas.proto_name = "W21Measurable";
    cf_meas.proto_desc = &meas_pd;
    cf_meas.is_public = true;
    cf_meas.emit_witness_accessor = true;
    cf_meas.req_thunk_cbs[0] = cb_thunk_read_int_plus;
    cf_meas.req_thunk_ctxs[0] = &tc_score;
    cf_meas.req_thunk_cbs[1] = cb_thunk_read_int_plus;
    cf_meas.req_thunk_ctxs[1] = &tc_bonus;
    cg_objc_spec_add_swift_conformance(&w, &cf_meas);

    /* Marker protocol conformance: W21TagMarker (0 requirements). */
    CgObjcSwiftConfSpec cf_mark;
    memset(&cf_mark, 0, sizeof(cf_mark));
    cf_mark.proto_name = "W21TagMarker";
    cf_mark.proto_desc = &marker_pd;
    cf_mark.is_public = true;
    cf_mark.is_marker = true;
    cf_mark.emit_witness_accessor = true;
    cg_objc_spec_add_swift_conformance(&w, &cf_mark);

    /* Custom @objc protocol added via swift_confs (merges into baseProtocols). */
    CgObjcSwiftConfSpec cf_objc;
    memset(&cf_objc, 0, sizeof(cf_objc));
    cf_objc.proto_name = "W21CustomDelegate";
    cf_objc.is_objc_protocol = true;
    cg_objc_spec_add_swift_conformance(&w, &cf_objc);

    /* NSObject-inherited stdlib conformances (no duplicate Mc emitted). */
    CgObjcSwiftConfSpec cf_eq;
    memset(&cf_eq, 0, sizeof(cf_eq));
    cf_eq.proto_name = "Equatable";
    cf_eq.is_inherited_nsobject = true;
    cg_objc_spec_add_swift_conformance(&w, &cf_eq);

    char w_meta[CG_SYM_CAP], w_ma[CG_SYM_CAP], w_mn[CG_SYM_CAP];
    if (!cg_objc_emit_class_ex(ob, &w, w_meta, sizeof(w_meta),
                               w_ma, sizeof(w_ma), w_mn, sizeof(w_mn))) {
        return false;
    }

    /* 4. Single-ivar dtor classes to verify .cxx_destruct (0x184) triggers for each new ARC/weak kind. */
    CgObjcClassSpec weak_only;
    memset(&weak_only, 0, sizeof(weak_only));
    weak_only.name = "W21WeakOnly";
    weak_only.super_name = "NSObject";
    weak_only.is_public = true;
    weak_only.emit_default_init = true;
    weak_only.use_cxx_destruct = true;
    weak_only.emit_swift_typed_syms = true;
    weak_only.ivars[0] = (CgObjcIvarSpec){ .name = "target", .kind = CGOBJC_IVAR_WEAK_OBJC_OBJ, .is_var = true, .objc_class_name = "NSObject", .emit_objc_property = true };
    weak_only.nivars = 1;
    if (!cg_objc_emit_class_ex(ob, &weak_only, NULL, 0, NULL, 0, NULL, 0)) return false;

    CgObjcClassSpec clos_only;
    memset(&clos_only, 0, sizeof(clos_only));
    clos_only.name = "W21ClosureOnly";
    clos_only.super_name = "NSObject";
    clos_only.is_public = true;
    clos_only.emit_default_init = true;
    clos_only.use_cxx_destruct = true;
    clos_only.emit_swift_typed_syms = true;
    clos_only.ivars[0] = (CgObjcIvarSpec){ .name = "cb", .kind = CGOBJC_IVAR_CLOSURE_VOID, .is_var = true };
    clos_only.nivars = 1;
    if (!cg_objc_emit_class_ex(ob, &clos_only, NULL, 0, NULL, 0, NULL, 0)) return false;

    CgObjcClassSpec arr_only;
    memset(&arr_only, 0, sizeof(arr_only));
    arr_only.name = "W21ArrayOnly";
    arr_only.super_name = "NSObject";
    arr_only.is_public = true;
    arr_only.emit_default_init = true;
    arr_only.use_cxx_destruct = true;
    arr_only.emit_swift_typed_syms = true;
    arr_only.ivars[0] = (CgObjcIvarSpec){ .name = "list", .kind = CGOBJC_IVAR_SWIFT_ARRAY, .is_var = true, .swift_type_mangle = "SaySiG" };
    arr_only.nivars = 1;
    if (!cg_objc_emit_class_ex(ob, &arr_only, NULL, 0, NULL, 0, NULL, 0)) return false;

    /* 5. Existential box/dispatch/destroy helpers for `any W21Measurable`. */
    char wp_sym[CG_SYM_CAP];
    snprintf(wp_sym, sizeof(wp_sym), "_$s%zu%s9W21WidgetCAA13W21MeasurableAAWP", strlen(mod_name), mod_name);
    if (!cg_proto_emit_box_existential(ob, "_w21_box_widget", w_meta, wp_sym, 8, true, true)) return false;
    if (!cg_proto_emit_existential_dispatch_int(ob, "_w21_dispatch_score", 0)) return false;
    if (!cg_proto_emit_existential_dispatch_int(ob, "_w21_dispatch_bonus", 1)) return false;
    if (!cg_proto_emit_existential_destroy(ob, "_w21_destroy_exist")) return false;

    bool ok = true;
    if (out_path) {
        ok = cg_mod_write_obj(mod, out_path, ios_mode ? CG_PLAT_IOS_SIM : CG_PLAT_MACOS);
    }
    if (!out_mod) cg_mod_free(mod);
    return ok;
}

static int run_unit_tests(void) {
    /* Protocol classification helpers */
    check(cg_objc_classify_protocol("UITextFieldDelegate") == 1, "classify UITextFieldDelegate == 1");
    check(cg_objc_classify_protocol("UIScrollViewDelegate") == 1, "classify UIScrollViewDelegate == 1");
    check(cg_objc_classify_protocol("NSCoding") == 1, "classify NSCoding == 1");
    check(cg_objc_classify_protocol("NSSecureCoding") == 1, "classify NSSecureCoding == 1");
    check(cg_objc_classify_protocol("UITableViewDataSource") == 1, "classify UITableViewDataSource == 1");
    check(cg_objc_classify_protocol("CustomActionDelegate") == 1, "classify suffix Delegate == 1");
    check(cg_objc_classify_protocol("Equatable") == 2, "classify Equatable == 2");
    check(cg_objc_classify_protocol("Hashable") == 2, "classify Hashable == 2");
    check(cg_objc_classify_protocol("CustomStringConvertible") == 2, "classify CustomStringConvertible == 2");
    check(cg_objc_classify_protocol("Sendable") == 3, "classify Sendable == 3");
    check(cg_objc_classify_protocol("AnyObject") == 3, "classify AnyObject == 3");
    check(cg_objc_classify_protocol("MyPureSwiftProto") == 0, "classify custom Swift proto == 0");

    char mpbuf[128];
    check(cg_objc_resolve_stdlib_proto_mp("Equatable", mpbuf, sizeof(mpbuf)) && strcmp(mpbuf, "_$sSQMp") == 0, "resolve Equatable Mp");
    check(cg_objc_resolve_stdlib_proto_mp("Hashable", mpbuf, sizeof(mpbuf)) && strcmp(mpbuf, "_$sSHMp") == 0, "resolve Hashable Mp");
    check(cg_objc_resolve_stdlib_proto_mp("CustomStringConvertible", mpbuf, sizeof(mpbuf)) && strcmp(mpbuf, "_$ss23CustomStringConvertibleMp") == 0, "resolve CustomStringConvertible Mp");
    check(!cg_objc_resolve_stdlib_proto_mp("UnknownProto", mpbuf, sizeof(mpbuf)), "resolve unknown proto returns false");

    CgModule mod;
    CgObjcCtx ob;
    check(emit_wave21c_module("W21CMod", true, "/tmp/w21c_unit_ios.o", &mod, &ob), "emit W21CMod succeeds");

    /* Verify __swift5_protos, __swift5_proto, Mc, WP, WI, TW symbols & sections */
    check(sym_in_sec(&mod.me, "_$s7W21CMod13W21MeasurableMp", "__TEXT", "__constg_swiftt"), "Measurable Mp in __constg_swiftt");
    check(sym_in_sec(&mod.me, "l_$s7W21CMod13W21MeasurableHr", "__TEXT", "__swift5_protos"), "Measurable Hr in __swift5_protos");
    check(sym_in_sec(&mod.me, "_$s7W21CMod9W21WidgetCAA13W21MeasurableAAMc", "__TEXT", "__const"), "Measurable Mc in __TEXT,__const");
    check(sym_in_sec(&mod.me, "_$s7W21CMod9W21WidgetCAA13W21MeasurableAAWP", "__DATA", "__const"), "Measurable WP in __DATA,__const");
    check(sym_in_sec(&mod.me, "l_$s7W21CMod9W21WidgetCAA13W21MeasurableAAMcHc", "__TEXT", "__swift5_proto"), "Measurable Hc in __swift5_proto");
    check(find_sym(&mod.me, "_$s7W21CMod9W21WidgetCAA13W21MeasurableAAWI") >= 0, "Measurable WI emitted");
    check(find_sym(&mod.me, "_$s7W21CMod9W21WidgetCAA13W21MeasurableA2aDP5scoreTW") >= 0, "Measurable TW score emitted");
    check(find_sym(&mod.me, "_$s7W21CMod9W21WidgetCAA13W21MeasurableA2aDP5bonusTW") >= 0, "Measurable TW bonus emitted");
    check(sym_in_sec(&mod.me, "_$s7W21CMod9W21WidgetCAA12W21TagMarkerAAMc", "__TEXT", "__const"), "TagMarker Mc in __TEXT,__const");
    check(sym_in_sec(&mod.me, "_$s7W21CMod9W21WidgetCAA12W21TagMarkerAAWP", "__DATA", "__const"), "TagMarker WP in __DATA,__const");
    check(sym_in_sec(&mod.me, "l_$s7W21CMod9W21WidgetCAA12W21TagMarkerAAMcHc", "__TEXT", "__swift5_proto"), "TagMarker Hc in __swift5_proto");
    check(find_sym(&mod.me, "_$s7W21CMod9W21WidgetCAA9EquatableAAMc") < 0, "No duplicate Equatable Mc for NSObject subclass");

    /* Verify ObjC baseProtocols deduplication & protolist entries */
    check(read_sym_u64(&mod.me, "__OBJC_CLASS_PROTOCOLS__TtC7W21CMod9W21Widget", 0) == 3u, "baseProtocols count == 3 (deduped NSCopying + UITextFieldDelegate + W21CustomDelegate)");
    check(sym_in_sec(&mod.me, "__OBJC_PROTOCOL_$_NSCopying", "__DATA", "__objc_data"), "NSCopying protocol_t in __objc_data");
    check(sym_in_sec(&mod.me, "__OBJC_PROTOCOL_$_UITextFieldDelegate", "__DATA", "__objc_data"), "UITextFieldDelegate protocol_t in __objc_data");
    check(sym_in_sec(&mod.me, "__OBJC_PROTOCOL_$_W21CustomDelegate", "__DATA", "__objc_data"), "W21CustomDelegate protocol_t in __objc_data");
    check(sym_in_sec(&mod.me, "__OBJC_LABEL_PROTOCOL_$_UITextFieldDelegate", "__DATA", "__objc_protolist"), "UITextFieldDelegate in __objc_protolist");

    /* Verify new ivar offsets & alignment (Swift 6.4.4 word-substitution mangling: W21 -> 0A) */
    check(read_sym_u64(&mod.me, "_$s7W21CMod0A6WidgetC9baseScoreSivpWvd", 0) == 8u, "offset baseScore == 8");
    check(read_sym_u64(&mod.me, "_$s7W21CMod0A6WidgetC12weakDelegateSo8NSObjectCSgvpWvd", 0) == 16u, "offset weakDelegate == 16");
    check(read_sym_u64(&mod.me, "_$s7W21CMod0A6WidgetC5itemsSaySiGvpWvd", 0) == 24u, "offset items == 24 (SaySiG override)");
    check(read_sym_u64(&mod.me, "_$s7W21CMod0A6WidgetC3mapSDySSSiGvpWvd", 0) == 32u, "offset map == 32 (SDySSSiG override)");
    check(read_sym_u64(&mod.me, "_$s7W21CMod0A6WidgetC4tagsShySSGvpWvd", 0) == 40u, "offset tags == 40 (ShySSG override)");
    check(read_sym_u64(&mod.me, "_$s7W21CMod0A6WidgetC5onTapyycSgvpWvd", 0) == 48u, "offset onTap == 48 (16B)");
    check(read_sym_u64(&mod.me, "_$s7W21CMod0A6WidgetC8originPtSo7CGPointVvpWvd", 0) == 64u, "offset originPt == 64 (16B)");
    check(read_sym_u64(&mod.me, "_$s7W21CMod0A6WidgetC7boxSizeSo6CGSizeVvpWvd", 0) == 80u, "offset boxSize == 80 (16B)");
    check(read_sym_u64(&mod.me, "_$s7W21CMod0A6WidgetC10boundsRectSo6CGRectVvpWvd", 0) == 96u, "offset boundsRect == 96 (32B)");
    check(read_sym_u64(&mod.me, "_$s7W21CMod0A6WidgetC6insetsSo12UIEdgeInsetsVvpWvd", 0) == 128u, "offset insets == 128 (32B)");
    check(read_sym_u64(&mod.me, "_$s7W21CMod0A6WidgetC8optCountSiSgvpWvd", 0) == 160u, "offset optCount == 160 (9B)");
    check(read_sym_u64(&mod.me, "_$s7W21CMod0A6WidgetC7optFlagSbSgvpWvd", 0) == 169u, "offset optFlag == 169 (1B)");
    check(read_sym_u64(&mod.me, "_$s7W21CMod0A6WidgetC6optPad12CoreGraphics7CGFloatVSgvpWvd", 0) == 176u, "offset optPad == 176 (aligned 8)");

    /* Verify runtime helper symbols imported */
    check(find_sym(&mod.me, "_objc_loadWeakRetained") >= 0, "imports _objc_loadWeakRetained");
    check(find_sym(&mod.me, "_objc_storeWeak") >= 0, "imports _objc_storeWeak");
    check(find_sym(&mod.me, "_objc_destroyWeak") >= 0, "imports _objc_destroyWeak");
    check(find_sym(&mod.me, "__swiftEmptyArrayStorage") >= 0, "imports __swiftEmptyArrayStorage");
    check(find_sym(&mod.me, "__swiftEmptyDictionarySingleton") >= 0, "imports __swiftEmptyDictionarySingleton");
    check(find_sym(&mod.me, "__swiftEmptySetSingleton") >= 0, "imports __swiftEmptySetSingleton");

    /* Verify single-ivar classes get .cxx_destruct (0x184) */
    check(read_sym_u32(&mod.me, "__DATA__TtC7W21CMod11W21WeakOnly", 0) == 0x184u, "W21WeakOnly class_ro_t flags == 0x184");
    check(find_sym(&mod.me, "_$s7W21CMod0A8WeakOnlyCfETo") >= 0, "W21WeakOnly fETo emitted");
    check(read_sym_u32(&mod.me, "__DATA__TtC7W21CMod14W21ClosureOnly", 0) == 0x184u, "W21ClosureOnly class_ro_t flags == 0x184");
    check(find_sym(&mod.me, "_$s7W21CMod0A11ClosureOnlyCfETo") >= 0, "W21ClosureOnly fETo emitted");
    check(read_sym_u32(&mod.me, "__DATA__TtC7W21CMod12W21ArrayOnly", 0) == 0x184u, "W21ArrayOnly class_ro_t flags == 0x184");
    check(find_sym(&mod.me, "_$s7W21CMod0A9ArrayOnlyCfETo") >= 0, "W21ArrayOnly fETo emitted");

    /* Verify custom init symbol with geometry + weak ref */
    check(find_sym(&mod.me, "_$s7W21CMod0A6WidgetC5score8delegate6origin4rectACSi_So8NSObjectCSgSo7CGPointVSo6CGRectVtcfC") >= 0,
          "custom init w/ weak + CGPoint + CGRect emitted");

    /* Verify indirect external Mp conformance descriptor emits LSB=1 in Mc+0 */
    CgObjcSwiftConfSpec ext_cf;
    memset(&ext_cf, 0, sizeof(ext_cf));
    ext_cf.proto_name = "ExtProto";
    ext_cf.proto_mp_sym = "_$s4Core8ExtProtoMp";
    ext_cf.proto_mp_is_external = true;
    ext_cf.is_marker = true;
    char ext_wp[CG_SYM_CAP];
    check(cg_objc_emit_class_conformance(&ob, "W21WeakOnly", "_$s7W21CMod0A8WeakOnlyCN",
                                         "_$s7W21CMod0A8WeakOnlyCMn", &ext_cf,
                                         ext_wp, sizeof(ext_wp), NULL, 0),
          "indirect external Mp conformance succeeds");
    check(find_sym(&mod.me, "_$s7W21CMod11W21WeakOnlyCAA8ExtProtoAAMc") >= 0, "ExtProto Mc emitted");
    check(read_sym_u32(&mod.me, "_$s7W21CMod11W21WeakOnlyCAA8ExtProtoAAMc", 0) == 1u, "ExtProto Mc+0 rel32 addend has LSB=1 (indirect)");

    /* Verify error handling / bounds checks */
    CgObjcClassSpec bad;
    memset(&bad, 0, sizeof(bad));
    bad.name = "BadCls";
    bad.super_name = "NSObject";
    bad.nprotocols = CGOBJC_MAX_PROTOS + 1;
    check(!cg_objc_emit_class_ex(&ob, &bad, NULL, 0, NULL, 0, NULL, 0), "nprotocols overflow rejected");
    bad.nprotocols = 0;
    bad.nswift_confs = CGOBJC_MAX_PROTOS + 1;
    check(!cg_objc_emit_class_ex(&ob, &bad, NULL, 0, NULL, 0, NULL, 0), "nswift_confs overflow rejected");
    check(!cg_objc_emit_class_conformance(NULL, "A", "B", "C", &ext_cf, NULL, 0, NULL, 0), "NULL ctx rejected");
    check(!cg_objc_spec_add_swift_conformance(NULL, &ext_cf), "add_swift_conformance NULL spec rejected");

    cg_mod_free(&mod);

    printf("WAVE21C_UNIT_SUMMARY: %d passed, %d failed\n", g_pass, g_fail);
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
        if (!emit_wave21c_module("W21CMod", true, out_path, NULL, NULL)) {
            fprintf(stderr, "ios-sim emit failed\n");
            return 1;
        }
        printf("EMIT_IOS_SIM_OK: %s\n", out_path);
        return 0;
    }
    if (strcmp(mode, "macos-rt") == 0 && out_path) {
        if (!emit_wave21c_module("W21CMacMod", false, out_path, NULL, NULL)) {
            fprintf(stderr, "macos-rt emit failed\n");
            return 1;
        }
        printf("EMIT_MACOS_RT_OK: %s\n", out_path);
        return 0;
    }
    fprintf(stderr, "usage: %s --mode [unit|ios-sim|macos-rt] [--out path]\n", argv[0]);
    return 2;
}
