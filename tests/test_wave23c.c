/*
 * test_wave23c.c — Verification suite for Wave-23C custom two-phase init,
 *                  all four super.init shapes, required init?(coder:) fatalError,
 *                  and parameterized Swift protocol witness dispatch on ObjC subclasses.
 *
 * Modes:
 *   --mode unit                 Structural ABI checks, symbols, selectors, bounds checks.
 *   --mode ios-sim --out <obj>  Emit W23CMod.o (iOS Simulator arm64).
 *   --mode macos-rt --out <obj> Emit W23CMacMod.o (macOS arm64).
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

static int find_sym(const MeBuilder *m, const char *name) {
    return me_find_sym((MeBuilder *)m, name);
}

static int sym_in_sec(const MeBuilder *m, const char *sym, const char *seg, const char *sect) {
    int idx = find_sym(m, sym);
    if (idx < 0) return 0;
    const MeSym *s = &m->syms[idx];
    if (s->sec_idx < 0) return 0;
    const MeSec *sec = &m->secs[s->sec_idx];
    return strcmp(sec->segname, seg) == 0 && strcmp(sec->sectname, sect) == 0;
}

static int sec_contains_cstr(const MeBuilder *m, const char *seg, const char *sect, const char *needle) {
    size_t nlen = strlen(needle) + 1;
    for (int i = 0; i < m->nsecs; i++) {
        const MeSec *sec = &m->secs[i];
        if (strcmp(sec->segname, seg) != 0 || strcmp(sec->sectname, sect) != 0) continue;
        if (!sec->data || sec->len < nlen) continue;
        for (size_t off = 0; off + nlen <= sec->len; off++) {
            if (memcmp(sec->data + off, needle, nlen) == 0) return 1;
        }
    }
    return 0;
}

static int func_calls_sym(const MeBuilder *m, const char *fn_sym, const char *target_sym) {
    int fidx = find_sym(m, fn_sym);
    int tidx = find_sym(m, target_sym);
    if (fidx < 0 || tidx < 0) return 0;
    const MeSym *fs = &m->syms[fidx];
    if (fs->sec_idx < 0) return 0;
    const MeSec *sec = &m->secs[fs->sec_idx];
    size_t start = fs->sec_off;
    size_t end = sec->len;
    for (size_t i = 0; i < m->nsyms; i++) {
        if (m->syms[i].sec_idx == fs->sec_idx && m->syms[i].sec_off > start && m->syms[i].sec_off < end) {
            end = m->syms[i].sec_off;
        }
    }
    for (size_t r = 0; r < sec->nrels; r++) {
        const struct relocation_info *ri = &sec->rels[r];
        if ((uint32_t)ri->r_address >= start && (uint32_t)ri->r_address < end &&
            ri->r_symbolnum == (uint32_t)tidx) {
            return 1;
        }
    }
    return 0;
}

static void emit_wvd_ivar_off(CgObjcCtx *ctx, const char *cls_name, const char *ivar_name,
                              CgObjcIvarKind kind, const char *objc_cls,
                              const char *swift_mangle, int reg) {
    char wvd[CG_SYM_CAP];
    CgObjcIvarSpec tmp;
    memset(&tmp, 0, sizeof(tmp));
    tmp.name = ivar_name;
    tmp.kind = kind;
    tmp.objc_class_name = objc_cls;
    tmp.swift_type_mangle = swift_mangle;
    cg_objc_format_ivar_wvd_typed(ctx, cls_name, &tmp, wvd, sizeof(wvd));
    MeBuilder *m = &ctx->mod->me;
    int t = ctx->mod->secs.text;
    me_emit_adrp(m, t, reg, wvd);
    me_emit_ldr_pageoff64(m, t, reg, reg, wvd);
}

/* Phase 1 / Phase 2 trace hooks write distinct bitflags into `phaseFlags` (Int ivar). */
static void cb_mark_phase(CgObjcCtx *ctx, const CgObjcClassDesc *cls,
                          const char *cls_meta_sym, void *user_ctx) {
    (void)cls_meta_sym;
    int64_t bit = (int64_t)(uintptr_t)user_ctx;
    MeBuilder *m = &ctx->mod->me;
    int t = ctx->mod->secs.text;
    emit_wvd_ivar_off(ctx, cls->name, "phaseFlags", CGOBJC_IVAR_INT, NULL, NULL, 8);
    me_emit_u32(m, t, 0xF8686A89u); /* ldr x9, [x20, x8] */
    me_emit_mov_imm64(m, t, 10, (uint64_t)bit);
    me_emit_u32(m, t, 0xAA0A0129u); /* orr x9, x9, x10 */
    me_emit_u32(m, t, 0xF8286A89u); /* str x9, [x20, x8] */
}

/* Direct Swift witness thunk: addDelta(_ delta: Int) -> Int
 * Entry: x20 = Self**, x0 = delta */
static void cb_tw_add_delta(CgObjcCtx *ctx, const char *type_meta_sym,
                            bool is_class, void *user_ctx) {
    (void)type_meta_sym; (void)is_class; (void)user_ctx;
    MeBuilder *m = &ctx->mod->me;
    int t = ctx->mod->secs.text;
    me_emit_u32(m, t, me_ldr_x_imm(20, 20, 0));
    emit_wvd_ivar_off(ctx, "W23CardView", "count", CGOBJC_IVAR_INT, NULL, NULL, 8);
    me_emit_u32(m, t, 0xF8686A89u); /* ldr x9, [x20, x8] */
    me_emit_u32(m, t, 0x8B090000u); /* add x0, x0, x9 */
    me_emit_u32(m, t, 0xD65F03C0u); /* ret */
}

/* Direct Swift witness thunk: checkAbove(_ threshold: Int, _ invert: Bool) -> Bool */
static void cb_tw_check_above(CgObjcCtx *ctx, const char *type_meta_sym,
                              bool is_class, void *user_ctx) {
    (void)type_meta_sym; (void)is_class; (void)user_ctx;
    MeBuilder *m = &ctx->mod->me;
    int t = ctx->mod->secs.text;
    me_emit_u32(m, t, me_ldr_x_imm(20, 20, 0));
    emit_wvd_ivar_off(ctx, "W23CardView", "count", CGOBJC_IVAR_INT, NULL, NULL, 8);
    me_emit_u32(m, t, 0xF8686A89u); /* ldr x9, [x20, x8] = self.count */
    me_emit_u32(m, t, 0xEB00013Fu); /* cmp x9, x0 */
    me_emit_u32(m, t, 0x9A9FD7E9u); /* cset x9, gt */
    me_emit_u32(m, t, 0x92400021u); /* and x1, x1, #1 */
    me_emit_u32(m, t, 0xCA010120u); /* eor x0, x9, x1 */
    me_emit_u32(m, t, 0xD65F03C0u); /* ret */
}

/* Direct Swift witness thunk: scaleSum(_ a: Double, _ b: Double) -> Double */
static void cb_tw_scale_sum(CgObjcCtx *ctx, const char *type_meta_sym,
                            bool is_class, void *user_ctx) {
    (void)type_meta_sym; (void)is_class; (void)user_ctx;
    MeBuilder *m = &ctx->mod->me;
    int t = ctx->mod->secs.text;
    me_emit_u32(m, t, me_ldr_x_imm(20, 20, 0));
    emit_wvd_ivar_off(ctx, "W23CardView", "ratio", CGOBJC_IVAR_DOUBLE, NULL, NULL, 8);
    me_emit_u32(m, t, 0xFC686A82u); /* ldr d2, [x20, x8] = self.ratio */
    me_emit_u32(m, t, 0x1E612800u); /* fadd d0, d0, d1 */
    me_emit_u32(m, t, 0x1E620800u); /* fmul d0, d0, d2 */
    me_emit_u32(m, t, 0xD65F03C0u); /* ret */
}

/* Direct ObjC IMP: - (NSString *)formatTag:(NSString *)prefix index:(NSInteger)idx; */
static void cb_objc_format_tag(CgObjcCtx *ctx, const CgObjcClassDesc *cls,
                               const char *cls_meta_sym, void *user_ctx) {
    (void)cls; (void)cls_meta_sym; (void)user_ctx;
    MeBuilder *m = &ctx->mod->me;
    int t = ctx->mod->secs.text;
    cg_objc_emit_prologue(ctx, 64);
    me_emit_u32(m, t, me_str_x_imm(2, 31, 0)); /* prefix NSString* */
    me_emit_u32(m, t, me_str_x_imm(3, 31, 8)); /* idx NSInteger */
    cg_objc_emit_nsstring_lit(ctx, "%@:%ld");
    me_emit_u32(m, t, me_str_x_imm(0, 31, 16)); /* fmt NSString* */
    /* [NSString stringWithFormat:fmt, prefix, idx] (variadic args on stack on arm64 Darwin!) */
    me_emit_u32(m, t, me_ldr_x_imm(2, 31, 16));
    me_emit_u32(m, t, me_ldr_x_imm(9, 31, 0));
    me_emit_u32(m, t, me_ldr_x_imm(10, 31, 8));
    /* Use frame-relative stack allocation? Allocate 16B on sp before variadic call. */
    me_emit_u32(m, t, me_sub_imm(31, 31, 16));
    me_emit_u32(m, t, me_str_x_imm(9, 31, 0));
    me_emit_u32(m, t, me_str_x_imm(10, 31, 8));
    cg_objc_emit_load_class(ctx, 0, "NSString");
    cg_objc_emit_msgsend(ctx, "stringWithFormat:");
    me_emit_u32(m, t, me_add_imm(31, 31, 16));
    cg_objc_emit_retain_autoreleased(ctx);
    me_emit_u32(m, t, me_str_x_imm(0, 31, 24));
    me_emit_u32(m, t, me_ldr_x_imm(0, 31, 16));
    me_emit_bl(m, t, "_objc_release");
    me_emit_u32(m, t, me_ldr_x_imm(0, 31, 24));
    cg_objc_emit_autorelease_return(ctx);
    cg_objc_emit_epilogue(ctx, 64);
}

/* Direct ObjC IMP: - (NSObject *)makeBadgeForLabel:(NSString *)label flag:(BOOL)flag; */
static void cb_objc_make_badge(CgObjcCtx *ctx, const CgObjcClassDesc *cls,
                               const char *cls_meta_sym, void *user_ctx) {
    (void)cls_meta_sym; (void)user_ctx;
    MeBuilder *m = &ctx->mod->me;
    int t = ctx->mod->secs.text;
    cg_objc_emit_prologue(ctx, 48);
    me_emit_u32(m, t, me_str_x_imm(0, 31, 0)); /* self */
    me_emit_u32(m, t, me_str_x_imm(2, 31, 8)); /* label NSString* */
    me_emit_u32(m, t, me_str_x_imm(3, 31, 16)); /* flag */
    /* If flag != 0, return self.tint (retained/autoreleased); else return label. */
    size_t b_false = me_emit_cbz_x_ph(m, t, 3);
    me_emit_u32(m, t, me_ldr_x_imm(19, 31, 0));
    emit_wvd_ivar_off(ctx, cls->name, "tint", CGOBJC_IVAR_OPT_OBJC_OBJ,
                      (const char *)user_ctx, NULL, 8);
    me_emit_u32(m, t, 0xF8686A60u); /* ldr x0, [x19, x8] */
    me_emit_bl(m, t, "_objc_retain");
    cg_objc_emit_autorelease_return(ctx);
    cg_objc_emit_epilogue(ctx, 48);
    me_patch_cb(m, t, b_false, m->secs[t].len);
    me_emit_u32(m, t, me_ldr_x_imm(0, 31, 8));
    me_emit_bl(m, t, "_objc_retain");
    cg_objc_emit_autorelease_return(ctx);
    cg_objc_emit_epilogue(ctx, 48);
}

/* Direct ObjC IMP: - (void)fireOnTap; invokes self.onTap?() safely. */
static void cb_fire_on_tap(CgObjcCtx *ctx, const CgObjcClassDesc *cls,
                           const char *cls_meta_sym, void *user_ctx) {
    (void)cls_meta_sym; (void)user_ctx;
    char wvd[CG_SYM_CAP];
    CgObjcIvarSpec tmp;
    memset(&tmp, 0, sizeof(tmp));
    tmp.name = "onTap";
    tmp.kind = CGOBJC_IVAR_OPT_CLOSURE_VOID;
    cg_objc_format_ivar_wvd_typed(ctx, cls->name, &tmp, wvd, sizeof(wvd));
    MeBuilder *m = &ctx->mod->me;
    int t = ctx->mod->secs.text;
    cg_objc_emit_prologue(ctx, 32);
    me_emit_u32(m, t, me_mov_x(19, 0));
    cg_objc_emit_invoke_void_closure(ctx, 19, wvd);
    cg_objc_emit_epilogue(ctx, 32);
}

static bool emit_wave23c_module(const char *mod_name, bool ios_mode, const char *out_path,
                                CgModule *out_mod, CgObjcCtx *out_ob) {
    CgModule local_mod;
    CgObjcCtx local_ob;
    CgModule *mod = out_mod ? out_mod : &local_mod;
    CgObjcCtx *ob = out_ob ? out_ob : &local_ob;

    cg_mod_init(mod, mod_name);
    cg_objc_init(ob, mod);

    /* 1. Protocol `W23Service` with 5 parameterized requirements covering Int, Bool, Double, String, ObjC. */
    CgProtoDesc pd;
    memset(&pd, 0, sizeof(pd));
    pd.name = "W23Service";
    pd.is_public = true;
    pd.nreqs = 5;
    pd.reqs[0] = (CgProtoReq){ .name = "addDelta",   .nparams = 1, .ret_ty = { .kind = CG_TY_INT } };
    pd.reqs[1] = (CgProtoReq){ .name = "checkAbove", .nparams = 2, .ret_ty = { .kind = CG_TY_BOOL } };
    pd.reqs[2] = (CgProtoReq){ .name = "scaleSum",   .nparams = 2, .ret_ty = { .kind = CG_TY_DOUBLE } };
    pd.reqs[3] = (CgProtoReq){ .name = "formatTag",  .nparams = 2, .ret_ty = { .kind = CG_TY_STRING } };
    pd.reqs[4] = (CgProtoReq){ .name = "makeBadge",  .nparams = 2, .ret_ty = { .kind = CG_TY_INT } };
    char svc_mp[CG_SYM_CAP];
    if (!cg_proto_emit_descriptor(ob, &pd, svc_mp, sizeof(svc_mp))) return false;

    /* 2. `W23CardView`: UIView (or NSObject on macOS) with rich two-phase custom init,
     *    all optional/collection/closure/weak/geom ivars, fatalError init?(coder:), and W23Service. */
    CgObjcClassSpec card;
    memset(&card, 0, sizeof(card));
    card.name = "W23CardView";
    card.super_name = ios_mode ? "UIView" : "NSObject";
    card.is_public = true;
    card.emit_default_init = false;
    card.use_cxx_destruct = true;
    card.emit_objc_store_strong = true;
    card.emit_swift_typed_syms = true;
    card.emit_swift_vtable = true;

    card.ivars[0]  = (CgObjcIvarSpec){ .name = "count",      .kind = CGOBJC_IVAR_INT, .is_var = true, .default_int = 10, .emit_objc_property = true };
    card.ivars[1]  = (CgObjcIvarSpec){ .name = "phaseFlags", .kind = CGOBJC_IVAR_INT, .is_var = true, .default_int = 0,  .emit_objc_property = true };
    card.ivars[2]  = (CgObjcIvarSpec){ .name = "ratio",      .kind = CGOBJC_IVAR_DOUBLE, .is_var = true, .default_double = 2.5, .emit_objc_property = true };
    card.ivars[3]  = (CgObjcIvarSpec){ .name = "title",      .kind = CGOBJC_IVAR_OPT_SWIFT_STR, .is_var = true, .default_str = "default-title-value-long", .emit_objc_property = true };
    card.ivars[4]  = (CgObjcIvarSpec){ .name = "tint",       .kind = CGOBJC_IVAR_OPT_OBJC_OBJ, .is_var = true, .objc_class_name = ios_mode ? "UIColor" : "NSObject", .default_is_nil = true, .emit_objc_property = true };
    card.ivars[5]  = (CgObjcIvarSpec){ .name = "onTap",      .kind = CGOBJC_IVAR_OPT_CLOSURE_VOID, .is_var = true, .default_is_nil = true };
    card.ivars[6]  = (CgObjcIvarSpec){ .name = "delegate",   .kind = CGOBJC_IVAR_WEAK_OBJC_OBJ, .is_var = true, .objc_class_name = "NSObject", .default_is_nil = true, .emit_objc_property = true };
    card.ivars[7]  = (CgObjcIvarSpec){ .name = "items",      .kind = CGOBJC_IVAR_SWIFT_ARRAY, .is_var = true, .swift_type_mangle = "SaySiG" };
    card.ivars[8]  = (CgObjcIvarSpec){ .name = "cardBounds", .kind = CGOBJC_IVAR_CGRECT, .is_var = true, .default_geom = { 0, 0, 10, 10 }, .emit_objc_property = true };
    card.ivars[9]  = (CgObjcIvarSpec){ .name = "optNum",     .kind = CGOBJC_IVAR_OPT_INT, .is_var = true, .default_is_nil = true };
    card.ivars[10] = (CgObjcIvarSpec){ .name = "optBool",    .kind = CGOBJC_IVAR_OPT_BOOL, .is_var = true, .default_is_nil = true };
    card.nivars = 11;

    /* init[0]: Custom two-phase designated init!
     *   - Phase 1 (before super.init): count, ratio, title (long String?), optNum
     *   - Phase 2 (after super.init):  tint (UIColor? replacing default), onTap (closure?), delegate (weak)
     *   - Forwards cardBounds -> super.init(frame:) on iOS! */
    card.inits[0].kind = CGOBJC_INIT_CUSTOM;
    card.inits[0].is_public = true;
    card.inits[0].nparams = 6;
    card.inits[0].params[0] = (CgObjcInitParam){ .label = "count",    .kind = CGOBJC_IVAR_INT, .target_ivar_idx = 0 };
    card.inits[0].params[1] = (CgObjcInitParam){ .label = "ratio",    .kind = CGOBJC_IVAR_DOUBLE, .target_ivar_idx = 2 };
    card.inits[0].params[2] = (CgObjcInitParam){ .label = "title",    .kind = CGOBJC_IVAR_OPT_SWIFT_STR, .target_ivar_idx = 3, .store_after_super = true };
    card.inits[0].params[3] = (CgObjcInitParam){ .label = "tint",     .kind = CGOBJC_IVAR_OPT_OBJC_OBJ, .objc_class_name = ios_mode ? "UIColor" : "NSObject", .target_ivar_idx = 4, .store_after_super = true };
    card.inits[0].params[4] = (CgObjcInitParam){ .label = "onTap",    .kind = CGOBJC_IVAR_OPT_CLOSURE_VOID, .target_ivar_idx = 5, .store_after_super = true };
    card.inits[0].params[5] = (CgObjcInitParam){ .label = "bounds",   .kind = CGOBJC_IVAR_CGRECT, .target_ivar_idx = 8 };
    card.inits[0].super_init_kind = ios_mode ? CGOBJC_SUPER_INIT_FRAME : CGOBJC_SUPER_INIT_PLAIN;
    card.inits[0].super_arg_param_plus1[0] = ios_mode ? 6 : 0; /* params[5] = bounds */
    card.inits[0].pre_super_cb = cb_mark_phase;
    card.inits[0].pre_super_ctx = (void *)(uintptr_t)1;
    card.inits[0].body_cb = cb_mark_phase;
    card.inits[0].user_ctx = (void *)(uintptr_t)2;

    /* init[1]: required init?(coder:) -> Swift fatalError("init(coder:) has not been implemented") */
    card.inits[1].kind = CGOBJC_INIT_CODER;
    card.inits[1].is_failable = true;
    card.inits[1].is_public = true;
    card.inits[1].is_fatal_error = true;
    card.inits[1].fatal_error_msg = "init(coder:) has not been implemented";
    card.inits[1].emit_objc_thunk = true;

    /* init[2]: custom init with weak ref + optional Int + optional Bool + super_frame literal */
    card.inits[2].kind = CGOBJC_INIT_CUSTOM;
    card.inits[2].is_public = true;
    card.inits[2].nparams = 3;
    card.inits[2].params[0] = (CgObjcInitParam){ .label = "delegate", .kind = CGOBJC_IVAR_WEAK_OBJC_OBJ, .objc_class_name = "NSObject", .target_ivar_idx = 6, .store_after_super = true };
    card.inits[2].params[1] = (CgObjcInitParam){ .label = "optNum",   .kind = CGOBJC_IVAR_OPT_INT, .target_ivar_idx = 9 };
    card.inits[2].params[2] = (CgObjcInitParam){ .label = "optBool",  .kind = CGOBJC_IVAR_OPT_BOOL, .target_ivar_idx = 10 };
    card.inits[2].super_init_kind = ios_mode ? CGOBJC_SUPER_INIT_FRAME : CGOBJC_SUPER_INIT_PLAIN;
    card.inits[2].super_frame[0] = 5.0;
    card.inits[2].super_frame[1] = 6.0;
    card.inits[2].super_frame[2] = 120.0;
    card.inits[2].super_frame[3] = 48.0;
    card.ninits = 3;

    card.inst_methods[0] = (CgObjcMethodDesc){ .sel_name = "formatTag:index:", .type_enc = "@32@0:8@16q24", .is_direct_imp = true, .body_cb = cb_objc_format_tag };
    card.inst_methods[1] = (CgObjcMethodDesc){ .sel_name = "makeBadgeForLabel:flag:", .type_enc = "@28@0:8@16B24", .is_direct_imp = true, .body_cb = cb_objc_make_badge, .user_ctx = (void *)(ios_mode ? "UIColor" : "NSObject") };
    card.inst_methods[2] = (CgObjcMethodDesc){ .sel_name = "fireOnTap", .type_enc = "v16@0:8", .is_direct_imp = true, .body_cb = cb_fire_on_tap };
    card.ninst_methods = 3;

    /* Swift protocol conformance with typed parameterized witness thunks! */
    CgObjcSwiftConfSpec cf;
    memset(&cf, 0, sizeof(cf));
    cf.proto_name = "W23Service";
    cf.proto_desc = &pd;
    cf.is_public = true;
    cf.emit_witness_accessor = true;
    cf.has_req_sigs = true;
    cf.req_thunk_cbs[0] = cb_tw_add_delta;
    cf.req_sigs[0] = (CgObjcWitnessSig){ .nparams = 1, .params = { CGOBJC_VAL_INT }, .ret_kind = CGOBJC_VAL_INT };
    cf.req_thunk_cbs[1] = cb_tw_check_above;
    cf.req_sigs[1] = (CgObjcWitnessSig){ .nparams = 2, .params = { CGOBJC_VAL_INT, CGOBJC_VAL_BOOL }, .ret_kind = CGOBJC_VAL_BOOL };
    cf.req_thunk_cbs[2] = cb_tw_scale_sum;
    cf.req_sigs[2] = (CgObjcWitnessSig){ .nparams = 2, .params = { CGOBJC_VAL_DOUBLE, CGOBJC_VAL_DOUBLE }, .ret_kind = CGOBJC_VAL_DOUBLE };
    /* Requirements 3 & 4 forward directly to ObjC selectors with String/Int/Bool/ObjC bridging! */
    cf.req_sigs[3] = (CgObjcWitnessSig){ .nparams = 2, .params = { CGOBJC_VAL_SWIFT_STR, CGOBJC_VAL_INT }, .ret_kind = CGOBJC_VAL_SWIFT_STR, .objc_sel_name = "formatTag:index:" };
    cf.req_sigs[4] = (CgObjcWitnessSig){ .nparams = 2, .params = { CGOBJC_VAL_SWIFT_STR, CGOBJC_VAL_BOOL }, .ret_kind = CGOBJC_VAL_OBJC_OBJ, .objc_sel_name = "makeBadgeForLabel:flag:" };
    cg_objc_spec_add_swift_conformance(&card, &cf);

    char card_meta[CG_SYM_CAP], card_ma[CG_SYM_CAP], card_mn[CG_SYM_CAP];
    if (!cg_objc_emit_class_ex(ob, &card, card_meta, sizeof(card_meta),
                               card_ma, sizeof(card_ma), card_mn, sizeof(card_mn))) {
        return false;
    }

    /* 3. `W23RowCell`: UITableViewCell subclass testing super.init(style:reuseIdentifier:). */
    CgObjcClassSpec cell;
    memset(&cell, 0, sizeof(cell));
    cell.name = "W23RowCell";
    cell.super_name = ios_mode ? "UITableViewCell" : "NSObject";
    cell.is_public = true;
    cell.use_cxx_destruct = true;
    cell.emit_swift_typed_syms = true;
    cell.ivars[0] = (CgObjcIvarSpec){ .name = "rowTag", .kind = CGOBJC_IVAR_INT, .is_var = true, .default_int = 77, .emit_objc_property = true };
    cell.nivars = 1;
    cell.inits[0].kind = CGOBJC_INIT_CUSTOM;
    cell.inits[0].is_public = true;
    cell.inits[0].nparams = 3;
    cell.inits[0].params[0] = (CgObjcInitParam){ .label = "style",   .kind = CGOBJC_IVAR_INT, .target_ivar_idx = -1 };
    cell.inits[0].params[1] = (CgObjcInitParam){ .label = "reuseId", .kind = CGOBJC_IVAR_OPT_SWIFT_STR, .target_ivar_idx = -1 };
    cell.inits[0].params[2] = (CgObjcInitParam){ .label = "rowTag",  .kind = CGOBJC_IVAR_INT, .target_ivar_idx = 0, .store_after_super = true };
    cell.inits[0].super_init_kind = ios_mode ? CGOBJC_SUPER_INIT_STYLE_REUSE_ID : CGOBJC_SUPER_INIT_PLAIN;
    cell.inits[0].super_arg_param_plus1[0] = ios_mode ? 1 : 0; /* style */
    cell.inits[0].super_arg_param_plus1[1] = ios_mode ? 2 : 0; /* reuseId */
    cell.ninits = 1;
    if (!cg_objc_emit_class_ex(ob, &cell, NULL, 0, NULL, 0, NULL, 0)) return false;

    /* 4. `W23PageVC`: UIViewController subclass testing super.init(nibName:bundle:). */
    CgObjcClassSpec vc;
    memset(&vc, 0, sizeof(vc));
    vc.name = "W23PageVC";
    vc.super_name = ios_mode ? "UIViewController" : "NSObject";
    vc.is_public = true;
    vc.use_cxx_destruct = true;
    vc.emit_swift_typed_syms = true;
    vc.ivars[0] = (CgObjcIvarSpec){ .name = "pageIndex", .kind = CGOBJC_IVAR_INT, .is_var = true, .default_int = 3, .emit_objc_property = true };
    vc.nivars = 1;
    vc.inits[0].kind = CGOBJC_INIT_CUSTOM;
    vc.inits[0].is_public = true;
    vc.inits[0].nparams = 3;
    vc.inits[0].params[0] = (CgObjcInitParam){ .label = "nibName",   .kind = CGOBJC_IVAR_OPT_SWIFT_STR, .target_ivar_idx = -1 };
    vc.inits[0].params[1] = (CgObjcInitParam){ .label = "bundle",    .kind = CGOBJC_IVAR_OPT_OBJC_OBJ, .objc_class_name = ios_mode ? "NSBundle" : "NSObject", .target_ivar_idx = -1 };
    vc.inits[0].params[2] = (CgObjcInitParam){ .label = "pageIndex", .kind = CGOBJC_IVAR_INT, .target_ivar_idx = 0 };
    vc.inits[0].super_init_kind = ios_mode ? CGOBJC_SUPER_INIT_NIB_BUNDLE : CGOBJC_SUPER_INIT_PLAIN;
    vc.inits[0].super_arg_param_plus1[0] = ios_mode ? 1 : 0; /* nibName */
    vc.inits[0].super_arg_param_plus1[1] = ios_mode ? 2 : 0; /* bundle */
    vc.ninits = 1;
    if (!cg_objc_emit_class_ex(ob, &vc, NULL, 0, NULL, 0, NULL, 0)) return false;

    /* 5. `W23PlainObj`: NSObject subclass testing super.init() literal shape. */
    CgObjcClassSpec plain;
    memset(&plain, 0, sizeof(plain));
    plain.name = "W23PlainObj";
    plain.super_name = "NSObject";
    plain.is_public = true;
    plain.use_cxx_destruct = true;
    plain.emit_swift_typed_syms = true;
    plain.ivars[0] = (CgObjcIvarSpec){ .name = "value", .kind = CGOBJC_IVAR_INT, .is_var = true, .emit_objc_property = true };
    plain.nivars = 1;
    plain.inits[0].kind = CGOBJC_INIT_CUSTOM;
    plain.inits[0].is_public = true;
    plain.inits[0].nparams = 1;
    plain.inits[0].params[0] = (CgObjcInitParam){ .label = "value", .kind = CGOBJC_IVAR_INT, .target_ivar_idx = 0 };
    plain.inits[0].super_init_kind = CGOBJC_SUPER_INIT_PLAIN;
    plain.ninits = 1;
    if (!cg_objc_emit_class_ex(ob, &plain, NULL, 0, NULL, 0, NULL, 0)) return false;

    /* 6. Existential boxing & typed dispatch helpers for `any W23Service`. */
    char wp_sym[CG_SYM_CAP];
    snprintf(wp_sym, sizeof(wp_sym), "_$s%zu%s11W23CardViewCAA10W23ServiceAAWP", strlen(mod_name), mod_name);
    if (!cg_proto_emit_box_existential(ob, "_w23_box_card", card_meta, wp_sym, 8, true, true)) return false;
    if (!cg_proto_emit_existential_dispatch_sig(ob, "_w23_dispatch_add_delta",   0, &cf.req_sigs[0])) return false;
    if (!cg_proto_emit_existential_dispatch_sig(ob, "_w23_dispatch_check_above", 1, &cf.req_sigs[1])) return false;
    if (!cg_proto_emit_existential_dispatch_sig(ob, "_w23_dispatch_scale_sum",   2, &cf.req_sigs[2])) return false;
    if (!cg_proto_emit_existential_dispatch_sig(ob, "_w23_dispatch_format_tag",  3, &cf.req_sigs[3])) return false;
    if (!cg_proto_emit_existential_dispatch_sig(ob, "_w23_dispatch_make_badge",  4, &cf.req_sigs[4])) return false;
    if (!cg_proto_emit_existential_destroy(ob, "_w23_destroy_exist")) return false;

    bool ok = true;
    if (out_path) {
        ok = cg_mod_write_obj(mod, out_path, ios_mode ? CG_PLAT_IOS_SIM : CG_PLAT_MACOS);
    }
    if (!out_mod) cg_mod_free(mod);
    return ok;
}

static int run_unit_tests(void) {
    CgModule mod;
    CgObjcCtx ob;
    check(emit_wave23c_module("W23CMod", true, NULL, &mod, &ob), "emit W23CMod succeeds");

    /* Verify all 4 super.init selectors present in __objc_methname */
    check(sec_contains_cstr(&mod.me, "__TEXT", "__objc_methname", "initWithFrame:"), "sel initWithFrame:");
    check(sec_contains_cstr(&mod.me, "__TEXT", "__objc_methname", "initWithStyle:reuseIdentifier:"), "sel initWithStyle:reuseIdentifier:");
    check(sec_contains_cstr(&mod.me, "__TEXT", "__objc_methname", "initWithNibName:bundle:"), "sel initWithNibName:bundle:");
    check(sec_contains_cstr(&mod.me, "__TEXT", "__objc_methname", "init"), "sel init");

    /* Verify required init?(coder:) traps via Swift _assertionFailure */
    const char *coder_cfc = "_$s7W23CMod0A8CardViewC5coderACSgSo7NSCoderC_tcfc";
    const char *coder_cfC = "_$s7W23CMod0A8CardViewC5coderACSgSo7NSCoderC_tcfC";
    check(find_sym(&mod.me, coder_cfc) >= 0, "coder cfc emitted");
    check(find_sym(&mod.me, coder_cfC) >= 0, "coder cfC emitted");
    check(func_calls_sym(&mod.me, coder_cfc, "_$ss17_assertionFailure__5flagss5NeverOs12StaticStringV_SSs6UInt32VtF"),
          "coder cfc calls Swift _assertionFailure");
    check(func_calls_sym(&mod.me, coder_cfC, "_$ss17_assertionFailure__5flagss5NeverOs12StaticStringV_SSs6UInt32VtF"),
          "coder cfC calls Swift _assertionFailure");
    check(sec_contains_cstr(&mod.me, "__TEXT", "__cstring", "init(coder:) has not been implemented"),
          "fatalError message in __cstring");

    /* Verify custom init calls objc_msgSendSuper2 */
    const char *cell_cfc = "_$s7W23CMod0A7RowCellC5style7reuseId6rowTagACSi_SSSgSitcfc";
    const char *vc_cfc   = "_$s7W23CMod0A6PageVCC7nibName6bundle9pageIndexACSSSg_So8NSBundleCSgSitcfc";
    const char *pln_cfc  = "_$s7W23CMod0A8PlainObjC5valueACSi_tcfc";
    check(find_sym(&mod.me, cell_cfc) >= 0, "RowCell custom init cfc emitted");
    check(find_sym(&mod.me, vc_cfc) >= 0, "PageVC custom init cfc emitted");
    check(find_sym(&mod.me, pln_cfc) >= 0, "PlainObj custom init cfc emitted");
    check(func_calls_sym(&mod.me, cell_cfc, "_objc_msgSendSuper2"), "RowCell calls objc_msgSendSuper2");
    check(func_calls_sym(&mod.me, vc_cfc, "_objc_msgSendSuper2"), "PageVC calls objc_msgSendSuper2");
    check(func_calls_sym(&mod.me, pln_cfc, "_objc_msgSendSuper2"), "PlainObj calls objc_msgSendSuper2");

    /* Verify protocol witness table & parameterized TW thunks */
    check(sym_in_sec(&mod.me, "_$s7W23CMod11W23CardViewCAA10W23ServiceAAWP", "__DATA", "__const"), "W23Service WP in __DATA,__const");
    check(find_sym(&mod.me, "_$s7W23CMod11W23CardViewCAA10W23ServiceA2aDP8addDeltaTW") >= 0, "TW addDelta emitted");
    check(find_sym(&mod.me, "_$s7W23CMod11W23CardViewCAA10W23ServiceA2aDP10checkAboveTW") >= 0, "TW checkAbove emitted");
    check(find_sym(&mod.me, "_$s7W23CMod11W23CardViewCAA10W23ServiceA2aDP8scaleSumTW") >= 0, "TW scaleSum emitted");
    check(find_sym(&mod.me, "_$s7W23CMod11W23CardViewCAA10W23ServiceA2aDP9formatTagTW") >= 0, "TW formatTag emitted");
    check(find_sym(&mod.me, "_$s7W23CMod11W23CardViewCAA10W23ServiceA2aDP9makeBadgeTW") >= 0, "TW makeBadge emitted");

    /* Verify ObjC-forwarding witness thunks bridge String & retain autoreleased returns */
    check(func_calls_sym(&mod.me, "_$s7W23CMod11W23CardViewCAA10W23ServiceA2aDP9formatTagTW", "_objc_msgSend"),
          "TW formatTag forwards via objc_msgSend");
    check(func_calls_sym(&mod.me, "_$s7W23CMod11W23CardViewCAA10W23ServiceA2aDP9formatTagTW",
                         "_$sSS10FoundationE19_bridgeToObjectiveCSo8NSStringCyF"),
          "TW formatTag bridges String param to NSString");
    check(func_calls_sym(&mod.me, "_$s7W23CMod11W23CardViewCAA10W23ServiceA2aDP9formatTagTW",
                         "_$sSS10FoundationE36_unconditionallyBridgeFromObjectiveCySSSo8NSStringCSgFZ"),
          "TW formatTag bridges NSString return to String");
    check(func_calls_sym(&mod.me, "_$s7W23CMod11W23CardViewCAA10W23ServiceA2aDP9makeBadgeTW",
                         "_objc_retainAutoreleasedReturnValue"),
          "TW makeBadge retains autoreleased ObjC return");

    /* Verify existential dispatch helpers */
    check(find_sym(&mod.me, "_w23_dispatch_add_delta") >= 0, "dispatch add_delta emitted");
    check(find_sym(&mod.me, "_w23_dispatch_check_above") >= 0, "dispatch check_above emitted");
    check(find_sym(&mod.me, "_w23_dispatch_scale_sum") >= 0, "dispatch scale_sum emitted");
    check(find_sym(&mod.me, "_w23_dispatch_format_tag") >= 0, "dispatch format_tag emitted");
    check(find_sym(&mod.me, "_w23_dispatch_make_badge") >= 0, "dispatch make_badge emitted");

    /* Error / bounds checks */
    CgObjcWitnessSig bad_sig;
    memset(&bad_sig, 0, sizeof(bad_sig));
    check(!cg_proto_emit_existential_dispatch_sig(NULL, "_x", 0, &bad_sig), "NULL ctx rejected");
    check(!cg_proto_emit_existential_dispatch_sig(&ob, "_x", 0, NULL), "NULL sig rejected");
    bad_sig.nparams = CGOBJC_MAX_PARAMS + 1;
    check(!cg_proto_emit_existential_dispatch_sig(&ob, "_x", 0, &bad_sig), "nparams overflow rejected");
    bad_sig.nparams = 1;
    bad_sig.params[0] = CGOBJC_VAL_VOID;
    check(!cg_proto_emit_existential_dispatch_sig(&ob, "_x", 0, &bad_sig), "VOID param rejected");
    bad_sig.nparams = 4;
    bad_sig.params[0] = CGOBJC_VAL_SWIFT_STR;
    bad_sig.params[1] = CGOBJC_VAL_SWIFT_STR;
    bad_sig.params[2] = CGOBJC_VAL_SWIFT_STR;
    bad_sig.params[3] = CGOBJC_VAL_SWIFT_STR;
    check(!cg_proto_emit_existential_dispatch_sig(&ob, "_x", 0, &bad_sig), "GP register overflow (>8) rejected");

    check(cg_mod_write_obj(&mod, "/tmp/w23c_unit_ios.o", CG_PLAT_IOS_SIM), "write /tmp/w23c_unit_ios.o succeeds");
    cg_mod_free(&mod);
    printf("WAVE23C_UNIT_SUMMARY: %d passed, %d failed\n", g_pass, g_fail);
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
        if (!emit_wave23c_module("W23CMod", true, out_path, NULL, NULL)) {
            fprintf(stderr, "ios-sim emit failed\n");
            return 1;
        }
        printf("EMIT_IOS_SIM_OK: %s\n", out_path);
        return 0;
    }
    if (strcmp(mode, "macos-rt") == 0 && out_path) {
        if (!emit_wave23c_module("W23CMacMod", false, out_path, NULL, NULL)) {
            fprintf(stderr, "macos-rt emit failed\n");
            return 1;
        }
        printf("EMIT_MACOS_RT_OK: %s\n", out_path);
        return 0;
    }
    fprintf(stderr, "usage: %s --mode [unit|ios-sim|macos-rt] [--out path]\n", argv[0]);
    return 2;
}
